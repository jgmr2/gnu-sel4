/*
 * fbtest: the browser port's display check (TODO item 24): a gradient on /dev/fb0, then a square
 * that follows the mouse and changes colour with keys, from /dev/input/event0 (keyboard) and
 * event1 (mouse). Ctrl+C or q ends it.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/ioctl.h>

#define W 1280
#define H 800
struct ev { uint64_t s, us; uint16_t type, code; int32_t value; };
static uint32_t shot[W * H];

static void present(int fb)
{
    const char *p = (const char *)shot;
    size_t off = 0;
    for (size_t left = sizeof shot; left;) {
        ssize_t n = pwrite(fb, p, left > 0x80000 ? 0x80000 : left, off);
        if (n <= 0) break;
        p += n; left -= n; off += n;
    }
    unsigned char var[160];
    ioctl(fb, 0x4606, var);                                   /* the frame is complete */
}

int main(void)
{
    int fb = open("/dev/fb0", O_RDWR), kb = open("/dev/input/event0", O_RDONLY | O_NONBLOCK),
        ms = open("/dev/input/event1", O_RDONLY | O_NONBLOCK);
    if (fb < 0 || kb < 0 || ms < 0) { puts("fbtest: no display (open ?text off)"); return 1; }
    uint32_t colour = 0xffe0a030;
    int mx = W / 2, my = H / 2;
    for (;;) {
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) shot[y * W + x] = 0xff000000 | (x * 255 / W) << 16 | (y * 255 / H) << 8 | 0x60;
        for (int y = my - 24; y < my + 24; y++)
            for (int x = mx - 24; x < mx + 24; x++)
                if (x >= 0 && x < W && y >= 0 && y < H) shot[y * W + x] = colour;
        present(fb);
        struct pollfd pf[2] = { { kb, POLLIN, 0 }, { ms, POLLIN, 0 } };
        poll(pf, 2, 1000);
        struct ev e;
        while (read(kb, &e, sizeof e) == sizeof e)
            if (e.type == 1 && e.value == 1) {
                if (e.code == 16) return 0;                       /* q */
                colour = 0xff000000 | (uint32_t)(e.code * 2654435761u) >> 8;
            }
        while (read(ms, &e, sizeof e) == sizeof e) {
            if (e.type == 3 && e.code == 0) mx = e.value * W / 32768;
            if (e.type == 3 && e.code == 1) my = e.value * H / 32768;
            if (e.type == 1 && e.code == 0x110 && e.value == 1) colour ^= 0x00ffffff;
        }
    }
}
