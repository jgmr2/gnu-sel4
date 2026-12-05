/*
 * ui: a small toolkit for the desktop's Wayland programs (files, settings): one xdg toplevel
 * drawn by the program on a wl_shm buffer through gfx, keyboard (Latam/US text from
 * console/keymap.c plus raw key codes), pointer and wheel, a 1 s tick, and the shared theme,
 * reloaded when the settings program changes it.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef DESKTOP_UI_H
#define DESKTOP_UI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "gfx.h"
#include "theme.h"

/* Linux key codes the programs look at */
enum {
    UK_ESC = 1, UK_BACKSPACE = 14, UK_TAB = 15, UK_ENTER = 28, UK_A = 30, UK_H = 35, UK_L = 38,
    UK_N = 49, UK_F2 = 60, UK_F5 = 63, UK_HOME = 102, UK_UP = 103, UK_PGUP = 104, UK_LEFT = 105,
    UK_RIGHT = 106, UK_END = 107, UK_DOWN = 108, UK_PGDN = 109, UK_DELETE = 111,
};

enum { UI_LEFT = 1, UI_RIGHT = 2, UI_MIDDLE = 3 };

struct ui_app {
    const char *title, *app_id;
    int w, h;                                       /* the size asked for (the WM may change it) */
    void (*draw)(struct canvas *c);
    void (*key)(int code);                          /* pressed or repeated (no modifiers) */
    void (*text)(const char *utf8);                 /* printable text typed */
    void (*pointer)(int x, int y, int button, int pressed);  /* button 0: motion only */
    void (*scroll)(int x, int y, int steps);        /* > 0: down */
    void (*tick)(void);                             /* about once a second */
};

extern struct theme ui_theme;
extern int ui_w, ui_h;                              /* the window's current size */
extern int ui_ctrl, ui_shift;                       /* modifiers held */
extern int ui_px, ui_py;                            /* the pointer (-1 when outside) */

int  ui_run(struct ui_app *app);                    /* until ui_quit or the window closes */
void ui_redraw(void);
void ui_quit(void);
void ui_set_title(const char *title);
long ui_now_ms(void);
int  ui_spawn(char *const argv[]);                  /* starts a program; 0 or -errno */

/* The areas of the current window: embedded in one process (the browser port) each window has its own */
struct ui_zones { struct { int x, y, w, h, id, arg; } z[256]; int n; };
extern struct ui_zones *ui_zs;

/* Clickable areas, immediate-mode style: draw() names them with ui_zone (they last until the
 * next draw), the pointer callback asks ui_zone_at which one was hit; ui_hover tells draw()
 * whether the pointer is over a rectangle */
void ui_zone(int x, int y, int w, int h, int id, int arg);
int  ui_zone_at(int x, int y, int *arg);            /* the id, or 0 */
int  ui_hover(int x, int y, int w, int h);

/* widgets: draw, then hit-test with ui_in */
int  ui_in(int px, int py, int x, int y, int w, int h);
void ui_button(struct canvas *c, int x, int y, int w, int h, const char *label, int hot, int primary);
void ui_toggle(struct canvas *c, int x, int y, int on);                 /* 40x20 switch */
void ui_input(struct canvas *c, int x, int y, int w, const char *text, int cursor, int focused);
void ui_panel(struct canvas *c, int x, int y, int w, int h);            /* card with a border */

#endif
