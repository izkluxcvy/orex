#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <kmalloc.h>
#include <printf.h>
#include <virtio.h>

#include "../mm/pmm.h"
#include "irq.h"
#include "pmap.h"

// The PCI capability: its fields by offset, and the windows on the registers it
// can describe.
#define CAP_VENDOR            0x09
#define CAP_WINDOW_TYPE       3
#define CAP_BAR               4
#define CAP_OFFSET            8
#define CAP_LENGTH            12
#define CAP_NOTIFY_MULTIPLIER 16

#define WINDOW_COMMON 1
#define WINDOW_NOTIFY 2
#define WINDOW_ISR    3
#define WINDOW_DEVICE 4

// The common configuration's registers, by offset.
#define COMMON_DEVICE_FEATURE_SELECT 0x00
#define COMMON_DEVICE_FEATURES       0x04
#define COMMON_DRIVER_FEATURE_SELECT 0x08
#define COMMON_DRIVER_FEATURES       0x0c
#define COMMON_CONFIG_VECTOR         0x10
#define COMMON_STATUS                0x14
#define COMMON_QUEUE_SELECT          0x16
#define COMMON_QUEUE_SIZE            0x18
#define COMMON_QUEUE_VECTOR          0x1a
#define COMMON_QUEUE_ENABLE          0x1c
#define COMMON_QUEUE_NOTIFY_OFFSET   0x1e
#define COMMON_QUEUE_DESC            0x20
#define COMMON_QUEUE_AVAIL           0x28
#define COMMON_QUEUE_USED            0x30

#define STATUS_ACKNOWLEDGE 1
#define STATUS_DRIVER      2
#define STATUS_DRIVER_OK   4
#define STATUS_FEATURES_OK 8
#define STATUS_FAILED      128

#define RESET_TRIES 1000000

#define DESC_NEXT      1
#define DESC_WRITE     2
#define NO_VECTOR      0xffff
#define MAX_QUEUE_SIZE 256 // a page of descriptors

// A register, to read or to assign to.
#define REG8(base, offset)  (*(volatile uint8_t *)((base) + (offset)))
#define REG16(base, offset) (*(volatile uint16_t *)((base) + (offset)))
#define REG32(base, offset) (*(volatile uint32_t *)((base) + (offset)))

static struct virtq *queue_by_vector[256];

// As two halves, as the spec allows.
static void write_reg64(volatile uint8_t *base, unsigned offset,
                        uint64_t value) {
    REG32(base, offset) = (uint32_t)value;
    REG32(base, offset + 4) = value >> 32;
}

static volatile uint8_t *map_window(struct pci_dev *pci, uint8_t cap) {
    uint8_t bar = pci_read8(pci, cap + CAP_BAR);
    uint32_t offset = pci_read32(pci, cap + CAP_OFFSET);
    uint32_t len = pci_read32(pci, cap + CAP_LENGTH);
    return len ? pci_map_bar(pci, bar, offset, len) : nullptr;
}

// Maps the windows its capabilities describe: the first of each type that can
// be mapped.
static void map_windows(struct virtio_dev *dev) {
    struct pci_dev *pci = dev->pci;
    for (uint8_t cap = pci_find_cap(pci, CAP_VENDOR, 0); cap;
         cap = pci_find_cap(pci, CAP_VENDOR, cap)) {
        // Choose the pointer to fill in
        volatile uint8_t **window;
        uint8_t type = pci_read8(pci, cap + CAP_WINDOW_TYPE);
        switch (type) {
        case WINDOW_COMMON:
            window = &dev->common;
            break;
        case WINDOW_NOTIFY:
            window = &dev->notify;
            break;
        case WINDOW_ISR:
            window = &dev->isr;
            break;
        case WINDOW_DEVICE:
            window = &dev->config;
            break;
        default:
            continue;
        }

        // Map it, unless an earlier one did
        if (*window) {
            continue;
        }
        *window = map_window(pci, cap);
        if (type == WINDOW_NOTIFY) {
            dev->notify_multiplier =
                pci_read32(pci, cap + CAP_NOTIFY_MULTIPLIER);
        }
    }
}

int virtio_open(struct pci_dev *pci, struct virtio_dev *dev) {
    // Map its windows
    *dev = (struct virtio_dev){.pci = pci};
    map_windows(dev);
    if (!dev->common || !dev->notify) {
        return -ENODEV; // not a modern device
    }

    // Reset it, and wait for that
    pci_enable(pci);
    REG8(dev->common, COMMON_STATUS) = 0;
    for (int i = 0; i < RESET_TRIES && REG8(dev->common, COMMON_STATUS); i++) {
    }

    // Say that we know it, then that we can drive it
    REG8(dev->common, COMMON_STATUS) = STATUS_ACKNOWLEDGE;
    REG8(dev->common, COMMON_STATUS) = STATUS_ACKNOWLEDGE | STATUS_DRIVER;
    return 0;
}

// The feature bits are 64, seen 32 at a time: a select register says which
// half.
static uint64_t read_offered_features(struct virtio_dev *dev) {
    REG32(dev->common, COMMON_DEVICE_FEATURE_SELECT) = 0;
    uint64_t features = REG32(dev->common, COMMON_DEVICE_FEATURES);
    REG32(dev->common, COMMON_DEVICE_FEATURE_SELECT) = 1;
    return features | (uint64_t)REG32(dev->common, COMMON_DEVICE_FEATURES)
                          << 32;
}

static void write_chosen_features(struct virtio_dev *dev, uint64_t features) {
    REG32(dev->common, COMMON_DRIVER_FEATURE_SELECT) = 0;
    REG32(dev->common, COMMON_DRIVER_FEATURES) = (uint32_t)features;
    REG32(dev->common, COMMON_DRIVER_FEATURE_SELECT) = 1;
    REG32(dev->common, COMMON_DRIVER_FEATURES) = features >> 32;
}

int virtio_negotiate_features(struct virtio_dev *dev, uint64_t wanted,
                              uint64_t *agreed) {
    // Choose from what it offers; VERSION_1 is a must
    uint64_t chosen =
        read_offered_features(dev) & (wanted | VIRTIO_F_VERSION_1);
    if (!(chosen & VIRTIO_F_VERSION_1)) {
        virtio_set_failed(dev);
        return -ENODEV;
    }

    // Tell it; does it agree?
    write_chosen_features(dev, chosen);
    REG8(dev->common, COMMON_STATUS) |= STATUS_FEATURES_OK;
    if (!(REG8(dev->common, COMMON_STATUS) & STATUS_FEATURES_OK)) {
        virtio_set_failed(dev);
        return -ENODEV; // refused
    }
    *agreed = chosen;
    return 0;
}

static void handle_irq(struct trapframe *frame) {
    struct virtq *queue = queue_by_vector[frame->vector & 0xff];
    if (queue && queue->handle_used) {
        queue->handle_used(queue);
    }
}

// A zeroed page, by its direct-map address.
static void *alloc_page() {
    uintptr_t paddr = pmm_alloc_page();
    return paddr ? phys_to_virt(paddr) : nullptr;
}

// The three arrays the device shares, and our own records of the chains.
static int alloc_arrays(struct virtq *queue) {
    queue->desc = alloc_page();
    queue->avail = alloc_page();
    queue->used = alloc_page();
    queue->cookies = kmalloc(queue->size * sizeof(*queue->cookies));
    queue->chain_lengths = kmalloc(queue->size * sizeof(*queue->chain_lengths));
    if (!queue->desc || !queue->avail || !queue->used || !queue->cookies ||
        !queue->chain_lengths) {
        return -ENOMEM;
    }

    // Put every descriptor on the free list
    for (uint16_t i = 0; i < queue->size; i++) {
        queue->desc[i].next = i + 1;
    }
    queue->free_count = queue->size;
    return 0;
}

// An interrupt of its own for the queue; polled if there is none to have.
static void route_interrupt(struct virtq *queue) {
    // Ask for a vector, and point the device's message at it
    struct virtio_dev *dev = queue->dev;
    uint8_t vector = irq_alloc_vector();
    queue->polled = true;
    if (vector && pci_route_msix(dev->pci, queue->index, vector) == 0) {
        queue_by_vector[vector] = queue;
        irq_register(vector, handle_irq);

        // Tell the device which message is this queue's: it may refuse
        REG16(dev->common, COMMON_QUEUE_VECTOR) = queue->index;
        queue->polled = REG16(dev->common, COMMON_QUEUE_VECTOR) != queue->index;
    }

    // No interrupt: say so
    if (queue->polled) {
        REG16(dev->common, COMMON_QUEUE_VECTOR) = NO_VECTOR;
    }
    REG16(dev->common, COMMON_CONFIG_VECTOR) =
        NO_VECTOR; // nor for changes of configuration
}

int virtq_init(struct virtio_dev *dev, struct virtq *queue, uint16_t index,
               void (*handle_used)(struct virtq *queue), void *priv) {
    // Choose the queue; ask how big it may be
    REG16(dev->common, COMMON_QUEUE_SELECT) = index;
    uint16_t size = REG16(dev->common, COMMON_QUEUE_SIZE);
    if (!size) {
        return -ENODEV;
    }
    size = size > MAX_QUEUE_SIZE ? MAX_QUEUE_SIZE
                                 : size; // a power of two either way

    // Set up our side of it
    *queue = (struct virtq){.dev = dev,
                            .index = index,
                            .size = size,
                            .handle_used = handle_used,
                            .priv = priv};
    spin_lock_init(&queue->lock, "virtq");
    int err = alloc_arrays(queue);
    if (err) {
        return err;
    }

    // Find where to notify it; get it an interrupt
    uint16_t notify_offset = REG16(dev->common, COMMON_QUEUE_NOTIFY_OFFSET);
    queue->notify =
        (volatile uint16_t *)(dev->notify +
                              notify_offset * dev->notify_multiplier);
    route_interrupt(queue);

    // Tell the device where the arrays are; turn the queue on
    REG16(dev->common, COMMON_QUEUE_SIZE) = size;
    write_reg64(dev->common, COMMON_QUEUE_DESC, kvirt_to_phys(queue->desc));
    write_reg64(dev->common, COMMON_QUEUE_AVAIL, kvirt_to_phys(queue->avail));
    write_reg64(dev->common, COMMON_QUEUE_USED, kvirt_to_phys(queue->used));
    REG16(dev->common, COMMON_QUEUE_ENABLE) = 1;
    return 0;
}

void virtio_set_ready(struct virtio_dev *dev) {
    REG8(dev->common, COMMON_STATUS) |= STATUS_DRIVER_OK;
}
void virtio_set_failed(struct virtio_dev *dev) {
    REG8(dev->common, COMMON_STATUS) |= STATUS_FAILED;
}

int virtq_add(struct virtq *queue, const struct vq_buf *bufs, int count,
              void *cookie) {
    // Check there is room for as many descriptors
    uint64_t flags = spin_lock_irqsave(&queue->lock);
    if (count <= 0 || count > queue->free_count) {
        spin_unlock_irqrestore(&queue->lock, flags);
        return -ENOSPC;
    }

    // Chain them from the free list: each one's next is already the one to use
    // after it
    uint16_t head = queue->free_head, index = head;
    for (int i = 0; i < count; i++) {
        struct vq_desc *desc = &queue->desc[index];
        desc->addr = bufs[i].paddr;
        desc->len = bufs[i].len;
        desc->flags =
            (bufs[i].write ? DESC_WRITE : 0) | (i + 1 < count ? DESC_NEXT : 0);
        index = desc->next;
    }

    // Cut them off the free list; remember the chain
    queue->free_head = index;
    queue->free_count -= (uint16_t)count;
    queue->cookies[head] = cookie;
    queue->chain_lengths[head] = count;

    // Offer the head
    queue->avail->ring[queue->avail->idx % queue->size] = head;
    __atomic_thread_fence(
        __ATOMIC_RELEASE); // the ring entry before the index the device reads
    queue->avail->idx++;
    spin_unlock_irqrestore(&queue->lock, flags);
    return 0;
}

void virtq_kick(struct virtq *queue) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    *queue->notify = queue->index;
}

void *virtq_pop(struct virtq *queue, uint32_t *len) {
    // Check if anything is used
    uint64_t flags = spin_lock_irqsave(&queue->lock);
    if (queue->last_used ==
        __atomic_load_n(&queue->used->idx, __ATOMIC_ACQUIRE)) {
        spin_unlock_irqrestore(&queue->lock, flags);
        return nullptr;
    }

    // Take it
    struct vq_used_elem used =
        queue->used->ring[queue->last_used % queue->size];
    queue->last_used++;

    // Put its chain back on the free list
    uint16_t head = used.id, last = head;
    for (uint16_t i = 1; i < queue->chain_lengths[head]; i++) {
        last = queue->desc[last].next;
    }
    queue->desc[last].next = queue->free_head;
    queue->free_head = head;
    queue->free_count += queue->chain_lengths[head];

    // Hand back the cookie
    void *cookie = queue->cookies[head];
    spin_unlock_irqrestore(&queue->lock, flags);
    if (len) {
        *len = used.len;
    }
    return cookie;
}
