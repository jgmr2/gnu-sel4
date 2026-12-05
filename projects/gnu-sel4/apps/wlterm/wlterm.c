/*
 * wlterm: native Wayland terminal emulator for GNU/seL4 (Phase 4).
 * Reuses console/term.c (xterm-256color), console/keymap.c (Latam/US),
 * and font_spleen.h over /dev/ptmx and wl_shm + xdg-shell.
 *   wlterm [-t TITLE] [-a APP_ID] [-e PROGRAM ARGS...]   (default: $SHELL)
 * The keyboard layout is the one the compositor announces (the XKB group of the modifiers).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xdg-shell-client-protocol.h>
#include "term.h"
#include "keymap.h"
#include "font_spleen.h"

static struct wl_display *dpy;
static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_seat *seat;
static struct wl_keyboard *kbd;
static struct wl_surface *surf;
static struct wl_buffer *wlbuf;
static uint32_t *px;
static size_t px_bytes;
static int win_w = 800, win_h = 480, cols = 100, rows = 30;
static int pty_fd = -1, dirty = 1, configured;
static pid_t child_pid = -1;
static char **run_argv;                 /* -e: the program to run instead of the shell */
static int rep_key = -1;                /* key repeat (Wayland leaves it to the client) */
static long rep_next;

static long mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static const uint8_t *glyph(uint32_t ch)
{
    int lo = 0, hi = FONT_N - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (font_cp[mid] == ch) return font_bits[mid];
        if (font_cp[mid] < ch) lo = mid + 1; else hi = mid - 1;
    }
    return ch == '?' ? font_bits[0] : glyph('?');
}

void fb_draw_cell(int col, int row, uint32_t ch, uint32_t fg, uint32_t bg, int attrs)
{
    if (!px || col < 0 || row < 0 || col >= cols || row >= rows) return;
    if ((attrs & ATTR_REVERSE) ^ ((attrs & ATTR_CURSOR) ? ATTR_REVERSE : 0)) {
        uint32_t t = fg; fg = bg; bg = t;
    }
    uint32_t argb_fg = 0xff000000U | (fg & 0x00ffffffU);
    uint32_t argb_bg = 0xff000000U | (bg & 0x00ffffffU);
    const uint8_t *g = glyph(ch);
    uint32_t *dst = px + (size_t)row * FONT_H * (size_t)win_w + (size_t)col * FONT_W;
    for (int y = 0; y < FONT_H; y++, dst += win_w) {
        uint8_t bits = g[y];
        if ((attrs & ATTR_UNDERLINE) && y == FONT_H - 1) bits = 0xff;
        for (int x = 0; x < FONT_W; x++)
            dst[x] = (bits & (0x80 >> x)) ? argb_fg : argb_bg;
    }
    dirty = 1;
}

void term_reply(const char *s, size_t n)
{
    if (pty_fd >= 0 && n) (void)write(pty_fd, s, n);
}

static void on_pty_write(const char *s, size_t n) { term_reply(s, n); }

static void alloc_buffer(int w, int h)
{
    if (w < FONT_W * 10) w = FONT_W * 10;
    if (h < FONT_H * 4) h = FONT_H * 4;
    if (wlbuf) { wl_buffer_destroy(wlbuf); wlbuf = NULL; }
    if (px && px != MAP_FAILED) { munmap(px, px_bytes); px = NULL; }

    win_w = w; win_h = h;
    px_bytes = (size_t)w * (size_t)h * 4;
    int fd = memfd_create("wlterm-shm", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)px_bytes) < 0) { if (fd >= 0) close(fd); return; }
    px = mmap(NULL, px_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (px == MAP_FAILED) { px = NULL; close(fd); return; }
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) px[i] = 0xff141414U;   /* term.c DEF_BG */

    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)px_bytes);
    wlbuf = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);

    int old_cols = cols, old_rows = rows;
    cols = w / FONT_W; if (cols > TERM_MAX_COLS) cols = TERM_MAX_COLS;
    rows = h / FONT_H; if (rows > TERM_MAX_ROWS) rows = TERM_MAX_ROWS;
    if (cols != old_cols || rows != old_rows) term_init(cols, rows);
    if (pty_fd >= 0) {
        struct winsize ws = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols };
        ioctl(pty_fd, TIOCSWINSZ, &ws);
    }
    term_render();
    dirty = 1;
}

static void present(void)
{
    if (!configured || !surf || !wlbuf || !dirty) return;
    wl_surface_attach(surf, wlbuf, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, win_w, win_h);
    wl_surface_commit(surf);
    dirty = 0;
}

static void kbd_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int fd, uint32_t sz) { (void)d; (void)k; (void)fmt; (void)sz; if (fd >= 0) close(fd); }
static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *keys) { (void)d; (void)k; (void)s; (void)sf; (void)keys; }
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) { (void)d; (void)k; (void)s; (void)sf; rep_key = -1; }
static void kbd_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t st)
{
    (void)d; (void)k; (void)s; (void)t;
    keymap_evdev_key((uint16_t)key, (int32_t)st, term_app_cursor());
    int modifier = key == 29 || key == 97 || key == 42 || key == 54 || key == 56 || key == 100 || key == 58;
    if (st && !modifier) { rep_key = (int)key; rep_next = mono_ms() + 400; }
    else if ((int)key == rep_key) rep_key = -1;
}
static void kbd_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t grp)
{
    (void)d; (void)k; (void)s; (void)dep; (void)lat; (void)lck;
    keymap_set_layout((int)grp);
}
static void kbd_rep(void *d, struct wl_keyboard *k, int32_t rate, int32_t del) { (void)d; (void)k; (void)rate; (void)del; }
static const struct wl_keyboard_listener kbd_lst = {
    .keymap = kbd_keymap, .enter = kbd_enter, .leave = kbd_leave,
    .key = kbd_key, .modifiers = kbd_mods, .repeat_info = kbd_rep,
};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps)
{
    (void)d;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !kbd) {
        kbd = wl_seat_get_keyboard(s);
        wl_keyboard_add_listener(kbd, &kbd_lst, NULL);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_lst = { .capabilities = seat_caps, .name = seat_name };

static int spawn_shell(void);

static void xs_cfg(void *d, struct xdg_surface *xs, uint32_t ser)
{
    (void)d;
    xdg_surface_ack_configure(xs, ser);
    if (!wlbuf) alloc_buffer(win_w, win_h);
    if (pty_fd < 0) spawn_shell();
    configured = 1;
    present();
}
static const struct xdg_surface_listener xs_lst = { .configure = xs_cfg };

static void tl_cfg(void *d, struct xdg_toplevel *tl, int32_t w, int32_t h, struct wl_array *st)
{
    (void)d; (void)tl; (void)st;
    if (w > 0 && h > 0 && (w != win_w || h != win_h)) alloc_buffer(w, h);
}
static void tl_close(void *d, struct xdg_toplevel *tl) { (void)d; (void)tl; exit(0); }
static const struct xdg_toplevel_listener tl_lst = { .configure = tl_cfg, .close = tl_close };

static void wm_ping(void *d, struct xdg_wm_base *w, uint32_t ser) { (void)d; xdg_wm_base_pong(w, ser); }
static const struct xdg_wm_base_listener wm_lst = { .ping = wm_ping };

static void reg_global(void *d, struct wl_registry *r, uint32_t id, const char *iface, uint32_t ver)
{
    (void)d; (void)ver;
    if (!strcmp(iface, wl_compositor_interface.name)) comp = wl_registry_bind(r, id, &wl_compositor_interface, 4);
    else if (!strcmp(iface, wl_shm_interface.name)) shm = wl_registry_bind(r, id, &wl_shm_interface, 1);
    else if (!strcmp(iface, xdg_wm_base_interface.name)) { wm = wl_registry_bind(r, id, &xdg_wm_base_interface, 1); xdg_wm_base_add_listener(wm, &wm_lst, NULL); }
    else if (!strcmp(iface, wl_seat_interface.name)) { seat = wl_registry_bind(r, id, &wl_seat_interface, 5); wl_seat_add_listener(seat, &seat_lst, NULL); }
}
static void reg_rem(void *d, struct wl_registry *r, uint32_t id) { (void)d; (void)r; (void)id; }
static const struct wl_registry_listener reg_lst = { .global = reg_global, .global_remove = reg_rem };

static void wlog(const char *ev, const char *detail, long a, long b)
{
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd < 0) fd = open("/tmp/wlterm.log", O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd >= 0) {
        dprintf(fd, "{\"c\":\"wlterm\",\"ev\":\"%s\",\"d\":\"%s\",\"a\":%ld,\"b\":%ld}\n",
                ev, detail ? detail : "", a, b);
        close(fd);
    }
}

static int spawn_shell(void)
{
    pty_fd = open("/dev/ptmx", O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (pty_fd < 0) { wlog("ptmx_err", strerror(errno), errno, 0); return -1; }
    if (grantpt(pty_fd) < 0 || unlockpt(pty_fd) < 0) { wlog("unlock_err", strerror(errno), errno, 0); return -1; }
    char *slave = ptsname(pty_fd);
    if (!slave) { wlog("ptsname_err", strerror(errno), errno, 0); return -1; }
    wlog("spawn_shell", slave, pty_fd, 0);

    child_pid = fork();
    if (child_pid < 0) { wlog("fork_err", strerror(errno), errno, 0); return -1; }
    if (child_pid == 0) {
        setsid();
        int sfd = open(slave, O_RDWR);
        if (sfd < 0) { wlog("slave_open_err", slave, errno, 0); _exit(127); }
        ioctl(sfd, TIOCSCTTY, 0);
        dup2(sfd, 0); dup2(sfd, 1); dup2(sfd, 2);
        if (sfd > 2) close(sfd);
        setenv("TERM", "xterm-256color", 1);
        if (run_argv) {
            execvp(run_argv[0], run_argv);
            fprintf(stderr, "wlterm: %s: %s\n", run_argv[0], strerror(errno));
            sleep(3);
            _exit(127);
        }
        const char *sh = getenv("SHELL");
        if (!sh || !*sh) sh = "/bin/zsh";
        execl(sh, sh, (char *)0);
        execl("/bin/sh", "sh", (char *)0);
        _exit(127);
    }
    fcntl(pty_fd, F_SETFL, fcntl(pty_fd, F_GETFL) | O_NONBLOCK);
    struct winsize ws = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols };
    ioctl(pty_fd, TIOCSWINSZ, &ws);
    return 0;
}

int main(int argc, char **argv)
{
    const char *title = "Terminal", *app_id = "wlterm";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-t") && i + 1 < argc) title = argv[++i];
        else if (!strcmp(argv[i], "-a") && i + 1 < argc) app_id = argv[++i];
        else if (!strcmp(argv[i], "-e") && i + 1 < argc) { run_argv = &argv[i + 1]; break; }
        else { fprintf(stderr, "usage: wlterm [-t TITLE] [-a APP_ID] [-e PROGRAM ARGS...]\n"); return 2; }
    }
    if (!getenv("XDG_RUNTIME_DIR")) setenv("XDG_RUNTIME_DIR", "/tmp", 1);
    dpy = wl_display_connect(NULL);
    if (!dpy) { fprintf(stderr, "wlterm: cannot connect to Wayland display\n"); return 1; }
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_lst, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm) { fprintf(stderr, "wlterm: missing Wayland globals\n"); return 1; }

    term_init(cols, rows);
    keymap_set_callbacks(on_pty_write, NULL);

    surf = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, surf);
    xdg_surface_add_listener(xs, &xs_lst, NULL);
    struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tl, &tl_lst, NULL);
    xdg_toplevel_set_title(tl, title);
    xdg_toplevel_set_app_id(tl, app_id);
    wl_surface_commit(surf);

    int wl_fd = wl_display_get_fd(dpy);
    for (;;) {
        wl_display_flush(dpy);
        struct pollfd pfds[2] = {
            { .fd = wl_fd, .events = POLLIN },
            { .fd = pty_fd, .events = POLLIN },
        };
        int nfds = (pty_fd >= 0) ? 2 : 1;
        int timeout = -1;
        if (rep_key >= 0) { long w = rep_next - mono_ms(); timeout = w > 0 ? (int)w : 0; }
        if (poll(pfds, nfds, timeout) < 0) { if (errno == EINTR) continue; break; }
        if (rep_key >= 0 && mono_ms() >= rep_next) {
            keymap_evdev_key((uint16_t)rep_key, 2, term_app_cursor());
            rep_next = mono_ms() + 40;
        }
        if (pfds[0].revents & POLLIN) {
            if (wl_display_dispatch(dpy) < 0) break;
        }
        if (nfds == 2 && (pfds[1].revents & (POLLIN | POLLHUP))) {
            uint8_t buf[4096];
            ssize_t n;
            while ((n = read(pty_fd, buf, sizeof buf)) > 0) term_input(buf, (size_t)n);
            term_render();
            present();
            if (waitpid(child_pid, NULL, WNOHANG) > 0) { wlog("child_exit", "", child_pid, 0); break; }
        }
    }
    if (child_pid > 0) waitpid(child_pid, NULL, WNOHANG);
    if (pty_fd >= 0) close(pty_fd);
    wl_display_disconnect(dpy);
    return 0;
}
