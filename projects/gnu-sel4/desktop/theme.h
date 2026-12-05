/*
 * theme: the desktop's look, shared by the compositor and its programs. Stored as key=value
 * lines in $HOME/.config/gnu-sel4/desktop.conf (defaults: /etc/desktop.conf); the settings
 * program writes it and the others notice the change (theme_stamp).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef DESKTOP_THEME_H
#define DESKTOP_THEME_H

#include <stdint.h>

#define THEME_ACCENTS    6
#define THEME_WALLPAPERS 5
#define THEME_MAX_KB     8

struct theme {
    /* settings */
    int dark;                   /* 1: dark, 0: light */
    int accent;                 /* 0..THEME_ACCENTS-1 */
    int wallpaper;              /* 0..THEME_WALLPAPERS-1 */
    int tiling;                 /* default window mode: 1 tiling (i3 style), 0 floating */
    int gaps;                   /* tiling gaps in pixels */
    int kb[THEME_MAX_KB], nkb;  /* keyboard layouts (keymap.h LAYOUT_*), in order; Super+Space */
    /* colours derived from them (theme_apply) */
    uint32_t wall_top, wall_bottom;
    uint32_t panel, panel_hover, panel_active, panel_text, panel_muted;
    uint32_t win_bg, win_text, win_muted, win_border;
    uint32_t title_active, title_inactive, title_text, title_text_inactive;
    uint32_t accent_col, accent_text, sel_bg, sel_text, hover_bg;
    uint32_t input_bg, input_border, button_bg, button_text, danger;
};

void theme_defaults(struct theme *t);
void theme_apply(struct theme *t);                 /* colours from the settings */
void theme_load(struct theme *t);                  /* defaults, /etc/desktop.conf, the user's */
int  theme_save(const struct theme *t);            /* the user's file; 0 or -errno */
long theme_stamp(void);                            /* changes when the user's file changes */
const char *theme_accent_name(int i);
const char *theme_wallpaper_name(int i);
uint32_t theme_accent_color(int i);

#endif
