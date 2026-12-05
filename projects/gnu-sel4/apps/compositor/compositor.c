/*
 * Wayland compositor main loop: single epoll over wl_display, /dev/input/event0..1,
 * and 60 Hz timerfd.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include "compositor.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct linux_ev {
    uint64_t tv_sec, tv_usec;
    uint16_t type, code;
    int32_t value;
};

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000ULL + ts.tv_nsec / 1000000ULL);
}

static void cycle_focus(struct comp *c)
{
    for (int step = 1; step <= MAX_WINDOWS; step++) {
        int idx = (c->focus_idx + step) % MAX_WINDOWS;
        if (c->wins[idx].used && c->wins[idx].mapped) {
            c->focus_idx = idx;
            c->dirty = true;
            return;
        }
    }
}

static void handle_kbd(struct comp *c)
{
    static int alt_down;
    struct linux_ev ev;
    while (read(c->kbd_fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
        if (ev.type != 1 /* EV_KEY */) continue;
        if (ev.code == 56 /* KEY_LEFTALT */ || ev.code == 100 /* KEY_RIGHTALT */)
            alt_down = ev.value != 0;
        if (alt_down && ev.value == 1) {
            if (ev.code == 16 /* Q */ || ev.code == 1 /* ESC */) { c->running = false; return; }
            if (ev.code == 28 /* ENTER */) {
                if (fork() == 0) { execl("/bin/wlterm", "wlterm", (char *)0); _exit(127); }
                continue;
            }
            if (ev.code == 15 /* TAB */) { cycle_focus(c); continue; }
            if (ev.code == 33 /* F */ && c->focus_idx >= 0 && c->wins[c->focus_idx].used) {
                c->wins[c->focus_idx].floating = !c->wins[c->focus_idx].floating;
                render_layout(c);
                continue;
            }
            if (ev.code == 17 /* W */ && c->focus_idx >= 0 && c->wins[c->focus_idx].toplevel) {
                xdg_toplevel_send_close(c->wins[c->focus_idx].toplevel);
                continue;
            }
        }
        proto_send_key(c, ev.code, (uint32_t)(ev.value ? 1 : 0), now_ms());
    }
}

static void handle_mouse(struct comp *c)
{
    static int drag_idx = -1, drag_ox, drag_oy;
    struct linux_ev ev;
    uint32_t btn = 0, bstate = 0;
    while (read(c->mouse_fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
        if (ev.type == 2 /* EV_REL */) {
            if (ev.code == 0) c->ptr_x += ev.value;
            else if (ev.code == 1) c->ptr_y += ev.value;
        } else if (ev.type == 3 /* EV_ABS */) {
            if (ev.code == 0) c->ptr_x = (int)((int64_t)ev.value * c->fb_w / 32768);
            else if (ev.code == 1) c->ptr_y = (int)((int64_t)ev.value * c->fb_h / 32768);
        } else if (ev.type == 1 /* EV_KEY */) {
            btn = ev.code;
            bstate = ev.value ? 1 : 0;
            if (!bstate && btn == 0x110 /* BTN_LEFT */) drag_idx = -1;
            if (bstate && btn == 0x110) {
                for (int i = 0; i < MAX_WINDOWS; i++) {
                    struct comp_window *w = &c->wins[i];
                    if (w->used && w->mapped && c->ptr_x >= w->x && c->ptr_x < w->x + w->w &&
                        c->ptr_y >= w->y && c->ptr_y < w->y + w->h) {
                        c->focus_idx = i;
                        if (c->ptr_y < w->y + TITLEBAR_H) {
                            if (c->ptr_x >= w->x + w->w - 22 && w->toplevel) {
                                xdg_toplevel_send_close(w->toplevel);
                            } else {
                                if (!w->floating) { w->floating = true; render_layout(c); }
                                drag_idx = i;
                                drag_ox = c->ptr_x - w->x;
                                drag_oy = c->ptr_y - w->y;
                            }
                        }
                        break;
                    }
                }
            }
        }
        if (c->ptr_x < 0) c->ptr_x = 0;
        if (c->ptr_y < 0) c->ptr_y = 0;
        if (c->ptr_x >= (int)c->fb_w) c->ptr_x = (int)c->fb_w - 1;
        if (c->ptr_y >= (int)c->fb_h) c->ptr_y = (int)c->fb_h - 1;
        if (drag_idx >= 0 && c->wins[drag_idx].used) {
            c->wins[drag_idx].x = c->ptr_x - drag_ox;
            c->wins[drag_idx].y = c->ptr_y - drag_oy;
            if (c->wins[drag_idx].y < TOPBAR_H) c->wins[drag_idx].y = TOPBAR_H;
        }
        c->dirty = true;
        if (ev.type == 0 /* EV_SYN */) {
            proto_send_pointer(c, c->ptr_x, c->ptr_y, btn, bstate, now_ms());
            btn = 0;
        }
    }
}

static void ep_add(int ep, int fd)
{
    if (fd < 0) return;
    struct epoll_event ev = { .events = EPOLLIN, .data.fd = fd };
    epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);
}

int main(int argc, char **argv)
{
    struct comp c = { .fb_fd = -1, .kbd_fd = -1, .mouse_fd = -1, .timer_fd = -1, .xkb_fd = -1, .focus_idx = -1, .running = true };
    setenv("XDG_RUNTIME_DIR", "/tmp", 1);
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
    struct itimerspec its = {
        .it_interval = { .tv_sec = 0, .tv_nsec = 16666667L },
        .it_value    = { .tv_sec = 0, .tv_nsec = 16666667L },
    };
    timerfd_settime(c.timer_fd, 0, &its, NULL);

    struct wl_event_loop *loop = wl_display_get_event_loop(c.dpy);
    int wl_fd = wl_event_loop_get_fd(loop);
    c.ep_fd = epoll_create1(EPOLL_CLOEXEC);
    ep_add(c.ep_fd, wl_fd);
    ep_add(c.ep_fd, c.kbd_fd);
    ep_add(c.ep_fd, c.mouse_fd);
    ep_add(c.ep_fd, c.timer_fd);

    pid_t demo_pid = -1;
    if (argc > 1 && !strcmp(argv[1], "--demo")) {
        demo_pid = fork();
        if (demo_pid == 0) { execl("/bin/wldemo", "wldemo", (char *)0); _exit(127); }
    } else if (argc > 1 && !strcmp(argv[1], "--term")) {
        demo_pid = fork();
        if (demo_pid == 0) { execl("/bin/wlterm", "wlterm", (char *)0); _exit(127); }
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
                proto_send_frames(&c, now_ms());
                render_frame(&c);
            }
        }
    }

    if (demo_pid > 0) { kill(demo_pid, 15); waitpid(demo_pid, NULL, 0); }
    if (c.xkb_fd >= 0) close(c.xkb_fd);
    if (c.timer_fd >= 0) close(c.timer_fd);
    if (c.kbd_fd >= 0) close(c.kbd_fd);
    if (c.mouse_fd >= 0) close(c.mouse_fd);
    close(c.ep_fd);
    render_cleanup(&c);
    wl_display_destroy(c.dpy);
    return 0;
}
