/*
 * GNU/seL4 Wayland compositor (Phase 3):
 * single-threaded C compositor over /dev/fb0, /dev/input/event0..1,
 * libwayland-server, wl_shm, xdg-shell, 60 Hz timerfd, and i3-style tiling.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef COMPOSITOR_H
#define COMPOSITOR_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-server.h>
#include <xdg-shell-server-protocol.h>

#define MAX_WINDOWS 16
#define TOPBAR_H    22
#define TITLEBAR_H  20
#define GAP_PX      4

struct comp_surface {
    struct wl_resource *res;
    struct wl_resource *buf_res;
    struct wl_list frame_cbs;
    int32_t pending_dx, pending_dy;
    bool has_pending_buf;
    struct wl_resource *pending_buf;
};

struct comp_window {
    bool used;
    struct comp_surface *surf;
    struct wl_resource *xdg_surf;
    struct wl_resource *toplevel;
    char title[64];
    int x, y, w, h;             /* outer rectangle including titlebar */
    bool floating;
    bool mapped;
    uint32_t cfg_serial;
};

struct comp {
    struct wl_display *dpy;
    int fb_fd;
    uint32_t *fb;
    uint32_t fb_w, fb_h, fb_stride;
    size_t fb_bytes;
    int kbd_fd, mouse_fd, timer_fd, ep_fd;
    int ptr_x, ptr_y;
    bool dirty;
    bool running;
    int focus_idx;
    struct comp_window wins[MAX_WINDOWS];
    struct wl_list kbd_res;     /* struct seat_res */
    struct wl_list ptr_res;
    int xkb_fd;
    uint32_t xkb_size;
};

struct seat_res {
    struct wl_resource *res;
    struct wl_list link;
};

/* render.c */
int  render_init(struct comp *c);
void render_cleanup(struct comp *c);
void render_layout(struct comp *c);
void render_frame(struct comp *c);

/* proto.c */
int  proto_init(struct comp *c);
void proto_send_frames(struct comp *c, uint32_t msec);
void proto_send_key(struct comp *c, uint32_t key, uint32_t state, uint32_t msec);
void proto_send_pointer(struct comp *c, int32_t x, int32_t y, uint32_t btn, uint32_t state, uint32_t msec);

#endif
