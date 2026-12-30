#pragma once

#include <stddef.h>
#include <stdint.h>

#include <pci.h>
#include <spinlock.h>

// virtio 1.0 over PCI: the transport, and split virtqueues for the device
// drivers on it.

#define VIRTIO_VENDOR      0x1af4
#define VIRTIO_F_VERSION_1 (1ull << 32)

struct virtio_dev {
    struct pci_dev *pci;
    volatile uint8_t *common, *isr, *config; // the capabilities' windows
    volatile uint8_t *notify;
    uint32_t notify_multiplier;
};

struct vq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags, next;
};

struct vq_avail {
    uint16_t flags, idx, ring[];
};

struct vq_used_elem {
    uint32_t id, len;
};

struct vq_used {
    uint16_t flags, idx;
    struct vq_used_elem ring[];
};

struct virtq {
    struct virtio_dev *dev;
    uint16_t index, size;
    struct vq_desc *desc;
    struct vq_avail *avail;
    struct vq_used *used;
    volatile uint16_t *notify;
    uint16_t free_head, free_count; // the unused descriptors, linked by next
    uint16_t last_used;             // used->idx up to which we have taken
    void **cookies;                 // each chain's, by its first descriptor
    uint16_t *chain_lengths;
    struct spinlock lock;
    bool polled; // no interrupt: the driver looks
    void (*handle_used)(
        struct virtq *queue); // from the interrupt, with used buffers to take
    void *priv;
};

// A piece of a request: physical memory, which the device reads, or with write
// set fills.
struct vq_buf {
    uintptr_t paddr;
    uint32_t len;
    bool write;
};

// The device's registers mapped, reset, and told a driver is here; 0 or an
// error.
int virtio_open(struct pci_dev *pci, struct virtio_dev *dev);
// What both want, VERSION_1 among it, agreed: in *agreed; 0, or an error if it
// will not do.
int virtio_negotiate_features(struct virtio_dev *dev, uint64_t wanted,
                              uint64_t *agreed);
// Queue `index` made and on, its interrupt calling handle_used.
int virtq_init(struct virtio_dev *dev, struct virtq *queue, uint16_t index,
               void (*handle_used)(struct virtq *queue), void *priv);
// Everything set up: the device may go.
void virtio_set_ready(struct virtio_dev *dev);
void virtio_set_failed(struct virtio_dev *dev);

// A chain of n pieces offered, under cookie; -ENOSPC if the queue is too full.
int virtq_add(struct virtq *queue, const struct vq_buf *bufs, int count,
              void *cookie);
void virtq_kick(struct virtq *queue);
// A finished chain's cookie, and how much the device wrote; null if none has
// finished.
void *virtq_pop(struct virtq *queue, uint32_t *len);

void virtio_blk_init();
void virtio_rng_init();
