/*
 * Minimal virtio-input (virtio-mmio v2) driver for keyboard & tablet/mouse.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "vinput.h"
#include <stdbool.h>
#include <stddef.h>

#define VQ_N 32

/* virtio-mmio registers */
#define MMIO_MAGIC        0x000
#define MMIO_VERSION      0x004
#define MMIO_DEVICE_ID    0x008
#define MMIO_DEV_FEAT     0x010
#define MMIO_DEV_FEAT_SEL 0x014
#define MMIO_DRV_FEAT     0x020
#define MMIO_DRV_FEAT_SEL 0x024
#define MMIO_QUEUE_SEL    0x030
#define MMIO_QUEUE_MAX    0x034
#define MMIO_QUEUE_NUM    0x038
#define MMIO_QUEUE_READY  0x044
#define MMIO_QUEUE_NOTIFY 0x050
#define MMIO_INT_STATUS   0x060
#define MMIO_INT_ACK      0x064
#define MMIO_STATUS       0x070
#define MMIO_DESC_LOW     0x080
#define MMIO_DESC_HIGH    0x084
#define MMIO_AVAIL_LOW    0x090
#define MMIO_AVAIL_HIGH   0x094
#define MMIO_USED_LOW     0x0a0
#define MMIO_USED_HIGH    0x0a4

struct vring_desc { uint64_t addr; uint32_t len; uint16_t flags; uint16_t next; };
struct vring_avail { uint16_t flags, idx, ring[VQ_N]; };
struct vring_used_elem { uint32_t id, len; };
struct vring_used { uint16_t flags, idx; struct vring_used_elem ring[VQ_N]; };
struct virtio_ev { uint16_t type, code; int32_t value; };

struct vinput_dev {
    uintptr_t mmio;
    volatile struct vring_desc *desc;
    volatile struct vring_avail *avail;
    volatile struct vring_used *used;
    volatile struct virtio_ev *evs;
    uint16_t last_used;
    bool ok;
};

static struct vinput_dev devs[2];

static inline uint32_t r32(uintptr_t b, uint32_t o) { return *(volatile uint32_t *)(b + o); }
static inline void w32(uintptr_t b, uint32_t o, uint32_t v) { *(volatile uint32_t *)(b + o) = v; }
static inline void mb(void) { __asm__ volatile("dmb sy" ::: "memory"); }

void vinput_init(int dev_idx, uintptr_t mmio, uintptr_t dma_vaddr, uint64_t dma_paddr)
{
    if (dev_idx < 0 || dev_idx >= 2 || !mmio) return;
    struct vinput_dev *d = &devs[dev_idx];
    if (r32(mmio, MMIO_MAGIC) != 0x74726976 || r32(mmio, MMIO_DEVICE_ID) != 18) return;

    w32(mmio, MMIO_STATUS, 0);
    w32(mmio, MMIO_STATUS, 1 | 2);          /* ACKNOWLEDGE | DRIVER */
    w32(mmio, MMIO_DEV_FEAT_SEL, 1);
    uint32_t fhi = r32(mmio, MMIO_DEV_FEAT);
    w32(mmio, MMIO_DRV_FEAT_SEL, 0); w32(mmio, MMIO_DRV_FEAT, 0);
    w32(mmio, MMIO_DRV_FEAT_SEL, 1); w32(mmio, MMIO_DRV_FEAT, fhi & 1); /* VIRTIO_F_VERSION_1 */
    w32(mmio, MMIO_STATUS, 1 | 2 | 8);      /* FEATURES_OK */

    /* Layout inside 4 KiB dma page: desc[32] (512B), avail (72B), used at +1024, evs[32] at +2048 */
    d->mmio = mmio;
    d->desc = (volatile struct vring_desc *)dma_vaddr;
    d->avail = (volatile struct vring_avail *)(dma_vaddr + 512);
    d->used = (volatile struct vring_used *)(dma_vaddr + 1024);
    d->evs = (volatile struct virtio_ev *)(dma_vaddr + 2048);
    for (size_t i = 0; i < 4096; i++) ((volatile uint8_t *)dma_vaddr)[i] = 0;

    w32(mmio, MMIO_QUEUE_SEL, 0);
    if (r32(mmio, MMIO_QUEUE_MAX) < VQ_N) return;
    w32(mmio, MMIO_QUEUE_NUM, VQ_N);
    uint64_t p_desc = dma_paddr, p_avail = dma_paddr + 512, p_used = dma_paddr + 1024;
    w32(mmio, MMIO_DESC_LOW, (uint32_t)p_desc);   w32(mmio, MMIO_DESC_HIGH, (uint32_t)(p_desc >> 32));
    w32(mmio, MMIO_AVAIL_LOW, (uint32_t)p_avail); w32(mmio, MMIO_AVAIL_HIGH, (uint32_t)(p_avail >> 32));
    w32(mmio, MMIO_USED_LOW, (uint32_t)p_used);   w32(mmio, MMIO_USED_HIGH, (uint32_t)(p_used >> 32));

    for (uint16_t i = 0; i < VQ_N; i++) {
        d->desc[i].addr = dma_paddr + 2048 + (uint64_t)i * sizeof(struct virtio_ev);
        d->desc[i].len = sizeof(struct virtio_ev);
        d->desc[i].flags = 2;               /* VRING_DESC_F_WRITE */
        d->avail->ring[i] = i;
    }
    mb();
    d->avail->idx = VQ_N;
    mb();
    w32(mmio, MMIO_QUEUE_READY, 1);
    w32(mmio, MMIO_STATUS, 1 | 2 | 8 | 4);  /* DRIVER_OK */
    mb();
    w32(mmio, MMIO_QUEUE_NOTIFY, 0);
    d->ok = true;
}

void vinput_irq(int dev_idx, vinput_ev_fn cb)
{
    if (dev_idx < 0 || dev_idx >= 2) return;
    struct vinput_dev *d = &devs[dev_idx];
    if (!d->ok) return;
    uint32_t st = r32(d->mmio, MMIO_INT_STATUS);
    if (st) w32(d->mmio, MMIO_INT_ACK, st);
    bool posted = false;
    mb();
    while (d->last_used != d->used->idx) {
        uint16_t id = (uint16_t)d->used->ring[d->last_used % VQ_N].id;
        if (id < VQ_N && cb)
            cb(dev_idx, d->evs[id].type, d->evs[id].code, d->evs[id].value);
        d->avail->ring[d->avail->idx % VQ_N] = id;
        mb();
        d->avail->idx++;
        d->last_used++;
        posted = true;
    }
    if (posted) { mb(); w32(d->mmio, MMIO_QUEUE_NOTIFY, 0); }
}
