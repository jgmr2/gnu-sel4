/*
 * The Wayland protocol: wl_compositor, wl_shm, xdg_wm_base and wl_seat. Keyboard events go to
 * the focused window, pointer events to the window under the pointer (or the one a button went
 * down in); the keyboard layout travels as the XKB group of wl_keyboard.modifiers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "compositor.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xdg-shell-server-protocol.h>

static struct comp *G;

struct frame_cb {
    struct wl_resource *res;
    struct wl_list link;
};

static int win_for_surface(struct comp_surface *s)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (G->wins[i].used && G->wins[i].surf == s) return i;
    return -1;
}

static int win_index(struct comp_window *w) { return w ? (int)(w - G->wins) : -1; }

/* ---------------- wl_surface & wl_compositor ---------------- */

static void surf_destroy(struct wl_client *cl, struct wl_resource *r) { (void)cl; wl_resource_destroy(r); }
static void on_buf_gone(struct wl_listener *l, void *data)
{
    (void)data;
    struct comp_surface *s = wl_container_of(l, s, buf_gone);
    s->buf_res = NULL;
    wl_list_remove(&l->link);
    wl_list_init(&l->link);
    G->dirty = true;
}
static void on_pending_gone(struct wl_listener *l, void *data)
{
    (void)data;
    struct comp_surface *s = wl_container_of(l, s, pending_gone);
    s->pending_buf = NULL;
    wl_list_remove(&l->link);
    wl_list_init(&l->link);
}
static void watch(struct wl_listener *l, struct wl_resource *buf)
{
    wl_list_remove(&l->link);
    wl_list_init(&l->link);
    if (buf) wl_resource_add_destroy_listener(buf, l);
}

static void surf_attach(struct wl_client *cl, struct wl_resource *r, struct wl_resource *buf, int32_t x, int32_t y)
{
    (void)cl; (void)x; (void)y;
    struct comp_surface *s = wl_resource_get_user_data(r);
    s->pending_buf = buf;
    s->has_pending_buf = true;
    watch(&s->pending_gone, buf);
}
static void surf_damage(struct wl_client *cl, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    (void)cl; (void)r; (void)x; (void)y; (void)w; (void)h;
    G->dirty = true;
}
static void cb_destroy(struct wl_resource *r)
{
    struct frame_cb *cb = wl_resource_get_user_data(r);
    wl_list_remove(&cb->link);
    free(cb);
}
static void surf_frame(struct wl_client *cl, struct wl_resource *r, uint32_t id)
{
    struct comp_surface *s = wl_resource_get_user_data(r);
    struct frame_cb *cb = calloc(1, sizeof *cb);
    if (!cb) return;
    cb->res = wl_resource_create(cl, &wl_callback_interface, 1, id);
    wl_resource_set_implementation(cb->res, NULL, cb, cb_destroy);
    wl_list_insert(&s->frame_cbs, &cb->link);
}
static void surf_commit(struct wl_client *cl, struct wl_resource *r)
{
    (void)cl;
    struct comp_surface *s = wl_resource_get_user_data(r);
    if (s->has_pending_buf) {
        if (s->buf_res && s->buf_res != s->pending_buf) wl_buffer_send_release(s->buf_res);
        s->buf_res = s->pending_buf;
        s->has_pending_buf = false;
        watch(&s->buf_gone, s->buf_res);
        watch(&s->pending_gone, NULL);
        int i = win_for_surface(s);
        if (i >= 0 && !G->wins[i].mapped && s->buf_res && G->wins[i].toplevel) wm_map(G, i);
        G->dirty = true;
    }
}
static void surf_noop(struct wl_client *cl, struct wl_resource *r, struct wl_resource *reg) { (void)cl; (void)r; (void)reg; }
static void surf_buf_t(struct wl_client *cl, struct wl_resource *r, int32_t v) { (void)cl; (void)r; (void)v; }
static void surf_offset(struct wl_client *cl, struct wl_resource *r, int32_t x, int32_t y) { (void)cl; (void)r; (void)x; (void)y; }

static const struct wl_surface_interface surf_impl = {
    .destroy = surf_destroy, .attach = surf_attach, .damage = surf_damage, .frame = surf_frame,
    .set_opaque_region = surf_noop, .set_input_region = surf_noop, .commit = surf_commit,
    .set_buffer_transform = surf_buf_t, .set_buffer_scale = surf_buf_t,
    .damage_buffer = surf_damage, .offset = surf_offset,
};

static void on_surf_destroy(struct wl_resource *r)
{
    struct comp_surface *s = wl_resource_get_user_data(r);
    int i = win_for_surface(s);
    if (i >= 0) wm_remove(G, i);
    struct frame_cb *cb, *tmp;
    wl_list_for_each_safe(cb, tmp, &s->frame_cbs, link) wl_resource_destroy(cb->res);
    watch(&s->buf_gone, NULL);
    watch(&s->pending_gone, NULL);
    free(s);
}

static void comp_create_surface(struct wl_client *cl, struct wl_resource *r, uint32_t id)
{
    struct comp_surface *s = calloc(1, sizeof *s);
    if (!s) return;
    wl_list_init(&s->frame_cbs);
    s->buf_gone.notify = on_buf_gone;
    s->pending_gone.notify = on_pending_gone;
    wl_list_init(&s->buf_gone.link);
    wl_list_init(&s->pending_gone.link);
    s->res = wl_resource_create(cl, &wl_surface_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(s->res, &surf_impl, s, on_surf_destroy);
}
static void comp_create_region(struct wl_client *cl, struct wl_resource *r, uint32_t id)
{
    struct wl_resource *reg = wl_resource_create(cl, &wl_region_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(reg, NULL, NULL, NULL);
}
static const struct wl_compositor_interface comp_impl = {
    .create_surface = comp_create_surface, .create_region = comp_create_region,
};
static void bind_compositor(struct wl_client *cl, void *d, uint32_t ver, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(cl, &wl_compositor_interface, (int)(ver < 5 ? ver : 5), id);
    wl_resource_set_implementation(r, &comp_impl, G, NULL);
}

/* ---------------- xdg-shell ---------------- */

static void tl_destroy(struct wl_client *cl, struct wl_resource *r) { (void)cl; wl_resource_destroy(r); }
static void tl_set_title(struct wl_client *cl, struct wl_resource *r, const char *t)
{
    (void)cl;
    struct comp_window *w = wl_resource_get_user_data(r);
    if (w && t) { snprintf(w->title, sizeof w->title, "%s", t); G->dirty = true; }
}
static void tl_set_app_id(struct wl_client *cl, struct wl_resource *r, const char *id)
{
    (void)cl;
    struct comp_window *w = wl_resource_get_user_data(r);
    if (w && id) { snprintf(w->app_id, sizeof w->app_id, "%s", id); G->dirty = true; }
}
static void tl_set_max(struct wl_client *cl, struct wl_resource *r)
{
    (void)cl;
    struct comp_window *w = wl_resource_get_user_data(r);
    if (w && !w->maximized) wm_toggle_max(G, win_index(w));
}
static void tl_unset_max(struct wl_client *cl, struct wl_resource *r)
{
    (void)cl;
    struct comp_window *w = wl_resource_get_user_data(r);
    if (w && w->maximized) wm_toggle_max(G, win_index(w));
}
static void tl_set_min(struct wl_client *cl, struct wl_resource *r)
{
    (void)cl;
    struct comp_window *w = wl_resource_get_user_data(r);
    if (w && w->mapped) wm_minimize(G, win_index(w));
}
static void tl_noop_res(struct wl_client *cl, struct wl_resource *r, struct wl_resource *o) { (void)cl; (void)r; (void)o; }
static void tl_noop_2i(struct wl_client *cl, struct wl_resource *r, int32_t a, int32_t b) { (void)cl; (void)r; (void)a; (void)b; }
static void tl_noop_0(struct wl_client *cl, struct wl_resource *r) { (void)cl; (void)r; }
static void tl_noop_u(struct wl_client *cl, struct wl_resource *r, struct wl_resource *s, uint32_t ser) { (void)cl; (void)r; (void)s; (void)ser; }
static void tl_resize(struct wl_client *cl, struct wl_resource *r, struct wl_resource *s, uint32_t ser, uint32_t e) { (void)cl; (void)r; (void)s; (void)ser; (void)e; }
static void tl_winmenu(struct wl_client *cl, struct wl_resource *r, struct wl_resource *s, uint32_t ser, int32_t x, int32_t y) { (void)cl; (void)r; (void)s; (void)ser; (void)x; (void)y; }
static void tl_fs(struct wl_client *cl, struct wl_resource *r, struct wl_resource *o) { (void)cl; (void)r; (void)o; }

static const struct xdg_toplevel_interface tl_impl = {
    .destroy = tl_destroy, .set_parent = tl_noop_res, .set_title = tl_set_title, .set_app_id = tl_set_app_id,
    .show_window_menu = tl_winmenu, .move = tl_noop_u, .resize = tl_resize,
    .set_max_size = tl_noop_2i, .set_min_size = tl_noop_2i,
    .set_maximized = tl_set_max, .unset_maximized = tl_unset_max,
    .set_fullscreen = tl_fs, .unset_fullscreen = tl_noop_0, .set_minimized = tl_set_min,
};

static void on_tl_destroy(struct wl_resource *r)
{
    struct comp_window *w = wl_resource_get_user_data(r);
    if (w && w->used) wm_remove(G, win_index(w));
}

static void xs_destroy(struct wl_client *cl, struct wl_resource *r) { (void)cl; wl_resource_destroy(r); }
static void xs_get_tl(struct wl_client *cl, struct wl_resource *r, uint32_t id)
{
    struct comp_window *w = wl_resource_get_user_data(r);
    w->toplevel = wl_resource_create(cl, &xdg_toplevel_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(w->toplevel, &tl_impl, w, on_tl_destroy);
    /* a free window: 0x0, the program picks its size (wm_map fits the frame to it) */
    if (wm_tiled(G, w)) {
        w->cfg_w = w->cfg_h = -1;
        wm_configure(G, win_index(w));
    } else {
        w->cfg_w = w->cfg_h = 0;
        proto_configure(G, win_index(w), 0, 0, 0);
    }
}
static void xs_get_popup(struct wl_client *cl, struct wl_resource *r, uint32_t id, struct wl_resource *p, struct wl_resource *pos) { (void)cl; (void)r; (void)id; (void)p; (void)pos; }
static void xs_geom(struct wl_client *cl, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) { (void)cl; (void)r; (void)x; (void)y; (void)w; (void)h; }
static void xs_ack(struct wl_client *cl, struct wl_resource *r, uint32_t ser) { (void)cl; (void)r; (void)ser; }

static const struct xdg_surface_interface xs_impl = {
    .destroy = xs_destroy, .get_toplevel = xs_get_tl, .get_popup = xs_get_popup,
    .set_window_geometry = xs_geom, .ack_configure = xs_ack,
};

static void wm_destroy(struct wl_client *cl, struct wl_resource *r) { (void)cl; wl_resource_destroy(r); }
static void wm_pos(struct wl_client *cl, struct wl_resource *r, uint32_t id) { (void)cl; (void)r; (void)id; }
static void wm_get_xs(struct wl_client *cl, struct wl_resource *r, uint32_t id, struct wl_resource *surf_res)
{
    struct comp_surface *s = wl_resource_get_user_data(surf_res);
    int i = wm_new(G, s);
    if (i < 0) { wl_resource_post_no_memory(r); return; }
    struct comp_window *w = &G->wins[i];
    w->xdg_surf = wl_resource_create(cl, &xdg_surface_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(w->xdg_surf, &xs_impl, w, NULL);
}
static void wm_pong(struct wl_client *cl, struct wl_resource *r, uint32_t ser) { (void)cl; (void)r; (void)ser; }
static const struct xdg_wm_base_interface wm_impl = {
    .destroy = wm_destroy, .create_positioner = wm_pos, .get_xdg_surface = wm_get_xs, .pong = wm_pong,
};
static void bind_wm(struct wl_client *cl, void *d, uint32_t ver, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(cl, &xdg_wm_base_interface, (int)(ver < 3 ? ver : 3), id);
    wl_resource_set_implementation(r, &wm_impl, G, NULL);
}

/* ---------------- wl_seat ---------------- */

static void on_seat_res_destroy(struct wl_resource *r)
{
    struct seat_res *sr = wl_resource_get_user_data(r);
    wl_list_remove(&sr->link);
    free(sr);
}
static void seat_rel(struct wl_client *cl, struct wl_resource *r) { (void)cl; wl_resource_destroy(r); }
static void ptr_set_cur(struct wl_client *cl, struct wl_resource *r, uint32_t ser, struct wl_resource *s, int32_t hx, int32_t hy) { (void)cl; (void)r; (void)ser; (void)s; (void)hx; (void)hy; }
static const struct wl_pointer_interface ptr_impl = { .set_cursor = ptr_set_cur, .release = seat_rel };
static const struct wl_keyboard_interface kbd_impl = { .release = seat_rel };

static void seat_get_ptr(struct wl_client *cl, struct wl_resource *r, uint32_t id)
{
    struct seat_res *sr = calloc(1, sizeof *sr);
    sr->res = wl_resource_create(cl, &wl_pointer_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(sr->res, &ptr_impl, sr, on_seat_res_destroy);
    wl_list_insert(&G->ptr_res, &sr->link);
}
static void seat_get_kbd(struct wl_client *cl, struct wl_resource *r, uint32_t id)
{
    struct seat_res *sr = calloc(1, sizeof *sr);
    sr->res = wl_resource_create(cl, &wl_keyboard_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(sr->res, &kbd_impl, sr, on_seat_res_destroy);
    wl_list_insert(&G->kbd_res, &sr->link);
    if (G->xkb_fd >= 0)
        wl_keyboard_send_keymap(sr->res, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, G->xkb_fd, G->xkb_size);
    if (wl_resource_get_version(sr->res) >= 4) wl_keyboard_send_repeat_info(sr->res, 25, 400);
    wl_keyboard_send_modifiers(sr->res, wl_display_next_serial(G->dpy), 0, 0, 0,
                               (uint32_t)G->th.kb[G->kb_idx]);
}
static void seat_get_touch(struct wl_client *cl, struct wl_resource *r, uint32_t id) { (void)cl; (void)r; (void)id; }
static const struct wl_seat_interface seat_impl = {
    .get_pointer = seat_get_ptr, .get_keyboard = seat_get_kbd, .get_touch = seat_get_touch, .release = seat_rel,
};
static void bind_seat(struct wl_client *cl, void *d, uint32_t ver, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(cl, &wl_seat_interface, (int)(ver < 7 ? ver : 7), id);
    wl_resource_set_implementation(r, &seat_impl, G, NULL);
    wl_seat_send_capabilities(r, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    wl_seat_send_name(r, "seat0");
}

int proto_init(struct comp *c)
{
    G = c;
    wl_list_init(&c->kbd_res);
    wl_list_init(&c->ptr_res);
    c->xkb_fd = open("/usr/share/wayland/latam.xkb", O_RDONLY | O_CLOEXEC);
    if (c->xkb_fd >= 0) {
        struct stat st;
        if (fstat(c->xkb_fd, &st) == 0) c->xkb_size = (uint32_t)st.st_size;
    }
    wl_display_init_shm(c->dpy);
    wl_global_create(c->dpy, &wl_compositor_interface, 5, c, bind_compositor);
    wl_global_create(c->dpy, &xdg_wm_base_interface, 3, c, bind_wm);
    wl_global_create(c->dpy, &wl_seat_interface, 7, c, bind_seat);
    return 0;
}

void proto_send_frames(struct comp *c, uint32_t msec)
{
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (!c->wins[i].used || !c->wins[i].surf) continue;
        struct frame_cb *cb, *tmp;
        wl_list_for_each_safe(cb, tmp, &c->wins[i].surf->frame_cbs, link) {
            wl_callback_send_done(cb->res, msec);
            wl_resource_destroy(cb->res);
        }
    }
}

static struct wl_client *client_of(struct comp *c, int win)
{
    if (win < 0 || !c->wins[win].used || !c->wins[win].surf) return NULL;
    return wl_resource_get_client(c->wins[win].surf->res);
}

void proto_send_key(struct comp *c, uint32_t key, uint32_t state)
{
    struct wl_client *cl = client_of(c, c->focus);
    if (!cl) return;
    uint32_t ser = wl_display_next_serial(c->dpy), t = (uint32_t)now_ms();
    struct seat_res *sr;
    wl_list_for_each(sr, &c->kbd_res, link)
        if (wl_resource_get_client(sr->res) == cl) wl_keyboard_send_key(sr->res, ser, t, key, state);
}

/* Focus moves: the old window lets go of the modifiers still held (Alt of Alt+Tab), so its
 * keymap does not think they stay down */
void proto_kbd_focus(struct comp *c, int old_win, int new_win)
{
    static const int mods[] = { 29, 97, 42, 54, 56, 100, 125, 126 };
    struct wl_client *ocl = client_of(c, old_win), *ncl = client_of(c, new_win);
    struct seat_res *sr;
    struct wl_array keys;
    wl_array_init(&keys);
    wl_list_for_each(sr, &c->kbd_res, link) {
        struct wl_client *cl = wl_resource_get_client(sr->res);
        if (ocl && cl == ocl && ocl != ncl) {
            for (unsigned k = 0; k < sizeof mods / sizeof *mods; k++)
                if (key_held(c, mods[k]))
                    wl_keyboard_send_key(sr->res, wl_display_next_serial(c->dpy), (uint32_t)now_ms(), (uint32_t)mods[k], 0);
            wl_keyboard_send_leave(sr->res, wl_display_next_serial(c->dpy), c->wins[old_win].surf->res);
        }
        if (ncl && cl == ncl && ocl != ncl)
            wl_keyboard_send_enter(sr->res, wl_display_next_serial(c->dpy), c->wins[new_win].surf->res, &keys);
    }
    wl_array_release(&keys);
}

void proto_send_layout(struct comp *c)
{
    struct seat_res *sr;
    wl_list_for_each(sr, &c->kbd_res, link)
        wl_keyboard_send_modifiers(sr->res, wl_display_next_serial(c->dpy), 0, 0, 0, (uint32_t)c->th.kb[c->kb_idx]);
}

static void ptr_each(struct comp *c, int win, void (*fn)(struct comp *, struct wl_resource *, int, void *), void *arg)
{
    struct wl_client *cl = client_of(c, win);
    if (!cl) return;
    struct seat_res *sr;
    wl_list_for_each(sr, &c->ptr_res, link)
        if (wl_resource_get_client(sr->res) == cl) fn(c, sr->res, win, arg);
}

static void local(struct comp *c, int win, wl_fixed_t *sx, wl_fixed_t *sy)
{
    int x, y, w, h;
    wm_client_rect(&c->wins[win], &x, &y, &w, &h);
    *sx = wl_fixed_from_int(c->ptr_x - x);
    *sy = wl_fixed_from_int(c->ptr_y - y);
}

static void frame(struct wl_resource *r) { if (wl_resource_get_version(r) >= 5) wl_pointer_send_frame(r); }

static void do_leave(struct comp *c, struct wl_resource *r, int win, void *a)
{
    (void)a;
    wl_pointer_send_leave(r, wl_display_next_serial(c->dpy), c->wins[win].surf->res);
    frame(r);
}
static void do_enter(struct comp *c, struct wl_resource *r, int win, void *a)
{
    (void)a;
    wl_fixed_t sx, sy;
    local(c, win, &sx, &sy);
    wl_pointer_send_enter(r, wl_display_next_serial(c->dpy), c->wins[win].surf->res, sx, sy);
    frame(r);
}
static void do_motion(struct comp *c, struct wl_resource *r, int win, void *a)
{
    (void)a;
    wl_fixed_t sx, sy;
    local(c, win, &sx, &sy);
    wl_pointer_send_motion(r, (uint32_t)now_ms(), sx, sy);
    frame(r);
}
static void do_button(struct comp *c, struct wl_resource *r, int win, void *a)
{
    (void)win;
    const uint32_t *b = a;
    wl_pointer_send_button(r, wl_display_next_serial(c->dpy), (uint32_t)now_ms(), b[0], b[1]);
    frame(r);
}
static void do_axis(struct comp *c, struct wl_resource *r, int win, void *a)
{
    (void)c; (void)win;
    int steps = *(int *)a;
    wl_pointer_send_axis(r, (uint32_t)now_ms(), WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(steps * 10));
    frame(r);
}

void proto_ptr_focus(struct comp *c, int win)
{
    if (win == c->ptr_win) return;
    if (c->ptr_win >= 0) ptr_each(c, c->ptr_win, do_leave, NULL);
    c->ptr_win = win;
    if (win >= 0) ptr_each(c, win, do_enter, NULL);
}

void proto_ptr_motion(struct comp *c) { if (c->ptr_win >= 0) ptr_each(c, c->ptr_win, do_motion, NULL); }

void proto_ptr_button(struct comp *c, uint32_t btn, uint32_t state)
{
    uint32_t b[2] = { btn, state };
    if (c->ptr_win >= 0) ptr_each(c, c->ptr_win, do_button, b);
}

void proto_ptr_axis(struct comp *c, int steps) { if (c->ptr_win >= 0) ptr_each(c, c->ptr_win, do_axis, &steps); }

void proto_configure(struct comp *c, int i, int w, int h, int flags)
{
    struct comp_window *win = &c->wins[i];
    struct wl_array states;
    wl_array_init(&states);
    uint32_t *st;
    if ((flags & 1) && (st = wl_array_add(&states, sizeof *st))) *st = XDG_TOPLEVEL_STATE_MAXIMIZED;
    if ((flags & 4) && (st = wl_array_add(&states, sizeof *st))) *st = XDG_TOPLEVEL_STATE_ACTIVATED;
    if ((flags & 2) && wl_resource_get_version(win->toplevel) >= 2) {
        static const uint32_t tiled[] = { XDG_TOPLEVEL_STATE_TILED_LEFT, XDG_TOPLEVEL_STATE_TILED_RIGHT,
                                          XDG_TOPLEVEL_STATE_TILED_TOP, XDG_TOPLEVEL_STATE_TILED_BOTTOM };
        for (int k = 0; k < 4; k++)
            if ((st = wl_array_add(&states, sizeof *st))) *st = tiled[k];
    }
    xdg_toplevel_send_configure(win->toplevel, w, h, &states);
    wl_array_release(&states);
    xdg_surface_send_configure(win->xdg_surf, wl_display_next_serial(c->dpy));
}
