/*
 * GNU/seL4 Wayland compositor and desktop shell: a single-threaded C compositor over /dev/fb0
 * and /dev/input/event0..1 (libwayland-server, wl_shm, xdg-shell), with a Windows-like desktop:
 * a taskbar at the bottom (Start, the windows, keyboard layout, tiling, clock), a Start menu,
 * windows with minimize / maximize / close that move, resize and snap, and an i3-like tiling
 * mode (master and stack) that Super+T or the taskbar turns on and off.
 *
 *   main.c    devices, the event loop, keyboard shortcuts and the mouse
 *   wm.c      the windows: stacking, focus, placement, tiling, snapping
 *   render.c  drawing the screen
 *   shell.c   taskbar, Start menu and the desktop's context menu
 *   proto.c   the Wayland protocol
 *
 * Session: --session (from the greeter) exits 0 to log out, 10 to power off, 11 to reboot.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef COMPOSITOR_H
#define COMPOSITOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef WEBDESK
/* The browser port (wasmkit): the programs live in this process (apps/webdesk/embed.c), no
 * Wayland: a surface is the pixels a program drew */
struct wl_display; struct wl_resource;
struct wl_list { int unused; };
#else
#include <wayland-server.h>
#include <xdg-shell-server-protocol.h>
#endif
#include "gfx.h"
#include "theme.h"

#define MAX_WINDOWS 24
#define TITLE_H     30          /* title bar, the window's 1 px border included */
#define TASKBAR_H   40
#define EDGE_GRIP   6           /* resize handles around floating windows */

enum { EXIT_LOGOUT = 0, EXIT_POWEROFF = 10, EXIT_REBOOT = 11 };

/* the parts of a window under the pointer */
enum hit { HIT_NONE, HIT_CLIENT, HIT_TITLE, HIT_MIN, HIT_MAX, HIT_CLOSE, HIT_EDGE };
enum { EDGE_L = 1, EDGE_R = 2, EDGE_T = 4, EDGE_B = 8 };

#ifdef WEBDESK
struct comp_surface {
    uint32_t *px;               /* what the program drew, w x h */
    int w, h;
};
#else
struct comp_surface {
    struct wl_resource *res;
    struct wl_resource *buf_res;
    struct wl_list frame_cbs;
    bool has_pending_buf;
    struct wl_resource *pending_buf;
    struct wl_listener buf_gone, pending_gone;   /* a client may destroy a buffer still shown */
};
#endif

struct comp_window {
    bool used, mapped, minimized, maximized;
    bool floating;              /* kept out of tiling (Super+F, or dragged) */
    int snap;                   /* floating mode: 0, -1 left half, 1 right half */
    struct comp_surface *surf;
    struct wl_resource *xdg_surf, *toplevel;
    char title[64], app_id[32];
    int x, y, w, h;             /* the frame: border and title bar included */
    int rx, ry, rw, rh;         /* where it goes back to from maximized or snapped */
    int cfg_w, cfg_h, cfg_flags;  /* the last configure sent */
    uint32_t seq;               /* creation order: the tiling order */
};

struct seat_res {
    struct wl_resource *res;
    struct wl_list link;
};

struct comp {
    struct wl_display *dpy;
    int fb_fd;
    uint32_t *fb, *wall;        /* the screen, and the wallpaper drawn once */
    int fb_w, fb_h, fb_stride;
    size_t fb_bytes;
    struct canvas scr;
    int kbd_fd, mouse_fd, timer_fd, ep_fd;
    bool dirty, running, session;
    int exit_code;
    struct theme th;
    long th_stamp;
    int kb_idx;                 /* the active layout: th.kb[kb_idx] */
    char user[32];

    struct comp_window wins[MAX_WINDOWS];
    int z[MAX_WINDOWS], nz;     /* stacking order, bottom first */
    int focus;                  /* window with the keyboard, or -1 */
    uint32_t seq;

    /* pointer */
    int ptr_x, ptr_y;
    int ptr_win;                /* the window the pointer is in (client area), or -1 */
    int grab_win;               /* a button went down in this client: it gets the rest */
    int hover_win, hover_hit;   /* for highlighting title bar buttons */
    int drag;                   /* 0, 1 moving, 2 resizing */
    int drag_win, drag_edges, drag_dx, drag_dy, drag_x0, drag_y0, drag_w0, drag_h0;
    long drag_cfg_ms;
    long click_ms;
    int click_win;

    /* keyboard */
    uint8_t keys[32];           /* keys held (bit per Linux key code below 256) */
    bool super_used;            /* Super was part of a shortcut: no Start menu when let go */

    /* shell */
    bool menu_open, ctx_open;
    char menu_filter[32];
    int menu_sel, ctx_x, ctx_y, hover_item;
    int clock_min;

    struct wl_list kbd_res, ptr_res;
    int xkb_fd;
    uint32_t xkb_size;
};

static inline bool key_held(const struct comp *c, int k) { return k < 256 && (c->keys[k / 8] >> (k % 8) & 1); }

/* main.c */
long now_ms(void);
void comp_spawn(struct comp *c, const char *const argv[]);
void comp_quit(struct comp *c, int code);
void comp_next_layout(struct comp *c);
void comp_set_tiling(struct comp *c, int on);

/* wm.c */
int  wm_new(struct comp *c, struct comp_surface *s);
void wm_map(struct comp *c, int i);
void wm_remove(struct comp *c, int i);
void wm_focus(struct comp *c, int i);           /* raises, restores; -1: nobody */
void wm_minimize(struct comp *c, int i);
void wm_toggle_max(struct comp *c, int i);
void wm_snap(struct comp *c, int i, int side);  /* -1 left, 1 right, 0 back */
void wm_close(struct comp *c, int i);
void wm_cycle(struct comp *c);
void wm_swap(struct comp *c, int i, int dir);   /* tiling order */
void wm_show_desktop(struct comp *c);
void wm_layout(struct comp *c);
void wm_configure(struct comp *c, int i);
int  wm_at(const struct comp *c, int x, int y);
enum hit wm_hit(const struct comp *c, int i, int x, int y, int *edges);
void wm_client_rect(const struct comp_window *w, int *x, int *y, int *cw, int *ch);
bool wm_tiled(const struct comp *c, const struct comp_window *w);
int  wm_count(const struct comp *c);
enum gfx_icon wm_icon(const struct comp_window *w);

/* render.c */
int  render_init(struct comp *c);
void render_cleanup(struct comp *c);
void render_wallpaper(struct comp *c);
void render_frame(struct comp *c);

/* shell.c */
void shell_draw(struct comp *c);
bool shell_pointer(struct comp *c, int button, bool pressed);   /* true: the shell took it */
bool shell_key(struct comp *c, int code);                        /* while a menu is open */
void shell_text(struct comp *c, const char *s);
void shell_toggle_menu(struct comp *c);
bool shell_owns_point(const struct comp *c, int x, int y);

/* proto.c */
int  proto_init(struct comp *c);
void proto_send_frames(struct comp *c, uint32_t msec);
void proto_send_key(struct comp *c, uint32_t key, uint32_t state);
void proto_kbd_focus(struct comp *c, int old_win, int new_win);
void proto_send_layout(struct comp *c);
void proto_ptr_focus(struct comp *c, int win);
void proto_ptr_motion(struct comp *c);
void proto_ptr_button(struct comp *c, uint32_t btn, uint32_t state);
void proto_ptr_axis(struct comp *c, int steps);
void proto_configure(struct comp *c, int i, int w, int h, int flags);
#ifdef WEBDESK
void proto_close(struct comp *c, int i);        /* the program is asked to close */
#endif

#endif
