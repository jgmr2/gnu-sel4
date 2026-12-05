/*
 * The desktop shell: the taskbar at the bottom (Start, a button per window, keyboard layout,
 * tiling, clock, "show desktop" corner), the Start menu (type to search, Enter to start, the
 * session's power buttons) and the desktop's context menu (right button).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "compositor.h"
#include "keymap.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

struct app_entry {
    const char *name, *desc;
    enum gfx_icon icon;
    const char *argv[8];
};

static const struct app_entry apps[] = {
    { "Terminal", "Línea de comandos (zsh)", ICON_TERMINAL, { "/bin/wlterm", NULL } },
    { "Archivos", "Explorador de archivos", ICON_FOLDER, { "/bin/files", NULL } },
    { "Configuración", "Tema, fondo, teclado y ventanas", ICON_GEAR, { "/bin/settings", NULL } },
    { "Editor de texto", "Vim en una ventana", ICON_EDIT, { "/bin/wlterm", "-a", "editor", "-t", "Editor de texto", "-e", "vim", NULL } },
    { "Monitor del sistema", "Procesos y memoria (top)", ICON_CHART, { "/bin/wlterm", "-a", "monitor", "-t", "Monitor del sistema", "-e", "top", NULL } },
    { "Acerca de GNU/seL4", "Versión y sistema", ICON_INFO, { "/bin/settings", "--about", NULL } },
};
#define NAPPS ((int)(sizeof apps / sizeof *apps))

/* hit codes */
enum {
    SI_NONE, SI_START, SI_KB, SI_TILE, SI_CLOCK, SI_DESKTOP, SI_MENU, SI_LOGOUT, SI_REBOOT,
    SI_POWEROFF, SI_TASK = 100, SI_APP = 200, SI_CTX = 300,
};

#define MENU_W 380
#define MENU_H 486
#define ROW_H  44
#define CTX_W  250
#define CTX_ROW 30

static const char *ctx_label(const struct comp *c, int k)
{
    switch (k) {
    case 0: return "Abrir terminal";
    case 1: return "Abrir Archivos";
    case 2: return "Personalizar el escritorio";
    case 3: return c->th.tiling ? "Ventanas libres" : "Ventanas en mosaico";
    case 4: return "Distribución del teclado";
    }
    return NULL;
}
#define NCTX 5

/* ---------------- geometry ---------------- */

static int bar_y(const struct comp *c) { return c->fb_h - TASKBAR_H; }
static int desk_x(const struct comp *c) { return c->fb_w - 8; }
static int clock_x(const struct comp *c) { return desk_x(c) - 96; }
static int tile_x(const struct comp *c) { return clock_x(c) - 42; }
static int kb_x(const struct comp *c) { return tile_x(c) - 54; }
static int menu_x(void) { return 0; }
static int menu_y(const struct comp *c) { return bar_y(c) - MENU_H; }

/* the windows the taskbar shows, in creation order, and their button width */
static int task_list(const struct comp *c, int *out, int *bw)
{
    int n = 0;
    for (uint32_t s = 0, best; ; s = best) {
        int pick = -1;
        best = UINT32_MAX;
        for (int i = 0; i < MAX_WINDOWS; i++)
            if (c->wins[i].used && c->wins[i].mapped && c->wins[i].seq > s && c->wins[i].seq < best) {
                best = c->wins[i].seq;
                pick = i;
            }
        if (pick < 0) break;
        out[n++] = pick;
    }
    int avail = kb_x(c) - 56 - 8;
    *bw = n ? avail / n : 0;
    if (*bw > 200) *bw = 200;
    return n;
}

static bool matches(const struct app_entry *a, const char *f)
{
    if (!*f) return true;
    char hay[128];
    snprintf(hay, sizeof hay, "%s %s", a->name, a->desc);
    for (char *p = hay; *p; p++) *p = (char)tolower((unsigned char)*p);
    char needle[32];
    snprintf(needle, sizeof needle, "%s", f);
    for (char *p = needle; *p; p++) *p = (char)tolower((unsigned char)*p);
    return strstr(hay, needle) != NULL;
}

/* the apps that match the search, as indexes into apps[] */
static int menu_list(const struct comp *c, int *out)
{
    int n = 0;
    for (int k = 0; k < NAPPS; k++)
        if (matches(&apps[k], c->menu_filter)) out[n++] = k;
    return n;
}

static int item_at(const struct comp *c, int x, int y)
{
    if (c->ctx_open && x >= c->ctx_x && x < c->ctx_x + CTX_W && y >= c->ctx_y + 4 && y < c->ctx_y + 4 + NCTX * CTX_ROW)
        return SI_CTX + (y - c->ctx_y - 4) / CTX_ROW;
    if (c->menu_open && x >= menu_x() && x < menu_x() + MENU_W && y >= menu_y(c) && y < bar_y(c)) {
        int my = menu_y(c), bottom = my + MENU_H - 56;
        if (y >= bottom) {
            int r = menu_x() + MENU_W - x;
            if (r >= 12 && r < 52) return SI_POWEROFF;
            if (r >= 56 && r < 96) return SI_REBOOT;
            if (r >= 100 && r < 140) return SI_LOGOUT;
            return SI_MENU;
        }
        int list[NAPPS], n = menu_list(c, list), row = (y - (my + 86)) / ROW_H;
        if (y >= my + 86 && row < n) return SI_APP + list[row];
        return SI_MENU;
    }
    if (y < bar_y(c)) return SI_NONE;
    if (x < 50) return SI_START;
    if (x >= desk_x(c)) return SI_DESKTOP;
    if (x >= clock_x(c)) return SI_CLOCK;
    if (x >= tile_x(c)) return SI_TILE;
    if (x >= kb_x(c)) return SI_KB;
    int list[MAX_WINDOWS], bw, n = task_list(c, list, &bw);
    if (x >= 56 && bw > 0 && (x - 56) / bw < n) return SI_TASK + list[(x - 56) / bw];
    return SI_NONE;
}

bool shell_owns_point(const struct comp *c, int x, int y) { return item_at(c, x, y) != SI_NONE; }

/* ---------------- drawing ---------------- */

static void tooltip(struct comp *c, int x, const char *text)
{
    int w = gfx_text_w(text) + 16, y = bar_y(c) - 34;
    if (x + w > c->fb_w - 4) x = c->fb_w - 4 - w;
    gfx_fill(&c->scr, x, y, w, 26, c->th.panel);
    gfx_frame(&c->scr, x, y, w, 26, c->th.panel_active);
    gfx_text(&c->scr, x + 8, y + 5, text, c->th.panel_text);
}

static void draw_taskbar(struct comp *c)
{
    struct canvas *s = &c->scr;
    const struct theme *t = &c->th;
    int y = bar_y(c);
    gfx_fill(s, 0, y, c->fb_w, TASKBAR_H, t->panel);
    gfx_fill(s, 0, y, c->fb_w, 1, t->panel_active);
    int hv = c->hover_item;

    if (c->menu_open || hv == SI_START) gfx_fill(s, 0, y + 1, 50, TASKBAR_H - 1, c->menu_open ? t->panel_active : t->panel_hover);
    gfx_icon(s, 17, y + 12, ICON_LOGO, t->accent_col, gfx_mix(t->accent_col, 0xffffffffU, 120));

    int list[MAX_WINDOWS], bw, n = task_list(c, list, &bw);
    for (int k = 0; k < n; k++) {
        int i = list[k], x = 56 + k * bw;
        const struct comp_window *w = &c->wins[i];
        bool focused = i == c->focus && !w->minimized;
        if (focused || hv == SI_TASK + i)
            gfx_fill(s, x + 1, y + 3, bw - 2, TASKBAR_H - 5, focused ? t->panel_active : t->panel_hover);
        gfx_fill(s, x + (focused ? 2 : bw / 2 - 8), y + TASKBAR_H - 3, focused ? bw - 4 : 16, 2,
                 focused ? t->accent_col : t->panel_muted);
        gfx_icon(s, x + 10, y + 12, wm_icon(w), w->minimized ? t->panel_muted : t->panel_text, t->accent_col);
        if (bw > 48)
            gfx_text_fit(s, x + 32, y + 12, bw - 40, w->title[0] ? w->title : "Ventana",
                         w->minimized ? t->panel_muted : t->panel_text);
    }

    /* keyboard layout */
    const char *kb = keymap_layout_short(t->kb[c->kb_idx]);
    if (hv == SI_KB) gfx_fill(s, kb_x(c), y + 3, 52, TASKBAR_H - 5, t->panel_hover);
    gfx_text(s, kb_x(c) + (52 - gfx_text_w(kb)) / 2, y + 12, kb, t->panel_text);
    /* tiling */
    if (t->tiling || hv == SI_TILE)
        gfx_fill(s, tile_x(c) + 2, y + 3, 38, TASKBAR_H - 5, t->tiling ? gfx_mix(t->panel, t->accent_col, 90) : t->panel_hover);
    gfx_icon(s, tile_x(c) + 13, y + 12, t->tiling ? ICON_TILES : ICON_WINDOWS, t->panel_text, t->accent_col);
    /* clock */
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char hm[8], date[16];
    strftime(hm, sizeof hm, "%H:%M", &tm);
    strftime(date, sizeof date, "%d/%m/%Y", &tm);
    if (hv == SI_CLOCK) gfx_fill(s, clock_x(c), y + 3, 94, TASKBAR_H - 5, t->panel_hover);
    gfx_text(s, clock_x(c) + (94 - gfx_text_w(hm)) / 2, y + 3, hm, t->panel_text);
    gfx_text(s, clock_x(c) + (94 - gfx_text_w(date)) / 2, y + 20, date, t->panel_text);
    /* show desktop */
    gfx_fill(s, desk_x(c), y + 6, 1, TASKBAR_H - 12, t->panel_active);
    if (hv == SI_DESKTOP) gfx_fill(s, desk_x(c) + 1, y + 1, 7, TASKBAR_H - 1, t->panel_hover);

    if (hv == SI_KB) tooltip(c, kb_x(c) - 40, keymap_layout_name(t->kb[c->kb_idx]));
    else if (hv == SI_TILE) tooltip(c, tile_x(c) - 60, t->tiling ? "Mosaico activado (Super+T)" : "Ventanas libres (Super+T)");
    else if (hv == SI_DESKTOP) tooltip(c, desk_x(c) - 120, "Mostrar el escritorio (Super+D)");
}

static void draw_menu(struct comp *c)
{
    struct canvas s = c->scr;
    const struct theme *t = &c->th;
    int mx = menu_x(), my = menu_y(c);
    gfx_shade(&s, mx + MENU_W, my + 6, 5, MENU_H - 6, 60);
    gfx_fill(&s, mx, my, MENU_W, MENU_H, t->panel);
    gfx_frame(&s, mx, my, MENU_W, MENU_H + 1, t->panel_active);

    /* search */
    gfx_fill(&s, mx + 16, my + 16, MENU_W - 32, 32, t->input_bg);
    gfx_frame(&s, mx + 16, my + 16, MENU_W - 32, 32, c->menu_filter[0] ? t->accent_col : t->input_border);
    if (c->menu_filter[0]) {
        int w = gfx_text(&s, mx + 28, my + 24, c->menu_filter, t->panel_text);
        gfx_fill(&s, mx + 29 + w, my + 24, 1, 16, t->panel_text);
    } else
        gfx_text(&s, mx + 28, my + 24, "Escribe para buscar", t->panel_muted);
    gfx_text(&s, mx + 18, my + 62, c->menu_filter[0] ? "Resultados" : "Aplicaciones", t->panel_muted);

    int list[NAPPS], n = menu_list(c, list);
    if (c->menu_sel >= n) c->menu_sel = n - 1;
    if (c->menu_sel < 0) c->menu_sel = 0;
    for (int r = 0; r < n; r++) {
        const struct app_entry *a = &apps[list[r]];
        int y = my + 86 + r * ROW_H;
        bool hot = c->hover_item == SI_APP + list[r] || (r == c->menu_sel && c->menu_filter[0]);
        if (hot) gfx_fill(&s, mx + 8, y, MENU_W - 16, ROW_H - 2, t->panel_hover);
        gfx_fill(&s, mx + 18, y + 6, 30, 30, gfx_mix(t->panel, t->accent_col, 70));
        gfx_icon(&s, mx + 25, y + 13, a->icon, t->panel_text, t->accent_col);
        gfx_text(&s, mx + 60, y + 4, a->name, t->panel_text);
        gfx_text_fit(&s, mx + 60, y + 22, MENU_W - 76, a->desc, t->panel_muted);
    }
    if (!n) gfx_text(&s, mx + 18, my + 92, "Nada coincide con la búsqueda", t->panel_muted);

    /* the user and the power buttons */
    int by = my + MENU_H - 56;
    gfx_fill(&s, mx + 1, by, MENU_W - 2, 56, gfx_mix(t->panel, t->dark ? 0xff000000U : 0xffffffffU, 60));
    gfx_fill(&s, mx + 16, by + 12, 32, 32, t->accent_col);
    char initial[2] = { (char)toupper((unsigned char)(c->user[0] ? c->user[0] : '?')), 0 };
    gfx_text(&s, mx + 28, by + 20, initial, t->accent_text);
    gfx_text_fit(&s, mx + 58, by + 20, MENU_W - 210, c->user, t->panel_text);
    static const struct { int code; enum gfx_icon icon; const char *tip; } pw[3] = {
        { SI_LOGOUT, ICON_LOGOUT, "Cerrar sesión" }, { SI_REBOOT, ICON_REBOOT, "Reiniciar" },
        { SI_POWEROFF, ICON_POWER, "Apagar" },
    };
    for (int k = 0; k < 3; k++) {
        int x = mx + MENU_W - 140 + k * 44;
        if (c->hover_item == pw[k].code) {
            gfx_fill(&s, x, by + 8, 40, 40, k == 2 ? t->danger : t->panel_hover);
            int tw = gfx_text_w(pw[k].tip) + 16, tx = x + 20 - tw / 2;
            if (tx + tw > mx + MENU_W - 4) tx = mx + MENU_W - 4 - tw;
            gfx_fill(&s, tx, by - 30, tw, 26, t->panel_active);
            gfx_text(&s, tx + 8, by - 25, pw[k].tip, t->panel_text);
        }
        gfx_icon(&s, x + 12, by + 20, pw[k].icon, c->hover_item == pw[k].code && k == 2 ? 0xffffffffU : t->panel_text, t->accent_col);
    }
}

static void draw_ctx(struct comp *c)
{
    struct canvas *s = &c->scr;
    const struct theme *t = &c->th;
    int h = NCTX * CTX_ROW + 8;
    gfx_shade(s, c->ctx_x + 4, c->ctx_y + h, CTX_W, 4, 60);
    gfx_fill(s, c->ctx_x, c->ctx_y, CTX_W, h, t->panel);
    gfx_frame(s, c->ctx_x, c->ctx_y, CTX_W, h, t->panel_active);
    static const enum gfx_icon icons[NCTX] = { ICON_TERMINAL, ICON_FOLDER, ICON_GEAR, ICON_TILES, ICON_EDIT };
    for (int k = 0; k < NCTX; k++) {
        int y = c->ctx_y + 4 + k * CTX_ROW;
        if (c->hover_item == SI_CTX + k) gfx_fill(s, c->ctx_x + 4, y, CTX_W - 8, CTX_ROW, t->panel_hover);
        gfx_icon(s, c->ctx_x + 12, y + 7, icons[k], t->panel_text, t->accent_col);
        gfx_text(s, c->ctx_x + 38, y + 7, ctx_label(c, k), t->panel_text);
    }
}

void shell_draw(struct comp *c)
{
    draw_taskbar(c);
    if (c->menu_open) draw_menu(c);
    if (c->ctx_open) draw_ctx(c);
}

/* ---------------- input ---------------- */

void shell_toggle_menu(struct comp *c)
{
    c->menu_open = !c->menu_open;
    c->ctx_open = false;
    c->menu_filter[0] = 0;
    c->menu_sel = 0;
    c->dirty = true;
}

static void launch(struct comp *c, int app)
{
    c->menu_open = false;
    c->ctx_open = false;
    comp_spawn(c, apps[app].argv);
    c->dirty = true;
}

static void act(struct comp *c, int item, int button)
{
    static const char *const term[] = { "/bin/wlterm", NULL }, *const files[] = { "/bin/files", NULL };
    static const char *const look[] = { "/bin/settings", NULL };
    static const char *const keyb[] = { "/bin/settings", "--keyboard", NULL };
    if (item == SI_START) { shell_toggle_menu(c); return; }
    c->menu_open = c->menu_open && item >= SI_MENU && item < SI_TASK;
    if (item >= SI_CTX) {
        c->ctx_open = false;
        int k = item - SI_CTX;
        if (k == 0) comp_spawn(c, term);
        else if (k == 1) comp_spawn(c, files);
        else if (k == 2) comp_spawn(c, look);
        else if (k == 3) comp_set_tiling(c, !c->th.tiling);
        else if (k == 4) comp_spawn(c, keyb);
    } else if (item >= SI_APP) {
        launch(c, item - SI_APP);
    } else if (item >= SI_TASK) {
        int i = item - SI_TASK;
        if (button == 2) wm_close(c, i);                         /* middle button: close */
        else if (i == c->focus && !c->wins[i].minimized) wm_minimize(c, i);
        else wm_focus(c, i);
    } else if (item == SI_KB) {
        if (button == 3) comp_spawn(c, keyb);
        else comp_next_layout(c);
    } else if (item == SI_TILE) comp_set_tiling(c, !c->th.tiling);
    else if (item == SI_DESKTOP) wm_show_desktop(c);
    else if (item == SI_LOGOUT) comp_quit(c, EXIT_LOGOUT);
    else if (item == SI_REBOOT) comp_quit(c, EXIT_REBOOT);
    else if (item == SI_POWEROFF) comp_quit(c, EXIT_POWEROFF);
    c->dirty = true;
}

/* button: 0 motion, 1 left, 2 middle, 3 right. True when the shell took the event */
bool shell_pointer(struct comp *c, int button, bool pressed)
{
    int item = item_at(c, c->ptr_x, c->ptr_y);
    if (button == 0) {
        if (item != c->hover_item) { c->hover_item = item; c->dirty = true; }
        return item != SI_NONE;
    }
    if (!pressed) return item != SI_NONE;
    if (item == SI_NONE) {
        bool had = c->menu_open || c->ctx_open;
        c->menu_open = c->ctx_open = false;
        if (had) c->dirty = true;
        if (button == 3 && wm_at(c, c->ptr_x, c->ptr_y) < 0) {     /* the desktop: its menu */
            int h = NCTX * CTX_ROW + 8;
            c->ctx_x = c->ptr_x + CTX_W > c->fb_w ? c->fb_w - CTX_W : c->ptr_x;
            c->ctx_y = c->ptr_y + h > bar_y(c) ? bar_y(c) - h : c->ptr_y;
            c->ctx_open = true;
            return true;
        }
        return had;
    }
    if (item != SI_MENU) act(c, item, button);
    return true;
}

bool shell_key(struct comp *c, int code)
{
    if (c->ctx_open && code == 1) { c->ctx_open = false; c->dirty = true; return true; }
    if (!c->menu_open) return false;
    int list[NAPPS], n = menu_list(c, list);
    size_t len = strlen(c->menu_filter);
    if (code == 1) shell_toggle_menu(c);                                  /* Esc */
    else if (code == 28 || code == 96) { if (n) launch(c, list[c->menu_sel < n ? c->menu_sel : 0]); }
    else if (code == 103) c->menu_sel = c->menu_sel > 0 ? c->menu_sel - 1 : 0;
    else if (code == 108) c->menu_sel = c->menu_sel < n - 1 ? c->menu_sel + 1 : c->menu_sel;
    else if (code == 14 && len) {                                         /* Backspace: a character */
        while (len > 0 && ((unsigned char)c->menu_filter[len - 1] & 0xc0) == 0x80) len--;
        c->menu_filter[len ? len - 1 : 0] = 0;
        c->menu_sel = 0;
    } else return true;                                                  /* the rest comes as text */
    c->dirty = true;
    return true;
}

void shell_text(struct comp *c, const char *s)
{
    if (!c->menu_open || (unsigned char)s[0] < 0x20 || s[0] == 0x7f) return;
    size_t len = strlen(c->menu_filter), n = strlen(s);
    if (len + n < sizeof c->menu_filter) memcpy(c->menu_filter + len, s, n + 1);
    c->menu_sel = 0;
    c->dirty = true;
}
