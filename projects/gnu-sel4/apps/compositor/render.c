/*
 * Framebuffer renderer, i3-style tiling + floating layout, Spleen text, and cursor.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "compositor.h"
#include "font_spleen.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xdg-shell-server-protocol.h>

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

static void fill_rect(struct comp *c, int x, int y, int w, int h, uint32_t col)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int)c->fb_w) w = (int)c->fb_w - x;
    if (y + h > (int)c->fb_h) h = (int)c->fb_h - y;
    for (int r = 0; r < h; r++) {
        uint32_t *dst = c->fb + (size_t)(y + r) * c->fb_stride + x;
        for (int i = 0; i < w; i++) dst[i] = col;
    }
}

static const uint8_t *glyph(uint32_t ch)
{
    int lo = 0, hi = FONT_N - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (font_cp[mid] == ch) return font_bits[mid];
        if (font_cp[mid] < ch) lo = mid + 1; else hi = mid - 1;
    }
    return font_bits[0];
}

static void draw_text(struct comp *c, int x, int y, const char *s, uint32_t fg)
{
    for (; *s; s++, x += FONT_W) {
        if (x + FONT_W > (int)c->fb_w) break;
        const uint8_t *g = glyph((uint8_t)*s);
        for (int r = 0; r < FONT_H && y + r < (int)c->fb_h; r++) {
            if (y + r < 0) continue;
            uint32_t *dst = c->fb + (size_t)(y + r) * c->fb_stride + x;
            uint8_t bits = g[r];
            for (int col = 0; col < FONT_W && x + col < (int)c->fb_w; col++)
                if (bits & (0x80 >> col)) dst[col] = fg;
        }
    }
}

static void draw_cursor(struct comp *c, int cx, int cy)
{
    static const char *const cur[12] = {
        "X...........",
        "XX..........",
        "X.X.........",
        "X..X........",
        "X...X.......",
        "X....X......",
        "X.....X.....",
        "X......X....",
        "X...XXXX....",
        "X..X........",
        "X.X.........",
        "XX..........",
    };
    for (int r = 0; r < 12; r++) {
        int py = cy + r;
        if (py < 0 || py >= (int)c->fb_h) continue;
        for (int col = 0; col < 12; col++) {
            int px = cx + col;
            if (px < 0 || px >= (int)c->fb_w) continue;
            if (cur[r][col] == 'X') c->fb[(size_t)py * c->fb_stride + px] = 0xffffffffU;
            else if (cur[r][col] == '.' && col > 0 && cur[r][col - 1] == 'X')
                c->fb[(size_t)py * c->fb_stride + px] = 0xff000000U;
        }
    }
}

int render_init(struct comp *c)
{
    c->fb_fd = open("/dev/fb0", O_RDWR);
    if (c->fb_fd < 0) { perror("open /dev/fb0"); return -1; }
    struct fb_var v = {0};
    struct fb_fix fx = {0};
    if (ioctl(c->fb_fd, 0x4600, &v) < 0 || ioctl(c->fb_fd, 0x4602, &fx) < 0) {
        perror("fb ioctl");
        return -1;
    }
    c->fb_w = v.xres;
    c->fb_h = v.yres;
    c->fb_stride = fx.line_length ? fx.line_length / 4 : v.xres;
    c->fb_bytes = (size_t)c->fb_stride * c->fb_h * 4;
    c->fb = mmap(NULL, c->fb_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, c->fb_fd, 0);
    if (c->fb == MAP_FAILED) { perror("mmap /dev/fb0"); c->fb = NULL; return -1; }
    c->ptr_x = (int)c->fb_w / 2;
    c->ptr_y = (int)c->fb_h / 2;
    c->dirty = true;
    return 0;
}

void render_cleanup(struct comp *c)
{
    if (c->fb && c->fb != MAP_FAILED) {
        fill_rect(c, 0, 0, (int)c->fb_w, (int)c->fb_h, 0xff000000U);
        struct fb_var v = {0};
        ioctl(c->fb_fd, 0x4606 /* FBIOPAN_DISPLAY */, &v);
        munmap(c->fb, c->fb_bytes);
    }
    if (c->fb_fd >= 0) close(c->fb_fd);
}

void render_layout(struct comp *c)
{
    int tiled[MAX_WINDOWS], nt = 0;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (c->wins[i].used && c->wins[i].mapped && !c->wins[i].floating) tiled[nt++] = i;
    if (nt == 0) return;

    int area_x = GAP_PX, area_y = TOPBAR_H + GAP_PX;
    int area_w = (int)c->fb_w - 2 * GAP_PX;
    int area_h = (int)c->fb_h - TOPBAR_H - 2 * GAP_PX;
    int cols = (nt == 1) ? 1 : 2;
    int rows = (nt + cols - 1) / cols;
    int cw = (area_w - (cols - 1) * GAP_PX) / cols;
    int ch = (area_h - (rows - 1) * GAP_PX) / rows;

    for (int k = 0; k < nt; k++) {
        struct comp_window *w = &c->wins[tiled[k]];
        int col = k % cols, row = k / cols;
        w->x = area_x + col * (cw + GAP_PX);
        w->y = area_y + row * (ch + GAP_PX);
        w->w = cw;
        w->h = ch;
        if (w->toplevel && w->xdg_surf) {
            struct wl_array states;
            wl_array_init(&states);
            uint32_t *st = wl_array_add(&states, sizeof *st);
            if (st) *st = XDG_TOPLEVEL_STATE_TILED_LEFT;
            xdg_toplevel_send_configure(w->toplevel, w->w - 2, w->h - TITLEBAR_H - 2, &states);
            wl_array_release(&states);
            w->cfg_serial = wl_display_next_serial(c->dpy);
            xdg_surface_send_configure(w->xdg_surf, w->cfg_serial);
        }
    }
    c->dirty = true;
}

static void blit_surface(struct comp *c, struct comp_window *w)
{
    if (!w->surf || !w->surf->buf_res) return;
    struct wl_shm_buffer *shm = wl_shm_buffer_get(w->surf->buf_res);
    if (!shm) return;
    wl_shm_buffer_begin_access(shm);
    int bw = wl_shm_buffer_get_width(shm);
    int bh = wl_shm_buffer_get_height(shm);
    int bstride = wl_shm_buffer_get_stride(shm) / 4;
    const uint32_t *src = wl_shm_buffer_get_data(shm);
    int cx = w->x + 1, cy = w->y + TITLEBAR_H;
    int cw = w->w - 2, ch = w->h - TITLEBAR_H - 1;
    int dw = bw < cw ? bw : cw;
    int dh = bh < ch ? bh : ch;
    for (int r = 0; r < dh; r++) {
        if (cy + r < 0 || cy + r >= (int)c->fb_h) continue;
        uint32_t *dst = c->fb + (size_t)(cy + r) * c->fb_stride + cx;
        const uint32_t *srow = src + (size_t)r * bstride;
        for (int col = 0; col < dw; col++)
            if (cx + col >= 0 && cx + col < (int)c->fb_w) dst[col] = srow[col];
    }
    wl_shm_buffer_end_access(shm);
}

void render_frame(struct comp *c)
{
    if (!c->dirty || !c->fb) return;
    fill_rect(c, 0, TOPBAR_H, (int)c->fb_w, (int)c->fb_h - TOPBAR_H, 0xff1e2430U);
    fill_rect(c, 0, 0, (int)c->fb_w, TOPBAR_H, 0xff141820U);

    int nwin = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) if (c->wins[i].used && c->wins[i].mapped) nwin++;
    char bar[96];
    snprintf(bar, sizeof bar, "GNU/seL4 Wayland  |  win: %d  |  Alt+Enter: term  Alt+W: close  Alt+F: float  Alt+Q: quit", nwin);
    draw_text(c, 8, 3, bar, 0xffd8dee9U);

    /* Tiled first, then floating */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < MAX_WINDOWS; i++) {
            struct comp_window *w = &c->wins[i];
            if (!w->used || !w->mapped || (w->floating ? 1 : 0) != pass) continue;
            uint32_t border = (i == c->focus_idx) ? 0xff5294e2U : 0xff3b4252U;
            fill_rect(c, w->x, w->y, w->w, w->h, border);
            fill_rect(c, w->x + 1, w->y + TITLEBAR_H, w->w - 2, w->h - TITLEBAR_H - 1, 0xff2e3440U);
            draw_text(c, w->x + 6, w->y + 2, w->title[0] ? w->title : "wayland", 0xffeceff4U);
            draw_text(c, w->x + w->w - 16, w->y + 2, "x", 0xffbf616aU);
            blit_surface(c, w);
        }
    }
    draw_cursor(c, c->ptr_x, c->ptr_y);
    struct fb_var v = {0};
    ioctl(c->fb_fd, 0x4606 /* FBIOPAN_DISPLAY */, &v);
    c->dirty = false;
}
