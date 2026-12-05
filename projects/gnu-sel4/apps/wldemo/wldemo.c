/*
 * wldemo: minimal Wayland client (xdg-shell + wl_shm) for testing the compositor.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xdg-shell-client-protocol.h>

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_surface *surf;
static int win_w = 600, win_h = 400, configured, frame_n;

static void draw_buf(void)
{
    if (!shm || !surf || win_w <= 0 || win_h <= 0) return;
    size_t sz = (size_t)win_w * (size_t)win_h * 4;
    int fd = memfd_create("wldemo", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)sz) < 0) { if (fd >= 0) close(fd); return; }
    uint32_t *px = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (px == MAP_FAILED) { close(fd); return; }

    for (int y = 0; y < win_h; y++) {
        for (int x = 0; x < win_w; x++) {
            uint8_t r = (uint8_t)((x * 255) / win_w);
            uint8_t g = (uint8_t)((y * 255) / win_h);
            uint8_t b = (uint8_t)((frame_n * 4) & 0xff);
            px[(size_t)y * win_w + x] = 0xff000000U | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
        }
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)sz);
    struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, win_w, win_h, win_w * 4, WL_SHM_FORMAT_ARGB8888);
    munmap(px, sz);
    close(fd);
    wl_shm_pool_destroy(pool);

    wl_surface_attach(surf, buf, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, win_w, win_h);
    wl_surface_commit(surf);
}

static void xs_cfg(void *d, struct xdg_surface *xs, uint32_t ser)
{
    (void)d;
    xdg_surface_ack_configure(xs, ser);
    configured = 1;
    draw_buf();
}
static const struct xdg_surface_listener xs_lst = { .configure = xs_cfg };

static void tl_cfg(void *d, struct xdg_toplevel *tl, int32_t w, int32_t h, struct wl_array *st)
{
    (void)d; (void)tl; (void)st;
    if (w > 0 && h > 0) { win_w = w; win_h = h; }
}
static void tl_close(void *d, struct xdg_toplevel *tl) { (void)d; (void)tl; exit(0); }
static const struct xdg_toplevel_listener tl_lst = { .configure = tl_cfg, .close = tl_close };

static void wm_ping(void *d, struct xdg_wm_base *w, uint32_t ser) { (void)d; xdg_wm_base_pong(w, ser); }
static const struct xdg_wm_base_listener wm_lst = { .ping = wm_ping };

static void reg_global(void *d, struct wl_registry *r, uint32_t id, const char *iface, uint32_t ver)
{
    (void)d; (void)ver;
    if (!strcmp(iface, wl_compositor_interface.name))
        comp = wl_registry_bind(r, id, &wl_compositor_interface, 4);
    else if (!strcmp(iface, wl_shm_interface.name))
        shm = wl_registry_bind(r, id, &wl_shm_interface, 1);
    else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        wm = wl_registry_bind(r, id, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(wm, &wm_lst, NULL);
    }
}
static void reg_rem(void *d, struct wl_registry *r, uint32_t id) { (void)d; (void)r; (void)id; }
static const struct wl_registry_listener reg_lst = { .global = reg_global, .global_remove = reg_rem };

int main(void)
{
    if (!getenv("XDG_RUNTIME_DIR")) setenv("XDG_RUNTIME_DIR", "/tmp", 1);
    struct wl_display *d = wl_display_connect(NULL);
    if (!d) { fprintf(stderr, "wldemo: cannot connect to Wayland display\n"); return 1; }
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &reg_lst, NULL);
    wl_display_roundtrip(d);
    if (!comp || !shm || !wm) { fprintf(stderr, "wldemo: missing globals\n"); return 1; }

    surf = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, surf);
    xdg_surface_add_listener(xs, &xs_lst, NULL);
    struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tl, &tl_lst, NULL);
    xdg_toplevel_set_title(tl, "GNU/seL4 Wayland Demo");
    wl_surface_commit(surf);

    while (wl_display_dispatch(d) != -1) { }
    wl_display_disconnect(d);
    return 0;
}
