/*
 * The browser port's desktop (wasmkit): the compositor's window manager and shell with the
 * programs inside the same process, as there is no Wayland to join them (no processes sharing
 * memory in WebAssembly). A program is the one that apps/files and apps/settings are on seL4,
 * with its main run here; ui_run adds a window instead of opening a connection, and the
 * compositor's proto_* calls (what it tells a Wayland client) become calls of the program's
 * callbacks. One window for each program: starting it again raises it.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "compositor.h"
#include "keymap.h"
#include "ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void embed_launch(struct comp *c, const char *const argv[]);
int files_main(int argc, char **argv);
int settings_main(int argc, char **argv);
int webterm_main(int argc, char **argv);                 /* webterm.c */
void embed_term_bytes(const char *s, size_t n);

struct ewin {
    bool used, dirty, quit;
    char name[16];
    struct ui_app app;
    struct comp_surface surf;
    int win, ctrl, shift, px, py;
    long tick_next;
    void (*poll)(void), (*on_close)(void);   /* a program with a device to watch: each frame, and at its end */
    bool raw;                                /* the keyboard's bytes as they come (a terminal) */
    struct ui_zones zs;
};
static struct ewin E[MAX_WINDOWS];
static struct ewin *cur;                  /* the one whose callback runs */
static struct ewin *last;                 /* the window ui_run made last */
static struct comp *C;
static const char *launching;

static void enter(struct ewin *e)
{
    ui_theme = C->th;
    ui_w = e->surf.w; ui_h = e->surf.h;
    ui_ctrl = e->ctrl; ui_shift = e->shift; ui_px = e->px; ui_py = e->py;
    ui_zs = &e->zs;
    cur = e;
}
static void leave(void)
{
    if (cur) { cur->ctrl = ui_ctrl; cur->shift = ui_shift; cur->px = ui_px; cur->py = ui_py; }
    cur = NULL;
}
static struct ewin *of_win(int i)
{
    for (int k = 0; k < MAX_WINDOWS; k++) if (E[k].used && E[k].win == i) return &E[k];
    return NULL;
}
static void resize(struct ewin *e, int w, int h)
{
    if (w < 160) w = 160;
    if (h < 120) h = 120;
    if (e->surf.px && w == e->surf.w && h == e->surf.h) return;
    free(e->surf.px);
    e->surf.px = calloc((size_t)w * h, 4);
    e->surf.w = w; e->surf.h = h;
    e->dirty = true;
}
static void draw(struct ewin *e)
{
    struct canvas cv;
    enter(e);
    gfx_init(&cv, e->surf.px, e->surf.w, e->surf.h, e->surf.w);
    gfx_fill(&cv, 0, 0, e->surf.w, e->surf.h, ui_theme.win_bg);
    ui_zs->n = 0;
    if (e->app.draw) e->app.draw(&cv);
    leave();
    e->dirty = false;
}
static void destroy(struct ewin *e)
{
    int i = e->win;
    if (e->on_close) { enter(e); e->on_close(); leave(); }
    free(e->surf.px);
    memset(e, 0, sizeof *e);
    if (C->ptr_win == i) C->ptr_win = -1;
    if (C->grab_win == i) C->grab_win = -1;
    wm_remove(C, i);
    C->dirty = true;
}

/* ---------------- what the programs call (ui.h) ---------------- */

void ui_redraw(void) { if (cur) cur->dirty = true; }
void ui_quit(void) { if (cur) cur->quit = true; }
void ui_set_title(const char *t)
{
    if (!cur) return;
    snprintf(C->wins[cur->win].title, sizeof C->wins[0].title, "%s", t);
    C->dirty = true;
}
int ui_spawn(char *const argv[]) { embed_launch(C, (const char *const *)argv); return 0; }

int ui_run(struct ui_app *a)
{
    struct ewin *e = NULL;
    for (int k = 0; k < MAX_WINDOWS; k++) if (E[k].used && !strcmp(E[k].name, launching)) e = &E[k];
    if (e) {                                         /* running: raise it and let it redraw */
        e->app.title = a->title;
        snprintf(C->wins[e->win].title, sizeof C->wins[0].title, "%s", a->title);
        e->dirty = true;
        if (C->wins[e->win].minimized) C->wins[e->win].minimized = false;
        wm_focus(C, e->win);
        return 0;
    }
    for (int k = 0; k < MAX_WINDOWS && !e; k++) if (!E[k].used) e = &E[k];
    if (!e) return 1;
    memset(e, 0, sizeof *e);
    e->used = true;
    snprintf(e->name, sizeof e->name, "%s", launching);
    e->app = *a;                                     /* the program's main returns: keep a copy */
    e->px = e->py = -1;
    resize(e, a->w, a->h);
    int i = wm_new(C, &e->surf);
    if (i < 0) { free(e->surf.px); e->used = false; return 1; }
    e->win = i;
    struct comp_window *w = &C->wins[i];
    snprintf(w->title, sizeof w->title, "%s", a->title);
    snprintf(w->app_id, sizeof w->app_id, "%s", a->app_id);
    w->toplevel = w->xdg_surf = (struct wl_resource *)e;     /* only tested for being set */
    draw(e);
    e->tick_next = now_ms() + 1000;
    last = e;
    e->raw = !strcmp(e->name, "wlterm");
    wm_map(C, i);
    return 0;
}

void embed_launch(struct comp *c, const char *const argv[])
{
    C = c;
    const char *b = strrchr(argv[0], '/');
    b = b ? b + 1 : argv[0];
    int argc = 0;
    while (argv[argc]) argc++;
    int (*mainf)(int, char **) = !strcmp(b, "files") ? files_main : !strcmp(b, "settings") ? settings_main :
                                 !strcmp(b, "wlterm") ? webterm_main : NULL;
    if (!mainf) return;
    launching = b;
    char *av[16];
    for (int k = 0; k < argc && k < 15; k++) av[k] = (char *)argv[k], av[k + 1] = NULL;
    mainf(argc < 15 ? argc : 15, av);
}

/* a program with a device to watch (the terminal's pty): called every frame, and when it ends */
void embed_hooks(void (*poll_fn)(void), void (*close_fn)(void))
{
    if (last) { last->poll = poll_fn; last->on_close = close_fn; }
}

/* ---------------- what the compositor tells a client (proto.c's calls) ---------------- */

int proto_init(struct comp *c) { C = c; return 0; }

void proto_send_frames(struct comp *c, uint32_t msec)
{
    (void)msec;
    for (int k = 0; k < MAX_WINDOWS; k++) {
        struct ewin *e = &E[k];
        if (!e->used) continue;
        long now = now_ms();
        if (now >= e->tick_next) {
            e->tick_next = now + 1000;
            if (e->app.tick) { enter(e); e->app.tick(); leave(); }
        }
        if (e->poll) { enter(e); e->poll(); leave(); }
        if (e->quit) { destroy(e); continue; }
        if (e->dirty) { draw(e); c->dirty = true; }
    }
}

void proto_send_key(struct comp *c, uint32_t key, uint32_t state)
{
    struct ewin *e = c->focus >= 0 ? of_win(c->focus) : NULL;
    if (!e) return;
    enter(e);
    if (key == 29 || key == 97) ui_ctrl = state != 0;
    if (key == 42 || key == 54) ui_shift = state != 0;
    if (state && e->app.key) e->app.key((int)key);
    leave();
    e->dirty = true;
}
void proto_kbd_focus(struct comp *c, int old_win, int new_win)
{
    (void)c; (void)new_win;
    struct ewin *e = old_win >= 0 ? of_win(old_win) : NULL;
    if (e) e->ctrl = e->shift = 0;
}
void proto_send_layout(struct comp *c) { (void)c; }

/* the pointer in the window's own pixels */
static void local(struct comp *c, struct ewin *e, int *x, int *y)
{
    int cx, cy, cw, ch;
    wm_client_rect(&c->wins[e->win], &cx, &cy, &cw, &ch);
    *x = c->ptr_x - cx; *y = c->ptr_y - cy;
}
static void point(struct comp *c, struct ewin *e, int button, int pressed)
{
    int x, y;
    local(c, e, &x, &y);
    enter(e);
    ui_px = x; ui_py = y;
    if (e->app.pointer) e->app.pointer(x, y, button, pressed);
    leave();
    e->dirty = true;
}
void proto_ptr_focus(struct comp *c, int win)
{
    if (win == c->ptr_win) return;
    struct ewin *o = c->ptr_win >= 0 ? of_win(c->ptr_win) : NULL;
    if (o) { enter(o); ui_px = ui_py = -1; if (o->app.pointer) o->app.pointer(-1, -1, 0, 0); leave(); o->dirty = true; }
    c->ptr_win = win;
    struct ewin *n = win >= 0 ? of_win(win) : NULL;
    if (n) point(c, n, 0, 0);
}
void proto_ptr_motion(struct comp *c)
{
    struct ewin *e = c->ptr_win >= 0 ? of_win(c->ptr_win) : NULL;
    if (e) point(c, e, 0, 0);
}
void proto_ptr_button(struct comp *c, uint32_t btn, uint32_t state)
{
    struct ewin *e = c->ptr_win >= 0 ? of_win(c->ptr_win) : NULL;
    int b = btn == 0x110 ? UI_LEFT : btn == 0x111 ? UI_RIGHT : btn == 0x112 ? UI_MIDDLE : 0;
    if (e && b) point(c, e, b, state != 0);
}
void proto_ptr_axis(struct comp *c, int steps)
{
    struct ewin *e = c->ptr_win >= 0 ? of_win(c->ptr_win) : NULL;
    if (!e || !e->app.scroll) return;
    int x, y;
    local(c, e, &x, &y);
    enter(e);
    e->app.scroll(x, y, steps);
    leave();
    e->dirty = true;
}

void proto_configure(struct comp *c, int i, int w, int h, int flags)
{
    (void)c; (void)flags;
    struct ewin *e = of_win(i);
    if (e) resize(e, w, h);
}
void proto_close(struct comp *c, int i)
{
    (void)c;
    struct ewin *e = of_win(i);
    if (e) destroy(e);
}

/* typed text goes to the program with the keyboard (the Start menu's search has it first); a
 * terminal takes every byte the keyboard layer makes, control ones and sequences too */
void embed_text(const char *s, size_t n)
{
    if (!C || C->focus < 0 || !n) return;
    struct ewin *e = of_win(C->focus);
    if (!e) return;
    if (e->raw) { embed_term_bytes(s, n); return; }
    if ((unsigned char)s[0] < 0x20 || s[0] == 0x7f || !e->app.text) return;
    enter(e);
    e->app.text(s);
    leave();
    e->dirty = true;
}
