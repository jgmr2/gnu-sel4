/*
 * gfx: software drawing on 32-bit ARGB pixels for the desktop (compositor and its programs):
 * rectangles, gradients, UTF-8 text in the Spleen 8x16 font, and small 16x16 icons.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef DESKTOP_GFX_H
#define DESKTOP_GFX_H

#include <stdint.h>

#define GFX_FONT_W 8
#define GFX_FONT_H 16

struct canvas {
    uint32_t *px;
    int w, h, stride;           /* stride in pixels */
    int cx0, cy0, cx1, cy1;     /* clip rectangle: [cx0, cx1) x [cy0, cy1) */
};

enum gfx_icon {
    ICON_LOGO, ICON_FOLDER, ICON_FILE, ICON_TERMINAL, ICON_GEAR, ICON_POWER, ICON_LOGOUT,
    ICON_REBOOT, ICON_HOME, ICON_UP, ICON_BACK, ICON_TILES, ICON_WINDOWS, ICON_EDIT, ICON_CHART,
    ICON_INFO, ICON_NEWFOLDER, ICON_TRASH, ICON_DRIVE, ICON_COUNT
};

void gfx_init(struct canvas *c, uint32_t *px, int w, int h, int stride);
void gfx_clip(struct canvas *c, int x, int y, int w, int h);   /* intersected with the canvas */
void gfx_noclip(struct canvas *c);

void gfx_fill(struct canvas *c, int x, int y, int w, int h, uint32_t col);
void gfx_frame(struct canvas *c, int x, int y, int w, int h, uint32_t col);     /* 1 px outline */
void gfx_vgrad(struct canvas *c, int x, int y, int w, int h, uint32_t top, uint32_t bottom);
void gfx_shade(struct canvas *c, int x, int y, int w, int h, int alpha);       /* darken, 0-255 */
uint32_t gfx_mix(uint32_t a, uint32_t b, int t);                                /* t: 0 = a, 255 = b */

int  gfx_text_w(const char *s);                                   /* pixels (8 per character) */
int  gfx_text(struct canvas *c, int x, int y, const char *s, uint32_t col);    /* -> width drawn */
void gfx_text_fit(struct canvas *c, int x, int y, int maxw, const char *s, uint32_t col); /* "..." */
void gfx_text_big(struct canvas *c, int x, int y, const char *s, uint32_t col, int scale);
void gfx_icon(struct canvas *c, int x, int y, enum gfx_icon icon, uint32_t col, uint32_t accent);

#endif
