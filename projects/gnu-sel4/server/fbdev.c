/*
 * /dev/fb0 (framebuffer with mmap + ioctl) and /dev/input/event0..1 (evdev)
 * backed by fbcon's shared memory (fb_base + fb_ipc_vaddr).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <os/sddf.h>
#include <string.h>
#include <sel4posix/fbcon_ipc.h>
#include "server.h"
#include "vfs.h"

uintptr_t fb_base;
uintptr_t fb_ipc_vaddr;

static struct fbcon_ipc *ipc(void)
{
    struct fbcon_ipc *p = (struct fbcon_ipc *)fb_ipc_vaddr;
    return (p && p->magic == FBCON_MAGIC) ? p : NULL;
}

static size_t fb_bytes(void)
{
    struct fbcon_ipc *p = ipc();
    uint32_t h = p ? p->fb_h : 800;
    uint32_t st = p ? p->fb_stride : 1280;
    return (size_t)st * h * 4;
}

static waitmask_t ev_waiters;

void fbdev_notified(unsigned ch)
{
    (void)ch;
    /* Wake any process sleeping in read()/poll() on /dev/input/event* */
    proc_wake_mask(ev_waiters);
    ev_waiters = 0;
}

/* ---------------- /dev/fb0 ---------------- */

struct linux_fb_var {
    uint32_t xres, yres, xres_virtual, yres_virtual, xoffset, yoffset;
    uint32_t bits_per_pixel, grayscale;
    uint32_t red[3], green[3], blue[3], transp[3];
    uint32_t nonstd, activate, height, width, accel_flags;
    uint32_t pixclock, left_margin, right_margin, upper_margin, lower_margin;
    uint32_t hsync_len, vsync_len, sync, vmode, rotate, colorspace, reserved[4];
};

struct linux_fb_fix {
    char id[16];
    uint64_t smem_start;
    uint32_t smem_len, type, type_aux, visual;
    uint16_t xpanstep, ypanstep, ywrapstep;
    uint32_t line_length;
    uint64_t mmio_start;
    uint32_t mmio_len, accel;
    uint16_t capabilities, reserved[2];
};

/* Programs with the screen mapped (the greeter and the session's compositor may both have it):
 * the text console comes back only when the last one closes */
static int fb_maps;

long fbdev_mmap_id(struct ofile *f)
{
    if (!fb_base) return -ENODEV;
    if (f->ino == 0) {
        long id = mem_shm_new();
        if (id < 0) return id;
        size_t sz = fb_bytes();
        long r = mem_shm_truncate((int)id, sz);
        if (r < 0) { mem_shm_unref((int)id); return r; }
        f->ino = (uint32_t)id + 1;      /* 1-based so shm id 0 is valid */
        fb_maps++;
    }
    struct fbcon_ipc *p = ipc();
    if (p) p->fb_owner = 1;
    return (long)(f->ino - 1);
}

void fbdev_flush(struct ofile *f)
{
    if (!fb_base || f->type != OF_FB || f->ino == 0) return;
    mem_shm_rw((int)(f->ino - 1), 0, (void *)fb_base, fb_bytes(), false);
    struct fbcon_ipc *p = ipc();
    if (p) p->fb_owner = 1;             /* whoever shows a frame has the screen */
}

void fbdev_close(struct ofile *f)
{
    if (f->type != OF_FB) return;
    if (f->ino) {
        mem_shm_unref((int)(f->ino - 1));
        f->ino = 0;
        fb_maps--;
    }
    struct fbcon_ipc *p = ipc();
    if (p && p->fb_owner && fb_maps <= 0) {
        p->fb_owner = 0;
        microkit_notify(FBCON_CH);
    }
}

long fbdev_read(struct ofile *f, size_t len, uint64_t off, bool update_off)
{
    if (!fb_base) return -ENODEV;
    size_t sz = fb_bytes();
    if (off >= sz) return 0;
    if (len > POSIX_BUF_SIZE) len = POSIX_BUF_SIZE;
    if (len > sz - off) len = sz - off;
    memcpy((void *)client_buf, (const uint8_t *)fb_base + off, len);
    if (update_off) f->off = off + len;
    return (long)len;
}

long fbdev_write(struct ofile *f, size_t len, uint64_t off, bool update_off)
{
    if (!fb_base) return -ENODEV;
    size_t sz = fb_bytes();
    if (off >= sz) return -ENOSPC;
    if (len > POSIX_BUF_SIZE) len = POSIX_BUF_SIZE;
    if (len > sz - off) len = sz - off;
    memcpy((uint8_t *)fb_base + off, (const void *)client_buf, len);
    struct fbcon_ipc *ip = ipc();
    if (ip) ip->fb_owner = 1;
    if (update_off) f->off = off + len;
    return (long)len;
}

long fbdev_ioctl(struct ofile *f, struct proc *p, unsigned long req, uintptr_t arg)
{
    struct fbcon_ipc *ip = ipc();
    uint32_t w = ip ? ip->fb_w : 1280, h = ip ? ip->fb_h : 800, st = ip ? ip->fb_stride : 1280;
    if (req == 0x4600 /* FBIOGET_VSCREENINFO */) {
        if (!ip) return -ENODEV;          /* no display: a text-only system */
        struct linux_fb_var v;
        memset(&v, 0, sizeof v);
        v.xres = v.xres_virtual = w;
        v.yres = v.yres_virtual = h;
        v.bits_per_pixel = 32;
        v.red[0] = 16; v.red[1] = 8;
        v.green[0] = 8; v.green[1] = 8;
        v.blue[0] = 0; v.blue[1] = 8;
        v.transp[0] = 24; v.transp[1] = 8;
        return mem_copy_user(p->mem_slot, arg, &v, sizeof v) ? 0 : -EFAULT;
    }
    if (req == 0x4601 /* FBIOPUT_VSCREENINFO */) return 0;
    if (req == 0x4602 /* FBIOGET_FSCREENINFO */) {
        struct linux_fb_fix fx;
        memset(&fx, 0, sizeof fx);
        memcpy(fx.id, "sel4fb", 6);
        fx.smem_len = (uint32_t)fb_bytes();
        fx.visual = 2;          /* FB_VISUAL_TRUECOLOR */
        fx.line_length = st * 4;
        return mem_copy_user(p->mem_slot, arg, &fx, sizeof fx) ? 0 : -EFAULT;
    }
    if (req == 0x4606 /* FBIOPAN_DISPLAY */ || req == 0x40044620 /* FBIO_WAITFORVSYNC */) {
        fbdev_flush(f);
        if (ip) { ip->fb_owner = 1; ip->vt_seq++; }     /* a frame is complete: the page counts and draws it */
        return 0;
    }
    return -ENOTTY;
}

/* ---------------- /dev/input/event0 (kbd), /dev/input/event1 (mouse) ---------------- */

struct linux_input_event {
    uint64_t tv_sec;
    uint64_t tv_usec;
    uint16_t type;
    uint16_t code;
    int32_t value;
};

static struct fbcon_ring *ev_ring(struct ofile *f)
{
    struct fbcon_ipc *ip = ipc();
    if (!ip) return NULL;
    return f->ino == 0 ? &ip->kbd : &ip->mouse;
}

long evdev_read(struct ofile *f, struct proc *p, size_t len)
{
    struct fbcon_ring *r = ev_ring(f);
    if (!r) return -ENODEV;
    if (len > POSIX_BUF_SIZE) len = POSIX_BUF_SIZE;
    if (len < sizeof(struct linux_input_event)) return -EINVAL;
    if (fbcon_ring_empty(r)) {
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        ev_waiters |= WAIT_BIT(p);
        return POSIX_RETRY;
    }

    uint64_t ns = timer_now_ns();
    size_t done = 0;
    struct fbcon_ev ev;
    while (done + sizeof(struct linux_input_event) <= len && fbcon_ring_pop(r, &ev)) {
        struct linux_input_event out = {
            .tv_sec = ns / 1000000000ULL,
            .tv_usec = (ns % 1000000000ULL) / 1000ULL,
            .type = ev.type, .code = ev.code, .value = ev.value,
        };
        memcpy((uint8_t *)client_buf + done, &out, sizeof out);
        done += sizeof out;
    }
    return (long)done;
}

short evdev_poll(struct ofile *f, struct proc *p, short events)
{
    struct fbcon_ring *r = ev_ring(f);
    if (!r) return 0;
    if ((events & POLLIN) && !fbcon_ring_empty(r)) return POLLIN;
    if (p && (events & POLLIN)) ev_waiters |= WAIT_BIT(p);
    return 0;
}

long evdev_ioctl(struct ofile *f, struct proc *p, unsigned long req, uintptr_t arg)
{
    uint32_t nr = (uint32_t)(req & 0xff), sz = (uint32_t)((req >> 16) & 0x3fff);
    uint8_t type = (uint8_t)((req >> 8) & 0xff);
    if (type != 'E') return -ENOTTY;
    if (nr == 0x01 /* EVIOCGVERSION */) {
        int v = 0x010001;
        return mem_copy_user(p->mem_slot, arg, &v, sizeof v) ? 0 : -EFAULT;
    }
    if (nr == 0x02 /* EVIOCGID */) {
        uint16_t id[4] = { 0x19, 1, (uint16_t)(f->ino + 1), 1 };
        return mem_copy_user(p->mem_slot, arg, id, sizeof id) ? 0 : -EFAULT;
    }
    if (nr == 0x06 /* EVIOCGNAME */) {
        const char *name = f->ino == 0 ? "gnu-sel4 keyboard" : "gnu-sel4 pointer";
        size_t n = strlen(name) + 1;
        if (n > sz) n = sz;
        return mem_copy_user(p->mem_slot, arg, name, n) ? (long)n : -EFAULT;
    }
    if (nr >= 0x20 && nr < 0x40 /* EVIOCGBIT */) {
        uint8_t bits[64];
        memset(bits, 0, sizeof bits);
        if (nr == 0x20) bits[0] = (f->ino == 0) ? ((1 << EV_SYN) | (1 << EV_KEY))
                                                : ((1 << EV_SYN) | (1 << EV_KEY) | (1 << EV_REL) | (1 << EV_ABS));
        size_t n = sz < sizeof bits ? sz : sizeof bits;
        return mem_copy_user(p->mem_slot, arg, bits, n) ? (long)n : -EFAULT;
    }
    return -ENOTTY;
}
