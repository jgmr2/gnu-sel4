/*
 * ui: the desktop programs' toolkit (see ui.h).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include "ui.h"
#include "keymap.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifndef UI_EMBED
#include <poll.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <wayland-client.h>
#include <xdg-shell-client-protocol.h>

extern char **environ;
#endif

struct theme ui_theme;
int ui_w, ui_h, ui_ctrl, ui_shift, ui_px = -1, ui_py = -1;

static struct ui_zones default_zones;
struct ui_zones *ui_zs = &default_zones;           /* embedded: one set for each window */

void ui_zone(int x, int y, int w, int h, int id, int arg)
{
    struct ui_zones *z = ui_zs;
    if (z->n < (int)(sizeof z->z / sizeof *z->z))
        z->z[z->n++] = (typeof(z->z[0])){ x, y, w, h, id, arg };
}

int ui_zone_at(int x, int y, int *arg)
{
    struct ui_zones *z = ui_zs;
    for (int k = z->n - 1; k >= 0; k--)            /* the last named is on top */
        if (x >= z->z[k].x && x < z->z[k].x + z->z[k].w && y >= z->z[k].y && y < z->z[k].y + z->z[k].h) {
            if (arg) *arg = z->z[k].arg;
            return z->z[k].id;
        }
    return 0;
}

int ui_hover(int x, int y, int w, int h) { return ui_px >= x && ui_px < x + w && ui_py >= y && ui_py < y + h; }

long ui_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

#ifndef UI_EMBED
static struct ui_app *app;
static struct wl_display *dpy;
static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_seat *seat;
static struct wl_surface *surf;
static struct xdg_toplevel *toplevel;
static struct wl_buffer *buf;
static uint32_t *shm_px, *px;           /* the shared buffer and the one drawn on */
static size_t shm_bytes;
static int configured, dirty, running = 1, ptr_x, ptr_y;
static int rep_key = -1;                /* key repeat: the compositor leaves it to clients */
static long rep_next, theme_next;
static long stamp;


void ui_redraw(void) { dirty = 1; }
void ui_quit(void) { running = 0; }
void ui_set_title(const char *t) { if (toplevel) xdg_toplevel_set_title(toplevel, t); }

int ui_spawn(char *const argv[])
{
    pid_t pid;
    int r = posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ);
    return -r;
}

/* ---------------- buffer and drawing ---------------- */

static void resize(int w, int h)
{
    if (w < 160) w = 160;
    if (h < 120) h = 120;
    if (buf && w == ui_w && h == ui_h) return;
    if (buf) { wl_buffer_destroy(buf); buf = NULL; }
    if (shm_px) { munmap(shm_px, shm_bytes); shm_px = NULL; }
    free(px);
    px = NULL;
    ui_w = w;
    ui_h = h;
    shm_bytes = (size_t)w * h * 4;
    int fd = memfd_create("ui-shm", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)shm_bytes) < 0) { if (fd >= 0) close(fd); return; }
    shm_px = mmap(NULL, shm_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (shm_px == MAP_FAILED) { shm_px = NULL; close(fd); return; }
    px = malloc(shm_bytes);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)shm_bytes);
    buf = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    dirty = 1;
}

static void present(void)
{
    if (!configured || !dirty || !buf || !px) return;
    struct canvas c;
    gfx_init(&c, px, ui_w, ui_h, ui_w);
    gfx_fill(&c, 0, 0, ui_w, ui_h, ui_theme.win_bg);
    ui_zs->n = 0;
    if (app->draw) app->draw(&c);
    memcpy(shm_px, px, shm_bytes);      /* drawn aside, copied at once: no half-drawn frames */
    wl_surface_attach(surf, buf, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, ui_w, ui_h);
    wl_surface_commit(surf);
    dirty = 0;
}

/* ---------------- keyboard ---------------- */

/* keymap.c's output: printable text goes to the program, control bytes and sequences do not
 * (the program has the key codes for those) */
static void on_text(const char *s, size_t n)
{
    if (!n || (unsigned char)s[0] < 0x20 || s[0] == 0x7f) return;
    char t[16];
    if (n >= sizeof t) return;
    memcpy(t, s, n);
    t[n] = 0;
    if (app->text) app->text(t);
}

static void key_event(int code, int value)
{
    if (code == 29 || code == 97) ui_ctrl = value != 0;
    if (code == 42 || code == 54) ui_shift = value != 0;
    keymap_evdev_key((uint16_t)code, value, false);
    if (value && app->key) app->key(code);
    dirty = 1;
}

static void kbd_keymap(void *d, struct wl_keyboard *k, uint32_t f, int fd, uint32_t sz) { (void)d; (void)k; (void)f; (void)sz; if (fd >= 0) close(fd); }
static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *a) { (void)d; (void)k; (void)s; (void)sf; (void)a; }
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf)
{
    (void)d; (void)k; (void)s; (void)sf;
    rep_key = -1;
    ui_ctrl = ui_shift = 0;
}
static void kbd_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t st)
{
    (void)d; (void)k; (void)s; (void)t;
    key_event((int)key, (int)st);
    int modifier = key == 29 || key == 97 || key == 42 || key == 54 || key == 56 || key == 100;
    if (st && !modifier) { rep_key = (int)key; rep_next = ui_now_ms() + 400; }
    else if ((int)key == rep_key) rep_key = -1;
}
/* the layout travels as the XKB group: the compositor switches it with Super+Space */
static void kbd_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t grp)
{
    (void)d; (void)k; (void)s; (void)dep; (void)lat; (void)lck;
    keymap_set_layout((int)grp);
}
static void kbd_rep(void *d, struct wl_keyboard *k, int32_t r, int32_t del) { (void)d; (void)k; (void)r; (void)del; }
static const struct wl_keyboard_listener kbd_lst = {
    .keymap = kbd_keymap, .enter = kbd_enter, .leave = kbd_leave, .key = kbd_key,
    .modifiers = kbd_mods, .repeat_info = kbd_rep,
};

/* ---------------- pointer ---------------- */

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y)
{
    (void)d; (void)p; (void)s; (void)sf;
    ui_px = ptr_x = wl_fixed_to_int(x);
    ui_py = ptr_y = wl_fixed_to_int(y);
    if (app->pointer) app->pointer(ptr_x, ptr_y, 0, 0);
    dirty = 1;
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf)
{
    (void)d; (void)p; (void)s; (void)sf;
    ui_px = ui_py = -1;
    if (app->pointer) app->pointer(-1, -1, 0, 0);
    dirty = 1;
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{
    (void)d; (void)p; (void)t;
    ui_px = ptr_x = wl_fixed_to_int(x);
    ui_py = ptr_y = wl_fixed_to_int(y);
    if (app->pointer) app->pointer(ptr_x, ptr_y, 0, 0);
    dirty = 1;
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st)
{
    (void)d; (void)p; (void)s; (void)t;
    int btn = b == 0x110 ? UI_LEFT : b == 0x111 ? UI_RIGHT : b == 0x112 ? UI_MIDDLE : 0;
    if (btn && app->pointer) app->pointer(ptr_x, ptr_y, btn, st != 0);
    dirty = 1;
}
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v)
{
    (void)d; (void)p; (void)t;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || !app->scroll) return;
    int steps = wl_fixed_to_int(v) / 10;
    if (!steps) steps = v > 0 ? 1 : -1;
    app->scroll(ptr_x, ptr_y, steps);
    dirty = 1;
}
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void ptr_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static const struct wl_pointer_listener ptr_lst = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion, .button = ptr_button,
    .axis = ptr_axis, .frame = ptr_frame, .axis_source = ptr_src, .axis_stop = ptr_stop,
    .axis_discrete = ptr_disc,
};

/* ---------------- seat, shell, registry ---------------- */

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps)
{
    (void)d;
    static struct wl_keyboard *kbd;
    static struct wl_pointer *ptr;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !kbd) {
        kbd = wl_seat_get_keyboard(s);
        wl_keyboard_add_listener(kbd, &kbd_lst, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) {
        ptr = wl_seat_get_pointer(s);
        wl_pointer_add_listener(ptr, &ptr_lst, NULL);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_lst = { .capabilities = seat_caps, .name = seat_name };

static void xs_cfg(void *d, struct xdg_surface *xs, uint32_t ser)
{
    (void)d;
    xdg_surface_ack_configure(xs, ser);
    if (!buf) resize(app->w, app->h);
    configured = 1;
    dirty = 1;
}
static const struct xdg_surface_listener xs_lst = { .configure = xs_cfg };

static void tl_cfg(void *d, struct xdg_toplevel *tl, int32_t w, int32_t h, struct wl_array *st)
{
    (void)d; (void)tl; (void)st;
    if (w > 0 && h > 0) resize(w, h);
}
static void tl_close(void *d, struct xdg_toplevel *tl) { (void)d; (void)tl; running = 0; }
static const struct xdg_toplevel_listener tl_lst = { .configure = tl_cfg, .close = tl_close };

static void wm_ping(void *d, struct xdg_wm_base *w, uint32_t s) { (void)d; xdg_wm_base_pong(w, s); }
static const struct xdg_wm_base_listener wm_lst = { .ping = wm_ping };

static void reg_global(void *d, struct wl_registry *r, uint32_t id, const char *iface, uint32_t ver)
{
    (void)d; (void)ver;
    if (!strcmp(iface, wl_compositor_interface.name)) comp = wl_registry_bind(r, id, &wl_compositor_interface, 4);
    else if (!strcmp(iface, wl_shm_interface.name)) shm = wl_registry_bind(r, id, &wl_shm_interface, 1);
    else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        wm = wl_registry_bind(r, id, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(wm, &wm_lst, NULL);
    } else if (!strcmp(iface, wl_seat_interface.name)) {
        seat = wl_registry_bind(r, id, &wl_seat_interface, 5);
        wl_seat_add_listener(seat, &seat_lst, NULL);
    }
}
static void reg_rem(void *d, struct wl_registry *r, uint32_t id) { (void)d; (void)r; (void)id; }
static const struct wl_registry_listener reg_lst = { .global = reg_global, .global_remove = reg_rem };

int ui_run(struct ui_app *a)
{
    app = a;
    theme_load(&ui_theme);
    stamp = theme_stamp();
    keymap_set_layout(ui_theme.kb[0]);
    keymap_set_callbacks(on_text, NULL);
    if (!getenv("XDG_RUNTIME_DIR")) setenv("XDG_RUNTIME_DIR", "/tmp", 1);
    dpy = wl_display_connect(NULL);
    if (!dpy) { fprintf(stderr, "%s: no Wayland display (run it inside the desktop)\n", a->app_id); return 1; }
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_lst, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm) { fprintf(stderr, "%s: missing Wayland globals\n", a->app_id); return 1; }

    surf = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, surf);
    xdg_surface_add_listener(xs, &xs_lst, NULL);
    toplevel = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(toplevel, &tl_lst, NULL);
    xdg_toplevel_set_title(toplevel, a->title);
    xdg_toplevel_set_app_id(toplevel, a->app_id);
    wl_surface_commit(surf);

    int fd = wl_display_get_fd(dpy);
    theme_next = ui_now_ms() + 1000;
    while (running) {
        present();
        wl_display_flush(dpy);
        long now = ui_now_ms(), wake = theme_next;
        if (rep_key >= 0 && rep_next < wake) wake = rep_next;
        int timeout = wake > now ? (int)(wake - now) : 0;
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int n = poll(&p, 1, timeout);
        if (n < 0 && errno != EINTR) break;
        if (n > 0 && wl_display_dispatch(dpy) < 0) break;
        now = ui_now_ms();
        if (rep_key >= 0 && now >= rep_next) {
            key_event(rep_key, 2);
            rep_next = now + 40;
        }
        if (now >= theme_next) {
            theme_next = now + 1000;
            while (waitpid(-1, NULL, WNOHANG) > 0) ;     /* programs it started */
            long s = theme_stamp();
            if (s != stamp) {
                stamp = s;
                theme_load(&ui_theme);
                dirty = 1;
            }
            if (app->tick) app->tick();
        }
    }
    wl_display_disconnect(dpy);
    return 0;
}

#endif

/* ---------------- widgets ---------------- */

int ui_in(int px_, int py_, int x, int y, int w, int h)
{
    return px_ >= x && px_ < x + w && py_ >= y && py_ < y + h;
}

void ui_panel(struct canvas *c, int x, int y, int w, int h)
{
    const struct theme *t = &ui_theme;
    gfx_fill(c, x, y, w, h, t->dark ? gfx_mix(t->win_bg, 0xffffffffU, 10) : 0xffffffffU);
    gfx_frame(c, x, y, w, h, t->win_border);
}

void ui_button(struct canvas *c, int x, int y, int w, int h, const char *label, int hot, int primary)
{
    const struct theme *t = &ui_theme;
    uint32_t bg = primary ? t->accent_col : t->button_bg;
    if (hot) bg = gfx_mix(bg, t->dark ? 0xffffffffU : 0xff000000U, 30);
    gfx_fill(c, x, y, w, h, bg);
    if (!primary) gfx_frame(c, x, y, w, h, t->win_border);
    int tw = gfx_text_w(label);
    gfx_text(c, x + (w - tw) / 2, y + (h - GFX_FONT_H) / 2, label, primary ? t->accent_text : t->button_text);
}

void ui_toggle(struct canvas *c, int x, int y, int on)
{
    const struct theme *t = &ui_theme;
    gfx_fill(c, x + 2, y, 36, 20, on ? t->accent_col : t->input_border);
    gfx_fill(c, x, y + 2, 40, 16, on ? t->accent_col : t->input_border);
    gfx_fill(c, on ? x + 22 : x + 4, y + 4, 14, 12, 0xffffffffU);
}

void ui_input(struct canvas *c, int x, int y, int w, const char *text, int cursor, int focused)
{
    const struct theme *t = &ui_theme;
    gfx_fill(c, x, y, w, 26, t->input_bg);
    gfx_frame(c, x, y, w, 26, focused ? t->accent_col : t->input_border);
    if (focused) gfx_fill(c, x, y + 25, w, 1, t->accent_col);
    struct canvas cc = *c;
    gfx_clip(&cc, x + 4, y, w - 8, 26);
    gfx_text(&cc, x + 6, y + 5, text, t->win_text);
    if (focused && cursor >= 0) {
        char tmp[256];
        snprintf(tmp, sizeof tmp, "%.*s", cursor, text);
        gfx_fill(&cc, x + 6 + gfx_text_w(tmp), y + 5, 1, 16, t->win_text);
    }
}
