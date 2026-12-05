/*
 * The desktop's terminal on the browser port: wlterm's parts (console/term.c, the keyboard's
 * bytes from keymap.c, a pty and a child process) as a window of the compositor's own
 * process. The shell is a child of fork, which the page makes with asyncify; the window's
 * pixels are drawn here and copied into the window's canvas.
 *   /bin/wlterm [-t TITLE] [-e PROGRAM ARGS...]   (default: /bin/sh)
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include "ui.h"
#include "term.h"
#include "font_spleen.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

void embed_hooks(void (*poll_fn)(void), void (*close_fn)(void));    /* embed.c */

static uint32_t *tpx;                    /* the window as the terminal drew it */
static int tw, th, cols = 80, rows = 24;
static int pty_fd = -1;
static pid_t child = -1;
static char *run_argv[16], run_buf[512];
static char title[64] = "Terminal";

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
    if (!tpx || col < 0 || row < 0 || col >= cols || row >= rows) return;
    if ((attrs & ATTR_REVERSE) ^ ((attrs & ATTR_CURSOR) ? ATTR_REVERSE : 0)) { uint32_t t = fg; fg = bg; bg = t; }
    uint32_t f = 0xff000000U | (fg & 0xffffffU), b = 0xff000000U | (bg & 0xffffffU);
    const uint8_t *g = glyph(ch);
    uint32_t *dst = tpx + (size_t)row * FONT_H * tw + (size_t)col * FONT_W;
    for (int y = 0; y < FONT_H; y++, dst += tw) {
        uint8_t bits = g[y];
        if ((attrs & ATTR_UNDERLINE) && y == FONT_H - 1) bits = 0xff;
        for (int x = 0; x < FONT_W; x++) dst[x] = (bits & (0x80 >> x)) ? f : b;
    }
}

void term_reply(const char *s, size_t n) { if (pty_fd >= 0 && n) (void)write(pty_fd, s, n); }

static int start_shell(void)
{
    pty_fd = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    if (pty_fd < 0 || grantpt(pty_fd) < 0 || unlockpt(pty_fd) < 0) return -1;
    static char slave[64];
    char *sn = ptsname(pty_fd);
    if (!sn) return -1;
    snprintf(slave, sizeof slave, "%s", sn);
    child = fork();
    if (child < 0) return -1;
    if (child == 0) {                       /* a copy of the desktop's process, until it execs */
        setsid();
        int s = open(slave, O_RDWR);
        if (s < 0) _exit(127);
        ioctl(s, TIOCSCTTY, 0);
        dup2(s, 0); dup2(s, 1); dup2(s, 2);
        if (s > 2) close(s);
        setenv("TERM", "xterm-256color", 1);
        setenv("HOME", "/home/x", 1); setenv("USER", "x", 1); setenv("LOGNAME", "x", 1);
        setenv("PATH", "/bin:/sbin:/usr/bin", 1);
        chdir("/home/x");
        if (run_argv[0]) execvp(run_argv[0], run_argv);
        else execl("/bin/sh", "-sh", (char *)0);
        _exit(127);
    }
    fcntl(pty_fd, F_SETFL, fcntl(pty_fd, F_GETFL) | O_NONBLOCK);
    return 0;
}

static void size_to(int w, int h)
{
    if (w == tw && h == th) return;
    free(tpx);
    tw = w; th = h;
    tpx = malloc((size_t)w * h * 4);
    for (size_t i = 0; i < (size_t)w * h; i++) tpx[i] = 0xff141414U;      /* term.c's background */
    cols = w / FONT_W > TERM_MAX_COLS ? TERM_MAX_COLS : w / FONT_W;
    rows = h / FONT_H > TERM_MAX_ROWS ? TERM_MAX_ROWS : h / FONT_H;
    term_init(cols, rows);
    if (pty_fd >= 0) {
        struct winsize ws = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols };
        ioctl(pty_fd, TIOCSWINSZ, &ws);
    }
    term_render();
}

static void draw(struct canvas *c)
{
    size_to(c->w, c->h);
    for (int y = 0; y < c->h; y++) memcpy(c->px + (size_t)y * c->stride, tpx + (size_t)y * tw, (size_t)c->w * 4);
}

/* What the shell wrote, every frame; the window closes when it ends */
static void pump(void)
{
    if (pty_fd < 0) return;
    uint8_t buf[4096];
    ssize_t n;
    int got = 0;
    while ((n = read(pty_fd, buf, sizeof buf)) > 0) { term_input(buf, (size_t)n); got = 1; }
    if (got) { term_render(); ui_redraw(); }
    if (child > 0 && waitpid(child, NULL, WNOHANG) > 0) { child = -1; ui_quit(); }
}

static void text(const char *s)
{
    (void)s;                                /* never: the bytes come through term_text */
}

void embed_term_bytes(const char *s, size_t n)     /* the keyboard's bytes (embed.c) */
{
    if (pty_fd >= 0 && n) (void)write(pty_fd, s, n);
}

static void closed(void)
{
    if (child > 0) { kill(child, SIGHUP); waitpid(child, NULL, WNOHANG); child = -1; }
    if (pty_fd >= 0) { close(pty_fd); pty_fd = -1; }
}

int webterm_main(int argc, char **argv)
{
    int n = 0;
    char *p = run_buf;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-t") && i + 1 < argc) snprintf(title, sizeof title, "%s", argv[++i]);
        else if (!strcmp(argv[i], "-a") && i + 1 < argc) i++;
        else if (!strcmp(argv[i], "-e") && i + 1 < argc) {
            for (i++; i < argc && n < 15; i++) {
                size_t l = strlen(argv[i]) + 1;
                if (p + l > run_buf + sizeof run_buf) break;
                memcpy(p, argv[i], l);
                run_argv[n++] = p;
                p += l;
            }
            break;
        }
    }
    run_argv[n] = NULL;
    struct ui_app a = { .title = title, .app_id = "wlterm", .w = 800, .h = 480, .draw = draw, .text = text };
    int r = ui_run(&a);
    if (pty_fd < 0) {
        size_to(800, 480);
        if (start_shell() < 0) fprintf(stderr, "terminal: cannot start the shell\n");
        embed_hooks(pump, closed);
    }
    return r;
}
