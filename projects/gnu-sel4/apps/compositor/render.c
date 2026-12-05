/*
 * Drawing the screen: wallpaper (drawn once per theme), windows in stacking order with their
 * title bars, the shell (taskbar and menus) and the pointer, then FBIOPAN_DISPLAY.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "compositor.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

struct fb_var {
    uint32_t xres, yres, xv, yv, xo, yo, bpp, gray;
    uint32_t red[3], green[3], blue[3], transp[3];
    uint32_t rest[20];
};
struct fb_fix {
    char id[16];
    uint64_t smem_start;
    uint32_t smem_len, type, aux, visual;
    uint16_t xp, yp, yw;
    uint32_t line_length;
    uint64_t mmio_start;
    uint32_t mmio_len, accel;
    uint16_t cap, res[2];
};

int render_init(struct comp *c)
{
    c->fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (c->fb_fd < 0) { perror("open /dev/fb0"); return -1; }
    struct fb_var v = {0};
    struct fb_fix fx = {0};
    if (ioctl(c->fb_fd, 0x4600, &v) < 0 || ioctl(c->fb_fd, 0x4602, &fx) < 0) {
        perror("fb ioctl");
        return -1;
    }
    c->fb_w = (int)v.xres;
    c->fb_h = (int)v.yres;
    c->fb_stride = fx.line_length ? (int)fx.line_length / 4 : (int)v.xres;
    c->fb_bytes = (size_t)c->fb_stride * c->fb_h * 4;
#ifdef WEBDESK
    c->fb = malloc(c->fb_bytes);                 /* drawn aside, written to /dev/fb0 whole: no mmap */
    if (!c->fb) return -1;
#else
    c->fb = mmap(NULL, c->fb_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, c->fb_fd, 0);
    if (c->fb == MAP_FAILED) { perror("mmap /dev/fb0"); c->fb = NULL; return -1; }
#endif
    c->wall = malloc(c->fb_bytes);
    if (!c->wall) return -1;
    gfx_init(&c->scr, c->fb, c->fb_w, c->fb_h, c->fb_stride);
    c->ptr_x = c->fb_w / 2;
    c->ptr_y = c->fb_h / 2;
    render_wallpaper(c);
    return 0;
}

void render_cleanup(struct comp *c)
{
    if (c->fb) {
        memset(c->fb, 0, c->fb_bytes);
        struct fb_var v = {0};
        ioctl(c->fb_fd, 0x4606 /* FBIOPAN_DISPLAY */, &v);
#ifdef WEBDESK
        free(c->fb);
#else
        munmap(c->fb, c->fb_bytes);
#endif
    }
    free(c->wall);
    if (c->fb_fd >= 0) close(c->fb_fd);
}

/* The wallpaper: the theme's gradient with a soft light from the upper left and the name */
void render_wallpaper(struct comp *c)
{
    struct canvas w;
    gfx_init(&w, c->wall, c->fb_w, c->fb_h, c->fb_stride);
    gfx_vgrad(&w, 0, 0, c->fb_w, c->fb_h, c->th.wall_top, c->th.wall_bottom);
    int cx = c->fb_w / 4, cy = c->fb_h / 4, rad = c->fb_w / 2;
    for (int y = 0; y < c->fb_h; y += 1) {
        uint32_t *row = c->wall + (size_t)y * c->fb_stride;
        for (int x = 0; x < c->fb_w; x++) {
            int dx = x - cx, dy = y - cy;
            int d2 = (dx * dx + dy * dy) / (rad > 0 ? rad : 1);
            if (d2 < rad) row[x] = gfx_mix(row[x], 0xffffffffU, 40 * (rad - d2) / rad);
        }
    }
    const char *name = "GNU/seL4";
    int scale = 4, tw = gfx_text_w(name) * scale;
    gfx_text_big(&w, (c->fb_w - tw) / 2 + 3, (c->fb_h - TASKBAR_H) / 2 - 40 + 3, name, gfx_mix(c->th.wall_bottom, 0xff000000U, 60), scale);
    gfx_text_big(&w, (c->fb_w - tw) / 2, (c->fb_h - TASKBAR_H) / 2 - 40, name, gfx_mix(c->th.wall_top, 0xffffffffU, 150), scale);
    c->dirty = true;
}

static void blit_client(struct comp *c, struct comp_window *w)
{
    int x, y, cw, ch;
    wm_client_rect(w, &x, &y, &cw, &ch);
    struct canvas cv = c->scr;
    gfx_clip(&cv, x, y, cw, ch);
#ifdef WEBDESK
    if (!w->surf || !w->surf->px) { gfx_fill(&cv, x, y, cw, ch, c->th.win_bg); return; }
    int bw = w->surf->w, bh = w->surf->h, bstride = bw;
    const uint32_t *src = w->surf->px;
#else
    struct wl_shm_buffer *shm = w->surf && w->surf->buf_res ? wl_shm_buffer_get(w->surf->buf_res) : NULL;
    if (!shm) { gfx_fill(&cv, x, y, cw, ch, c->th.win_bg); return; }
    wl_shm_buffer_begin_access(shm);
    int bw = wl_shm_buffer_get_width(shm), bh = wl_shm_buffer_get_height(shm);
    int bstride = wl_shm_buffer_get_stride(shm) / 4;
    const uint32_t *src = wl_shm_buffer_get_data(shm);
#endif
    /* a buffer smaller than the window (while resizing): the rest in the window colour */
    if (bw < cw) gfx_fill(&cv, x + bw, y, cw - bw, ch, c->th.win_bg);
    if (bh < ch) gfx_fill(&cv, x, y + bh, cw, ch - bh, c->th.win_bg);
    int x0 = cv.cx0 > x ? cv.cx0 : x, x1 = cv.cx1 < x + bw ? cv.cx1 : x + bw;
    int y0 = cv.cy0 > y ? cv.cy0 : y, y1 = cv.cy1 < y + bh ? cv.cy1 : y + bh;
    for (int r = y0; r < y1; r++)
        if (x1 > x0)
            memcpy(c->fb + (size_t)r * c->fb_stride + x0, src + (size_t)(r - y) * bstride + (x0 - x),
                   (size_t)(x1 - x0) * 4);
#ifndef WEBDESK
    wl_shm_buffer_end_access(shm);
#endif
}

/* the three Windows-style buttons: minimize, maximize (or restore), close */
static void title_buttons(struct comp *c, int i, struct comp_window *w, uint32_t fg)
{
    struct canvas *s = &c->scr;
    int bx = w->x + w->w - 138, by = w->y + 1, bh = TITLE_H - 1;
    for (int k = 0; k < 3; k++) {
        int hit = k == 0 ? HIT_MIN : k == 1 ? HIT_MAX : HIT_CLOSE;
        int x = bx + k * 46;
        if (c->hover_win == i && c->hover_hit == hit)
            gfx_fill(s, x, by, 46, bh, k == 2 ? c->th.danger : gfx_mix(c->th.title_active, c->th.dark ? 0xffffffffU : 0xff000000U, 40));
        uint32_t col = c->hover_win == i && c->hover_hit == hit && k == 2 ? 0xffffffffU : fg;
        int mx = x + 18, my = by + bh / 2 - 5;
        if (k == 0) gfx_fill(s, mx, my + 5, 10, 1, col);
        else if (k == 1 && !w->maximized) gfx_frame(s, mx, my, 10, 10, col);
        else if (k == 1) {
            gfx_frame(s, mx, my + 2, 8, 8, col);
            gfx_fill(s, mx + 2, my, 8, 1, col);
            gfx_fill(s, mx + 9, my, 1, 8, col);
        } else
            for (int d = 0; d < 10; d++) {
                gfx_fill(s, mx + d, my + d, 1, 1, col);
                gfx_fill(s, mx + 9 - d, my + d, 1, 1, col);
            }
    }
}

static void draw_window(struct comp *c, int i)
{
    struct comp_window *w = &c->wins[i];
    struct canvas *s = &c->scr;
    bool active = i == c->focus;
    if (!wm_tiled(c, w) && !w->maximized) {                 /* a little shadow */
        gfx_shade(s, w->x + 4, w->y + w->h, w->w, 4, 70);
        gfx_shade(s, w->x + w->w, w->y + 4, 4, w->h - 4, 70);
    }
    uint32_t border = active ? c->th.accent_col : c->th.win_border;
    gfx_frame(s, w->x, w->y, w->w, w->h, border);
    uint32_t tbg = active ? c->th.title_active : c->th.title_inactive;
    uint32_t tfg = active ? c->th.title_text : c->th.title_text_inactive;
    gfx_fill(s, w->x + 1, w->y + 1, w->w - 2, TITLE_H - 1, tbg);
    gfx_icon(s, w->x + 8, w->y + 7, wm_icon(w), tfg, c->th.accent_col);
    gfx_text_fit(s, w->x + 32, w->y + 7, w->w - 32 - 146, w->title[0] ? w->title : "Ventana", tfg);
    title_buttons(c, i, w, tfg);
    blit_client(c, w);
}

static void draw_cursor(struct comp *c)
{
    static const char *const cur[19] = {
        "X", "XX", "X.X", "X..X", "X...X", "X....X", "X.....X", "X......X", "X.......X",
        "X........X", "X.........X", "X......XXXXX", "X...X..X", "X..XX..X", "X.X  X..X",
        "XX   X..X", "X     X..X", "      X..X", "       XX",
    };
    for (int r = 0; r < 19; r++)
        for (int k = 0; cur[r][k]; k++) {
            int x = c->ptr_x + k, y = c->ptr_y + r;
            if (x >= c->fb_w || y >= c->fb_h || cur[r][k] == ' ') continue;
            c->fb[(size_t)y * c->fb_stride + x] = cur[r][k] == 'X' ? 0xff000000U : 0xffffffffU;
        }
}

void render_frame(struct comp *c)
{
    if (!c->dirty || !c->fb) return;
    memcpy(c->fb, c->wall, c->fb_bytes);
    /* tiled windows first, the free ones over them */
    for (int pass = 0; pass < 2; pass++)
        for (int j = 0; j < c->nz; j++) {
            struct comp_window *w = &c->wins[c->z[j]];
            if (!w->used || !w->mapped || w->minimized || wm_tiled(c, w) != (pass == 0)) continue;
            draw_window(c, c->z[j]);
        }
    shell_draw(c);
    draw_cursor(c);
#ifdef WEBDESK
    {   /* the page's screen is the file: the rows that changed since the last frame (what is
         * written costs: it goes through the server in pieces of its buffer's size) */
        static uint32_t *prev;
        size_t row = (size_t)c->fb_stride * 4;
        if (!prev) prev = calloc(1, c->fb_bytes);
        int y0 = -1, y1 = -1;
        for (int y = 0; prev && y < c->fb_h; y++)
            if (memcmp(c->fb + (size_t)y * c->fb_stride, prev + (size_t)y * c->fb_stride, row)) {
                if (y0 < 0) y0 = y;
                y1 = y;
            }
        if (y0 >= 0) {
            size_t off = (size_t)y0 * row, end = (size_t)(y1 + 1) * row;
            memcpy((char *)prev + off, (char *)c->fb + off, end - off);
            for (size_t left = end - off; left > 0;) {
                ssize_t n = pwrite(c->fb_fd, (char *)c->fb + off, left > 0x80000 ? 0x80000 : left, (off_t)off);
                if (n <= 0) break;
                off += (size_t)n; left -= (size_t)n;
            }
            struct fb_var v = {0};
            ioctl(c->fb_fd, 0x4606 /* FBIOPAN_DISPLAY */, &v);
        }
    }
#else
    struct fb_var v = {0};
    ioctl(c->fb_fd, 0x4606 /* FBIOPAN_DISPLAY */, &v);
#endif
    c->dirty = false;
}
