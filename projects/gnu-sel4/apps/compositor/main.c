/*
 * The compositor's devices and event loop: one epoll over the Wayland display, the keyboard,
 * the mouse and a 60 Hz timer. Keyboard shortcuts (Windows-like):
 *   Super              Start menu            Alt+Tab, Super+Tab   next window
 *   Super+Space        next keyboard layout  Alt+F4, Super+Q      close the window
 *   Super+Enter        terminal (also Ctrl+Alt+T)                 Super+E files, Super+I settings
 *   Super+T            tiling on / off       Super+F              this window free / tiled
 *   Super+Up / Down    maximize / restore, minimize               Super+D show the desktop
 *   Super+Left / Right snap to a half (tiling: move the window in the order)
 *   Ctrl+Alt+Backspace end the session
 * The mouse: title bars move windows (to a screen edge: snap; to the top: maximize), edges
 * resize them, a double click maximizes.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include "compositor.h"
#include "keymap.h"
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef WEBDESK
#include <spawn.h>
#include <sys/epoll.h>
#include <sys/timerfd.h>
#endif
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
static struct comp *G;

struct linux_ev {
    uint64_t tv_sec, tv_usec;
    uint16_t type, code;
    int32_t value;
};

long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

#ifdef WEBDESK
void embed_launch(struct comp *c, const char *const argv[]);   /* embed.c: the program in this process */
void comp_spawn(struct comp *c, const char *const argv[]) { embed_launch(c, argv); }
#else
void comp_spawn(struct comp *c, const char *const argv[])
{
    (void)c;
    pid_t pid;
    if (posix_spawn(&pid, argv[0], NULL, NULL, (char *const *)argv, environ) != 0)
        fprintf(stderr, "compositor: cannot start %s\n", argv[0]);
}
#endif

void comp_quit(struct comp *c, int code)
{
    c->exit_code = code;
    c->running = false;
}

void comp_next_layout(struct comp *c)
{
    c->kb_idx = (c->kb_idx + 1) % c->th.nkb;
    keymap_set_layout(c->th.kb[c->kb_idx]);
    proto_send_layout(c);
    c->dirty = true;
}

/* Tiling on: every window takes a tile (where it was is kept for later); off: back there */
void comp_set_tiling(struct comp *c, int on)
{
    for (int i = 0; i < MAX_WINDOWS; i++) {
        struct comp_window *w = &c->wins[i];
        if (!w->used || w->maximized) continue;
        if (on && !w->floating && !w->snap) { w->rx = w->x; w->ry = w->y; w->rw = w->w; w->rh = w->h; }
        if (!on && !w->floating) { w->x = w->rx; w->y = w->ry; w->w = w->rw; w->h = w->rh; }
        w->floating = false;
        w->snap = 0;
    }
    c->th.tiling = on;
    theme_save(&c->th);
    c->th_stamp = theme_stamp();
    wm_layout(c);
}

/* ---------------- keyboard ---------------- */

#ifdef WEBDESK
void embed_text(const char *s, size_t n);
#endif
static void on_text(const char *s, size_t n)
{
    char t[16];
    if (!n || n >= sizeof t) return;
    memcpy(t, s, n);
    t[n] = 0;
#ifdef WEBDESK
    if (!G->menu_open) { embed_text(s, n); return; }      /* in one process: the focused program */
#endif
    shell_text(G, t);
}

static bool super_key(struct comp *c, int code)
{
    int f = c->focus;
    bool shift = key_held(c, 42) || key_held(c, 54);
    struct comp_window *w = f >= 0 ? &c->wins[f] : NULL;
    static const char *const term[] = { "/bin/wlterm", NULL }, *const files[] = { "/bin/files", NULL };
    static const char *const settings[] = { "/bin/settings", NULL };
    switch (code) {
    case 57: comp_next_layout(c); return true;
    case 28: comp_spawn(c, term); return true;
    case 18: comp_spawn(c, files); return true;
    case 23: comp_spawn(c, settings); return true;
    case 20: comp_set_tiling(c, !c->th.tiling); return true;
    case 32: wm_show_desktop(c); return true;
    case 16: wm_close(c, f); return true;
    case 15: wm_cycle(c); return true;
    }
    if (!w) return true;
    switch (code) {
    case 33:                                                    /* F: free / tiled */
        if (c->th.tiling) { w->floating = !w->floating; wm_layout(c); }
        break;
    case 103:                                                   /* Up */
        if (!w->maximized) wm_toggle_max(c, f);
        break;
    case 108:                                                   /* Down */
        if (w->maximized) wm_toggle_max(c, f);
        else if (w->snap) wm_snap(c, f, 0);
        else wm_minimize(c, f);
        break;
    case 105: case 106: {                                       /* Left, Right */
        int side = code == 105 ? -1 : 1;
        if (wm_tiled(c, w) || (c->th.tiling && shift)) wm_swap(c, f, side);
        else if (w->snap == -side) wm_snap(c, f, 0);
        else wm_snap(c, f, side);
        break;
    }
    }
    return true;
}

static void on_key(struct comp *c, int code, int value)
{
    bool repeat = value && key_held(c, code);
    if (code < 256) {
        if (value) c->keys[code / 8] |= (uint8_t)(1 << (code % 8));
        else c->keys[code / 8] &= (uint8_t)~(1 << (code % 8));
    }
    if (code == 125 || code == 126) {                           /* Super: never to the windows */
        if (value && !repeat) c->super_used = false;
        else if (!value && !c->super_used) shell_toggle_menu(c);
        return;
    }
    keymap_evdev_key((uint16_t)code, value, false);             /* text for the Start menu's search */
    if (!value) { proto_send_key(c, (uint32_t)code, 0); return; }
    bool alt = key_held(c, 56), ctrl = key_held(c, 29) || key_held(c, 97);
    if (key_held(c, 125) || key_held(c, 126)) {
        c->super_used = true;
        if (!repeat || code == 105 || code == 106) super_key(c, code);
        return;
    }
    if (alt && code == 15) { if (!repeat) wm_cycle(c); return; }
    if (alt && code == 62) { if (!repeat) wm_close(c, c->focus); return; }
    if (alt && code == 59) { if (!repeat) shell_toggle_menu(c); return; }
    if (ctrl && alt && code == 20) { static const char *const t[] = { "/bin/wlterm", NULL }; if (!repeat) comp_spawn(c, t); return; }
    if (ctrl && alt && code == 14) { comp_quit(c, EXIT_LOGOUT); return; }
    if (shell_key(c, code)) return;
#ifdef WEBDESK
    proto_send_key(c, (uint32_t)code, 1);                       /* the page's key repeats come as they are */
#else
    if (!repeat) proto_send_key(c, (uint32_t)code, 1);          /* clients repeat keys themselves */
#endif
}

static void handle_kbd(struct comp *c)
{
    struct linux_ev ev;
    while (read(c->kbd_fd, &ev, sizeof ev) == (ssize_t)sizeof ev)
        if (ev.type == 1 /* EV_KEY */) on_key(c, ev.code, ev.value);
}

/* ---------------- mouse ---------------- */

static void pointer_moved(struct comp *c)
{
    c->dirty = true;
    if (c->drag && c->drag_win >= 0) {
        struct comp_window *w = &c->wins[c->drag_win];
        if (c->drag == 1) {
            w->x = c->ptr_x - c->drag_dx;
            w->y = c->ptr_y - c->drag_dy;
            if (w->y < 0) w->y = 0;
            if (w->y > c->fb_h - TASKBAR_H - TITLE_H) w->y = c->fb_h - TASKBAR_H - TITLE_H;
        } else {
            int dx = c->ptr_x - c->drag_dx, dy = c->ptr_y - c->drag_dy;
            int x = c->drag_x0, y = c->drag_y0, ww = c->drag_w0, hh = c->drag_h0;
            if (c->drag_edges & EDGE_R) ww += dx;
            if (c->drag_edges & EDGE_B) hh += dy;
            if (c->drag_edges & EDGE_L) { ww -= dx; x += dx; }
            if (c->drag_edges & EDGE_T) { hh -= dy; y += dy; }
            if (ww < 240) { if (c->drag_edges & EDGE_L) x -= 240 - ww; ww = 240; }
            if (hh < 140) { if (c->drag_edges & EDGE_T) y -= 140 - hh; hh = 140; }
            w->x = x; w->y = y; w->w = ww; w->h = hh;
            if (now_ms() - c->drag_cfg_ms > 60) { c->drag_cfg_ms = now_ms(); wm_configure(c, c->drag_win); }
        }
        return;
    }
    if (c->grab_win >= 0) { proto_ptr_motion(c); return; }
    int i = -1, edges = 0;
    enum hit hit = HIT_NONE;
    if (!shell_pointer(c, 0, false)) {
        i = wm_at(c, c->ptr_x, c->ptr_y);
        if (i >= 0) hit = wm_hit(c, i, c->ptr_x, c->ptr_y, &edges);
    }
    c->hover_win = i;
    c->hover_hit = hit;
    proto_ptr_focus(c, hit == HIT_CLIENT ? i : -1);
    if (hit == HIT_CLIENT) proto_ptr_motion(c);
}

static void start_move(struct comp *c, int i)
{
    struct comp_window *w = &c->wins[i];
    if (w->maximized || w->snap) {                  /* comes off at its old size, under the pointer */
        int fx = w->w ? (c->ptr_x - w->x) * w->rw / w->w : w->rw / 2;
        w->maximized = false;
        w->snap = 0;
        w->w = w->rw; w->h = w->rh;
        w->x = c->ptr_x - fx;
        w->y = c->ptr_y - TITLE_H / 2;
        wm_layout(c);
    } else if (wm_tiled(c, w)) {                    /* out of the tiles */
        w->floating = true;
        wm_layout(c);
    }
    c->drag = 1;
    c->drag_win = i;
    c->drag_dx = c->ptr_x - w->x;
    c->drag_dy = c->ptr_y - w->y;
}

static void end_drag(struct comp *c)
{
    struct comp_window *w = &c->wins[c->drag_win];
    int i = c->drag_win, mode = c->drag;
    c->drag = 0;
    if (mode == 1 && c->ptr_y <= 0) { wm_toggle_max(c, i); return; }
    if (mode == 1 && c->ptr_x <= 0) { wm_snap(c, i, -1); return; }
    if (mode == 1 && c->ptr_x >= c->fb_w - 1) { wm_snap(c, i, 1); return; }
    w->rx = w->x; w->ry = w->y; w->rw = w->w; w->rh = w->h;
    wm_configure(c, i);
}

static void button(struct comp *c, uint32_t code, bool pressed)
{
    int b = code == 0x110 ? 1 : code == 0x112 ? 2 : code == 0x111 ? 3 : 0;
    if (!b) return;
    if (!pressed) {
        if (c->drag) { end_drag(c); pointer_moved(c); return; }
        if (c->grab_win >= 0) {
            proto_ptr_button(c, code, 0);
            c->grab_win = -1;
            pointer_moved(c);
        }
        return;
    }
    if (c->grab_win >= 0) { proto_ptr_button(c, code, 1); return; }
    if (shell_pointer(c, b, true)) return;
    int i = wm_at(c, c->ptr_x, c->ptr_y), edges;
    if (i < 0) return;
    enum hit hit = wm_hit(c, i, c->ptr_x, c->ptr_y, &edges);
    wm_focus(c, i);
    switch (hit) {
    case HIT_CLIENT:
        c->grab_win = i;
        proto_ptr_focus(c, i);
        proto_ptr_button(c, code, 1);
        break;
    case HIT_TITLE:
        if (b != 1) break;
        if (c->click_win == i && now_ms() - c->click_ms < 400) { c->click_win = -1; wm_toggle_max(c, i); break; }
        c->click_win = i;
        c->click_ms = now_ms();
        start_move(c, i);
        break;
    case HIT_MIN: wm_minimize(c, i); break;
    case HIT_MAX: wm_toggle_max(c, i); break;
    case HIT_CLOSE: wm_close(c, i); break;
    case HIT_EDGE:
        if (b != 1) break;
        c->drag = 2;
        c->drag_win = i;
        c->drag_edges = edges;
        c->drag_dx = c->ptr_x;
        c->drag_dy = c->ptr_y;
        c->drag_x0 = c->wins[i].x; c->drag_y0 = c->wins[i].y;
        c->drag_w0 = c->wins[i].w; c->drag_h0 = c->wins[i].h;
        break;
    default: break;
    }
}

static void handle_mouse(struct comp *c)
{
    struct linux_ev ev;
    static int wheel, moved;
    static uint32_t btn_code[8];
    static bool btn_down[8];
    static int nbtn;
    while (read(c->mouse_fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
        if (ev.type == 2 /* EV_REL */) {
            if (ev.code == 0) c->ptr_x += ev.value;
            else if (ev.code == 1) c->ptr_y += ev.value;
            else if (ev.code == 8) wheel += ev.value;
            moved |= ev.code < 2;
        } else if (ev.type == 3 /* EV_ABS */) {
            if (ev.code == 0) c->ptr_x = (int)((int64_t)ev.value * c->fb_w / 32768);
            else if (ev.code == 1) c->ptr_y = (int)((int64_t)ev.value * c->fb_h / 32768);
            moved = 1;
        } else if (ev.type == 1 /* EV_KEY */ && nbtn < 8) {
            btn_code[nbtn] = ev.code;
            btn_down[nbtn++] = ev.value != 0;
        } else if (ev.type == 0 /* EV_SYN */) {
            if (c->ptr_x < 0) c->ptr_x = 0;
            if (c->ptr_y < 0) c->ptr_y = 0;
            if (c->ptr_x >= c->fb_w) c->ptr_x = c->fb_w - 1;
            if (c->ptr_y >= c->fb_h) c->ptr_y = c->fb_h - 1;
            if (moved) pointer_moved(c);
            for (int k = 0; k < nbtn; k++) button(c, btn_code[k], btn_down[k]);
            if (wheel && c->ptr_win >= 0) proto_ptr_axis(c, -wheel);
            wheel = moved = nbtn = 0;
        }
    }
}

/* ---------------- the loop ---------------- */

static void tick(struct comp *c)
{
    static int n;
    if (++n % 60) return;                       /* once a second */
    while (waitpid(-1, NULL, WNOHANG) > 0) ;
    long s = theme_stamp();
    if (s != c->th_stamp) {                     /* the settings program changed the theme */
        int layout = c->th.kb[c->kb_idx];
        c->th_stamp = s;
        theme_load(&c->th);
        c->kb_idx = 0;
        for (int k = 0; k < c->th.nkb; k++) if (c->th.kb[k] == layout) c->kb_idx = k;
        keymap_set_layout(c->th.kb[c->kb_idx]);
        proto_send_layout(c);
        render_wallpaper(c);
        wm_layout(c);
    }
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    if (tm.tm_min != c->clock_min) { c->clock_min = tm.tm_min; c->dirty = true; }
}

#ifdef WEBDESK
#include "../webdesk/web_main.inc"
#else
static void ep_add(int ep, int fd)
{
    if (fd < 0) return;
    struct epoll_event ev = { .events = EPOLLIN, .data.fd = fd };
    epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);
}

int main(int argc, char **argv)
{
    static struct comp c = { .fb_fd = -1, .kbd_fd = -1, .mouse_fd = -1, .timer_fd = -1, .xkb_fd = -1,
                             .focus = -1, .ptr_win = -1, .grab_win = -1, .hover_win = -1, .drag_win = -1,
                             .click_win = -1, .clock_min = -1, .running = true };
    G = &c;
    signal(SIGPIPE, SIG_IGN);
    for (int i = 1; i < argc; i++) c.session |= !strcmp(argv[i], "--session");
    if (!getenv("XDG_RUNTIME_DIR")) setenv("XDG_RUNTIME_DIR", "/tmp", 1);
    const char *user = getenv("USER");
    struct passwd *pw = user ? NULL : getpwuid(getuid());
    snprintf(c.user, sizeof c.user, "%s", user ? user : pw ? pw->pw_name : "usuario");
    if (c.session && getenv("HOME")) {                 /* the usual folders, the first time */
        static const char *const dirs[] = { "Documentos", "Descargas", "Imágenes", "Música", "Escritorio" };
        char p[512];
        for (unsigned k = 0; k < sizeof dirs / sizeof *dirs; k++) {
            snprintf(p, sizeof p, "%s/%s", getenv("HOME"), dirs[k]);
            mkdir(p, 0755);
        }
    }
    theme_load(&c.th);
    c.th_stamp = theme_stamp();
    keymap_set_layout(c.th.kb[0]);
    keymap_set_callbacks(on_text, NULL);

    c.dpy = wl_display_create();
    if (!c.dpy) { fprintf(stderr, "wl_display_create failed\n"); return 1; }
    const char *sock = wl_display_add_socket_auto(c.dpy);
    if (!sock) { fprintf(stderr, "wl_display_add_socket_auto failed\n"); return 1; }
    setenv("WAYLAND_DISPLAY", sock, 1);
    if (render_init(&c) < 0) return 1;
    proto_init(&c);

    c.kbd_fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    c.mouse_fd = open("/dev/input/event1", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    c.timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    struct itimerspec its = { .it_interval = { 0, 16666667L }, .it_value = { 0, 16666667L } };
    timerfd_settime(c.timer_fd, 0, &its, NULL);
    struct wl_event_loop *loop = wl_display_get_event_loop(c.dpy);
    int wl_fd = wl_event_loop_get_fd(loop);
    c.ep_fd = epoll_create1(EPOLL_CLOEXEC);
    ep_add(c.ep_fd, wl_fd);
    ep_add(c.ep_fd, c.kbd_fd);
    ep_add(c.ep_fd, c.mouse_fd);
    ep_add(c.ep_fd, c.timer_fd);

    for (int i = 1; i < argc; i++) {
        static const char *const term[] = { "/bin/wlterm", NULL }, *const demo[] = { "/bin/wldemo", NULL };
        if (!strcmp(argv[i], "--term")) comp_spawn(&c, term);
        else if (!strcmp(argv[i], "--demo")) comp_spawn(&c, demo);
    }

    render_frame(&c);
    struct epoll_event evs[8];
    while (c.running) {
        wl_display_flush_clients(c.dpy);
        int n = epoll_wait(c.ep_fd, evs, 8, -1);
        for (int i = 0; i < n; i++) {
            int fd = evs[i].data.fd;
            if (fd == wl_fd) wl_event_loop_dispatch(loop, 0);
            else if (fd == c.kbd_fd) handle_kbd(&c);
            else if (fd == c.mouse_fd) handle_mouse(&c);
            else if (fd == c.timer_fd) {
                uint64_t exp;
                (void)read(c.timer_fd, &exp, sizeof exp);
                tick(&c);
                proto_send_frames(&c, (uint32_t)now_ms());
                render_frame(&c);
            }
        }
    }

    for (int i = 0; i < MAX_WINDOWS; i++) wm_close(&c, i);     /* the programs see the end */
    wl_display_flush_clients(c.dpy);
    wl_display_destroy_clients(c.dpy);
    render_cleanup(&c);
    wl_display_destroy(c.dpy);
    return c.exit_code;
}
#endif
