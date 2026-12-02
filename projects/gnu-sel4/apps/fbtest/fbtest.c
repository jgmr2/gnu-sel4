/*
 * fbtest: verifies Phase 0b (/dev/fb0, /dev/input/event0..1) and Phase 1b
 * (signalfd, /dev/shm, AF_UNIX SOCK_SEQPACKET, nested epoll in poll).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

struct fb_var_min { uint32_t xres, yres, xv, yv, xo, yo, bpp, gray, pad[32]; };
struct fb_fix_min { char id[16]; uint64_t smem_start; uint32_t smem_len, type, aux, visual; uint16_t xp, yp, yw; uint32_t line_length; uint64_t mmio_start; uint32_t mmio_len, accel; uint16_t cap, res[2]; };

int main(void)
{
    /* 1. /dev/fb0 ioctl + mmap + pan */
    int fb = open("/dev/fb0", O_RDWR);
    if (fb < 0) { perror("open /dev/fb0"); return 1; }
    struct fb_var_min v = {0};
    struct fb_fix_min fx = {0};
    if (ioctl(fb, 0x4600, &v) < 0 || ioctl(fb, 0x4602, &fx) < 0) { perror("fb ioctl"); return 1; }
    if (v.xres == 0 || v.yres == 0 || fx.smem_len == 0) { fprintf(stderr, "bad fb geometry\n"); return 1; }
    void *map = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0);
    if (map == MAP_FAILED) { perror("mmap /dev/fb0"); return 1; }
    *(volatile uint32_t *)map = 0x00112233U;
    ioctl(fb, 0x4606, &v);
    munmap(map, 4096);
    close(fb);

    /* 2. /dev/input/event0 & event1 */
    for (int i = 0; i < 2; i++) {
        char path[32], name[64] = {0};
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) { perror(path); return 1; }
        int ver = 0;
        if (ioctl(fd, 0x80044501, &ver) < 0 || ioctl(fd, 0x80404506, name) < 0) { perror("evdev ioctl"); return 1; }
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, 0) < 0) { perror("evdev poll"); return 1; }
        close(fd);
    }

    /* 3. /dev/shm */
    struct stat st;
    if (stat("/dev/shm", &st) != 0 || !S_ISDIR(st.st_mode)) { perror("stat /dev/shm"); return 1; }

    /* 4. AF_UNIX SOCK_SEQPACKET */
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) < 0) { perror("seqpacket"); return 1; }
    if (write(sv[0], "hi", 2) != 2) { perror("seqpacket write"); return 1; }
    char buf[8] = {0};
    if (read(sv[1], buf, sizeof buf) != 2 || strcmp(buf, "hi")) { fprintf(stderr, "seqpacket read\n"); return 1; }
    close(sv[0]); close(sv[1]);

    /* 5. signalfd + nested epoll in poll */
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR1);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    if (sfd < 0) { perror("signalfd"); return 1; }
    int ep = epoll_create1(EPOLL_CLOEXEC);
    if (ep < 0) { perror("epoll_create1"); return 1; }
    struct epoll_event ev = { .events = EPOLLIN, .data.fd = sfd };
    if (epoll_ctl(ep, EPOLL_CTL_ADD, sfd, &ev) < 0) { perror("epoll_ctl"); return 1; }
    kill(getpid(), SIGUSR1);
    struct pollfd pfd = { .fd = ep, .events = POLLIN };
    if (poll(&pfd, 1, 100) != 1 || !(pfd.revents & POLLIN)) { fprintf(stderr, "nested epoll poll failed\n"); return 1; }
    struct signalfd_siginfo si;
    if (read(sfd, &si, sizeof si) != sizeof si || si.ssi_signo != SIGUSR1) { fprintf(stderr, "signalfd read failed\n"); return 1; }
    close(ep);
    close(sfd);

    printf("fbtest: PASS (%ux%ux%u, evdev, /dev/shm, seqpacket, signalfd, nested epoll)\n",
           v.xres, v.yres, v.bpp);
    return 0;
}
