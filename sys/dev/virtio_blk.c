#include <stddef.h>
#include <stdint.h>

#include <blk.h>
#include <errno.h>
#include <kmalloc.h>
#include <mutex.h>
#include <printf.h>
#include <sched.h>
#include <spinlock.h>
#include <virtio.h>
#include <waitq.h>

#include "../mm/pmm.h"
#include "pmap.h"

// virtio's block device: a request at a time, the caller asleep until the
// device is done.

#define VIRTIO_BLK_ID 0x1042 // modern device id: 0x1040 + 2
// a write cache of its own, and REQUEST_FLUSH to empty it
#define FEATURE_FLUSH   (1ULL << 9)
#define CONFIG_CAPACITY 0 // its size in sectors, 64 bits

#define REQUEST_READ  0
#define REQUEST_WRITE 1
#define REQUEST_FLUSH 4
#define STATUS_OK     0
// none of the device's answers: it has not written one yet
#define STATUS_NONE 0xff

#define MAX_DISKS           4
#define MAX_REQUEST_SECTORS 128 // 64 KiB a request
#define MAX_REQUEST_BUFS    20  // its header, 17 pages at most, and its status

struct request_header {
    uint32_t type, reserved;
    uint64_t sector;
};

struct virtio_blk {
    struct blkdev dev;
    struct virtio_dev virtio;
    struct virtq queue;
    struct mutex lock; // one request at a time
    // in a page of its own, with the status after it
    struct request_header *header;
    volatile uint8_t *status;
    volatile bool done;
    struct waitq wait_queue;
    char name[8];
};

// A request being put together: the pieces of memory it is made of.
struct request {
    struct vq_buf bufs[MAX_REQUEST_BUFS];
    int count;
};

static struct virtio_blk disks[MAX_DISKS];
static int disk_count;

static void handle_done(struct virtq *queue) {
    struct virtio_blk *disk = queue->priv;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    while (virtq_pop(queue, nullptr)) {
        disk->done = true;
    }
    waitq_wakeup_all(&disk->wait_queue);
    spin_unlock_irqrestore(&sched_lock, flags);
}

// A request of its header alone, so far. Under disk->lock, as all that follows.
static void start_request(struct virtio_blk *disk, struct request *request,
                          uint32_t type, uint64_t lba) {
    *disk->header = (struct request_header){.type = type, .sector = lba};
    *disk->status = STATUS_NONE;
    request->bufs[0] = (struct vq_buf){kvirt_to_phys(disk->header),
                                       sizeof(*disk->header), false};
    request->count = 1;
}

// The data joins the request, page by page as the device needs it. False if
// there is no room for all of it: the request is then as it was.
static bool add_data(struct request *request, void *data, size_t len,
                     bool device_writes) {
    int old_count = request->count;
    struct vq_buf old_last = request->bufs[old_count - 1];
    for (uint8_t *pos = data; len;) {
        // Find what is left of this page
        size_t page_left = PAGE_SIZE - ((uintptr_t)pos & (PAGE_SIZE - 1));
        size_t chunk = len < page_left ? len : page_left;
        uintptr_t paddr = kvirt_to_phys(pos);

        // Join it to the last piece, or start a new one; the status needs the
        // last place
        struct vq_buf *last = &request->bufs[request->count - 1];
        bool follows = request->count > 1 && last->paddr + last->len == paddr;
        if (paddr && follows) {
            last->len += (uint32_t)chunk;
        } else if (paddr && request->count < MAX_REQUEST_BUFS - 1) {
            request->bufs[request->count++] =
                (struct vq_buf){paddr, chunk, device_writes};
        } else {
            request->count = old_count;
            request->bufs[old_count - 1] = old_last;
            return false;
        }
        pos += chunk;
        len -= chunk;
    }
    return true;
}

// The request to the device, and back once it is done.
static int submit(struct virtio_blk *disk, struct request *request) {
    // Add the status byte last: the device writes its answer there
    request->bufs[request->count++] =
        (struct vq_buf){kvirt_to_phys((void *)disk->status), 1, true};

    // Put it in the queue; kick
    disk->done = false;
    int err = virtq_add(&disk->queue, request->bufs, request->count, disk);
    if (err) {
        return err;
    }
    virtq_kick(&disk->queue);

    // Wait for it
    if (disk->queue.polled) {
        while (!virtq_pop(&disk->queue, nullptr)) {
        }
    } else {
        uint64_t flags = spin_lock_irqsave(&sched_lock);
        while (!disk->done) {
            waitq_sleep(&disk->wait_queue);
        }
        spin_unlock_irqrestore(&sched_lock, flags);
    }

    // Return its status
    return *disk->status == STATUS_OK ? 0 : -EIO;
}

// Consecutive sectors, in as many requests as they need.
static int transfer(struct virtio_blk *disk, uint64_t lba, uint32_t count,
                    void *data, bool write) {
    uint8_t *pos = data;
    while (count) {
        uint32_t chunk =
            count < MAX_REQUEST_SECTORS ? count : MAX_REQUEST_SECTORS;
        size_t size = (size_t)chunk * SECTOR_SIZE;
        struct request request;
        start_request(disk, &request, write ? REQUEST_WRITE : REQUEST_READ,
                      lba);
        int err = add_data(&request, pos, size, !write) ? submit(disk, &request)
                                                        : -EIO;
        if (err) {
            return err;
        }
        lba += chunk;
        count -= chunk;
        pos += size;
    }
    return 0;
}

static int rw_sectors(struct blkdev *dev, uint64_t lba, uint32_t count,
                      void *data, bool write) {
    struct virtio_blk *disk = dev->priv;
    if (lba + count > dev->sectors) {
        return -EINVAL;
    }
    mutex_lock(&disk->lock);
    int err = transfer(disk, lba, count, data, write);
    mutex_unlock(&disk->lock);
    return err;
}

static int read_sectors(struct blkdev *dev, uint64_t lba, uint32_t count,
                        void *buf) {
    return rw_sectors(dev, lba, count, buf, false);
}

static int write_sectors(struct blkdev *dev, uint64_t lba, uint32_t count,
                         const void *buf) {
    return rw_sectors(dev, lba, count, (void *)buf, true);
}

// The device's write cache out to the medium: a request of no data, the status
// alone.
static int flush_cache(struct blkdev *dev) {
    struct virtio_blk *disk = dev->priv;
    struct request request;
    mutex_lock(&disk->lock);
    start_request(disk, &request, REQUEST_FLUSH, 0);
    int err = submit(disk, &request);
    mutex_unlock(&disk->lock);
    return err;
}

static uint64_t read_capacity(const struct virtio_dev *virtio) {
    volatile uint32_t *halves =
        (volatile uint32_t *)(virtio->config + CONFIG_CAPACITY);
    return halves[0] | (uint64_t)halves[1] << 32;
}

static void attach_disk(struct pci_dev *pci) {
    // Open it; agree on the features
    struct virtio_blk *disk = &disks[disk_count];
    struct virtio_dev *virtio = &disk->virtio;
    uint64_t features;
    if (virtio_open(pci, virtio) || !virtio->config ||
        virtio_negotiate_features(virtio, FEATURE_FLUSH, &features)) {
        printf("virtio-blk: %02x:%02x.%x: not a device to drive\n", pci->bus,
               pci->slot, pci->func);
        return;
    }

    // Set up its queue, and a page for the header and status
    uintptr_t paddr = pmm_alloc_page();
    if (!paddr || virtq_init(virtio, &disk->queue, 0, handle_done, disk)) {
        virtio_set_failed(virtio);
        return;
    }
    disk->header = phys_to_virt(paddr);
    disk->status = (volatile uint8_t *)(disk->header + 1);
    mutex_init(&disk->lock);
    waitq_init(&disk->wait_queue);

    // Give it a name, and its place among the block devices
    disk->name[0] = 'v';
    disk->name[1] = 'd';
    disk->name[2] = 'a' + disk_count;
    disk->name[3] = 0;

    bool has_cache = (features & FEATURE_FLUSH) != 0;
    disk->dev = (struct blkdev){.name = disk->name,
                                .sectors = read_capacity(virtio),
                                .read = read_sectors,
                                .write = write_sectors,
                                .flush = has_cache ? flush_cache : nullptr,
                                .priv = disk};

    // Mark it ready; register it
    virtio_set_ready(virtio);
    printf("virtio-blk: %s, %lu sectors (%lu MiB)%s%s\n", disk->name,
           disk->dev.sectors, disk->dev.sectors >> 11,
           disk->queue.polled ? ", polled" : "",
           has_cache ? ", write cache" : "");
    blk_register(&disk->dev);
    disk_count++;
}

void virtio_blk_init() {
    struct pci_dev *pci;
    for (int i = 0; (pci = pci_get_device(i)) && disk_count < MAX_DISKS; i++) {
        if (pci->vendor == VIRTIO_VENDOR && pci->device == VIRTIO_BLK_ID) {
            attach_disk(pci);
        }
    }
}
