/*
 * Shared memory ABI between fbcon (the graphical console PD) and posix_server.
 * Exposes framebuffer geometry, ownership (text console vs /dev/fb0 graphics),
 * and lock-free input event rings for /dev/input/event0 (kbd) & event1 (mouse).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef SEL4POSIX_FBCON_IPC_H
#define SEL4POSIX_FBCON_IPC_H

#include <stdint.h>

#define FBCON_RING_SIZE 128

struct fbcon_ev {
    uint16_t type;
    uint16_t code;
    int32_t value;
};

struct fbcon_ring {
    volatile uint32_t head;     /* written by fbcon */
    volatile uint32_t tail;     /* written by posix_server */
    struct fbcon_ev ev[FBCON_RING_SIZE];
};

struct fbcon_ipc {
    uint32_t magic;             /* 0x46424330 ('FBC0') */
    uint32_t fb_w;
    uint32_t fb_h;
    uint32_t fb_stride;         /* pixels per line */
    uint32_t fb_bpp;
    volatile uint32_t fb_owner; /* 0 = fbcon text console, 1 = /dev/fb0 graphics */
    volatile uint32_t active_vt;/* 0..3 */
    volatile uint32_t vt_seq;   /* incremented by fbcon on Alt+F1..F4 */
    struct fbcon_ring kbd;
    struct fbcon_ring mouse;
};

#define FBCON_MAGIC 0x46424330U

/* Linux evdev event types and common codes */
#define EV_SYN       0x00
#define EV_KEY       0x01
#define EV_REL       0x02
#define EV_ABS       0x03

#define SYN_REPORT   0

#define REL_X        0x00
#define REL_Y        0x01
#define REL_WHEEL    0x08

#define ABS_X        0x00
#define ABS_Y        0x01

#define BTN_LEFT     0x110
#define BTN_RIGHT    0x111
#define BTN_MIDDLE   0x112

static inline void fbcon_ring_push(struct fbcon_ring *r, uint16_t type, uint16_t code, int32_t value)
{
    uint32_t h = r->head;
    uint32_t next = (h + 1) & (FBCON_RING_SIZE - 1);
    if (next == r->tail) return;        /* full: drop newest */
    r->ev[h].type = type;
    r->ev[h].code = code;
    r->ev[h].value = value;
    __atomic_store_n(&r->head, next, __ATOMIC_RELEASE);
}

static inline int fbcon_ring_pop(struct fbcon_ring *r, struct fbcon_ev *out)
{
    uint32_t t = r->tail;
    if (t == __atomic_load_n(&r->head, __ATOMIC_ACQUIRE)) return 0;
    *out = r->ev[t];
    __atomic_store_n(&r->tail, (t + 1) & (FBCON_RING_SIZE - 1), __ATOMIC_RELEASE);
    return 1;
}

static inline int fbcon_ring_empty(const struct fbcon_ring *r)
{
    return r->tail == __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
}

#endif
