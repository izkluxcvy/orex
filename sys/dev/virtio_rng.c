#include <stddef.h>
#include <stdint.h>

#include <printf.h>
#include <random.h>
#include <virtio.h>

#include "../mm/pmm.h"
#include "pmap.h"

// virtio's entropy device: a buffer always offered; each fill goes into the
// pool, credited.

#define VIRTIO_RNG_ID 0x1044 // modern device id: 0x1040 + 4
#define BUF_SIZE      64
// enough for a seed, then no more: the pool needs no stream of it
#define MAX_FILLS   8
#define POLL_ROUNDS 10'000'000

static struct virtio_dev rng_device;
static struct virtq rng_queue;
static uint8_t *buf;
static int fill_count;

static void offer_buf() {
    struct vq_buf empty = {
        .paddr = kvirt_to_phys(buf), .len = BUF_SIZE, .write = true};
    if (virtq_add(&rng_queue, &empty, 1, buf) == 0) {
        virtq_kick(&rng_queue);
    }
}

// The buffer, if the device has filled it, into the pool; and then offered
// again.
static void take_filled(struct virtq *queue) {
    uint32_t size;
    while (virtq_pop(queue, &size)) {
        if (size > BUF_SIZE) {
            size = BUF_SIZE;
        }
        random_add(buf, size, (int)size * 8);
        fill_count++;
        if (fill_count < MAX_FILLS) {
            offer_buf();
        }
    }
}

static struct pci_dev *find_device() {
    struct pci_dev *pci;
    for (int i = 0; (pci = pci_get_device(i)); i++) {
        if (pci->vendor == VIRTIO_VENDOR && pci->device == VIRTIO_RNG_ID) {
            return pci;
        }
    }
    return nullptr;
}

void virtio_rng_init() {
    // Open the device, with no features
    struct pci_dev *pci = find_device();
    uint64_t features;
    if (!pci || virtio_open(pci, &rng_device) ||
        virtio_negotiate_features(&rng_device, 0, &features)) {
        return;
    }

    // Set up queue 0, and get a page
    if (virtq_init(&rng_device, &rng_queue, 0, take_filled, nullptr) != 0) {
        virtio_set_failed(&rng_device);
        return;
    }
    uintptr_t page = pmm_alloc_page();
    if (!page) {
        virtio_set_failed(&rng_device);
        return;
    }
    buf = phys_to_virt(page);

    // Start it; without interrupts, wait here for a seed's worth
    virtio_set_ready(&rng_device);
    printf("virtio-rng: pci %x:%x.%x%s\n", pci->bus, pci->slot, pci->func,
           rng_queue.polled ? " (polled)" : "");
    offer_buf();
    for (long i = 0;
         rng_queue.polled && i < POLL_ROUNDS && fill_count < MAX_FILLS; i++) {
        take_filled(&rng_queue);
    }
}
