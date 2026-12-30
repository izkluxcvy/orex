#include <stddef.h>
#include <stdint.h>

#include <printf.h>
#include <random.h>
#include <virtio.h>

#include "../mm/pmm.h"
#include <pmap.h>

#define VIRTIO_RNG_ID 0x1044
#define RNG_BYTES     64
#define POLL_ROUNDS   10'000'000

static struct virtio_dev vd;
static struct virtq q;
static uint8_t *buf;
static int fills;

static void offer() {
    struct vq_buf b = {kvirt_to_phys(buf), RNG_BYTES, 1};
    if (virtq_add(&q, &b, 1, buf) == 0) {
        virtq_kick(&q);
    }
}

static void take(uint32_t len) {
    random_add(buf, len > RNG_BYTES ? RNG_BYTES : len,
               (int)(len > RNG_BYTES ? RNG_BYTES : len) * 8);
    if (++fills < 8) {
        offer();
    }
}

static void on_done(struct virtq *vq) {
    uint32_t len;
    while (virtq_pop(vq, &len)) {
        take(len);
    }
}

void virtio_rng_init() {
    // Find device
    struct pci_dev *pci = nullptr;
    for (int i = 0; pci_get_device(i); i++) {
        if (pci_get_device(i)->vendor == VIRTIO_VENDOR &&
            pci_get_device(i)->device == VIRTIO_RNG_ID) {
            pci = pci_get_device(i);
            break;
        }
    }

    // Open device
    uint64_t features;
    if (!pci || virtio_open(pci, &vd) ||
        virtio_negotiate_features(&vd, 0, &features)) {
        return;
    }

    // Setup
    uintptr_t pa = pmm_alloc_page();
    if (!pa || virtq_init(&vd, &q, 0, on_done, nullptr)) {
        virtio_set_failed(&vd);
        return;
    }

    // Ready
    buf = phys_to_virt(pa);
    virtio_set_ready(&vd);
    printf("virtio-rng: pci %x:%x.%x%s\n", pci->bus, pci->slot, pci->func,
           q.polled ? " (polled)" : "");

    // Offer a buffer
    offer();
    if (q.polled) {
        uint32_t len;
        for (long i = 0; i < POLL_ROUNDS && fills < 8; i++) {
            if (virtq_pop(&q, &len)) {
                take(len);
            }
        }
    }
}
