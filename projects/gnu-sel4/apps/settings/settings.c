/*
 * settings: the desktop's control panel (Configuración). Pages:
 *   Personalización  light or dark mode, accent colour, wallpaper
 *   Teclado          the installed layouts (order, add, remove; the first is the default),
 *                    switched with Super+Space or the taskbar, and a field to try them
 *   Ventanas         tiling (i3 style) by default, gaps, the keyboard shortcuts
 *   Acerca de        the system
 * Every change is saved at once ($HOME/.config/gnu-sel4/desktop.conf); the compositor and the
 * other programs pick it up within a second.
 *   settings [--keyboard | --windows | --about]
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include "ui.h"
#include "keymap.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

enum { PG_LOOK, PG_KEYBOARD, PG_WINDOWS, PG_ABOUT, PG_COUNT };
enum {
    Z_PAGE = 1, Z_MODE, Z_ACCENT, Z_WALL, Z_KB_UP, Z_KB_DOWN, Z_KB_DEL, Z_KB_ADD, Z_TRY,
    Z_TILING, Z_GAP_MINUS, Z_GAP_PLUS,
};

static const struct { const char *name; enum gfx_icon icon; } pages[PG_COUNT] = {
    { "Personalización", ICON_EDIT }, { "Teclado", ICON_TERMINAL },
    { "Ventanas", ICON_TILES }, { "Acerca de", ICON_INFO },
};

static int page, try_focus, scroll_y;
static char try_text[128];
static char status[96];

static void save(void)
{
    theme_apply(&ui_theme);
    snprintf(status, sizeof status, theme_save(&ui_theme) == 0 ? "Guardado" : "No se pudo guardar la configuración");
}

static void heading(struct canvas *c, int x, int y, const char *s)
{
    gfx_text(c, x, y, s, ui_theme.win_text);
    gfx_fill(c, x, y + 19, gfx_text_w(s), 1, ui_theme.accent_col);
}

/* ---------------- Personalización ---------------- */

static void mode_card(struct canvas *c, int x, int y, int dark)
{
    const struct theme *t = &ui_theme;
    bool sel = t->dark == dark;
    ui_zone(x, y, 150, 110, Z_MODE, dark);
    gfx_fill(c, x, y, 150, 110, sel ? t->sel_bg : (ui_hover(x, y, 150, 110) ? t->hover_bg : t->win_bg));
    gfx_frame(c, x, y, 150, 110, sel ? t->accent_col : t->win_border);
    uint32_t bg = dark ? 0xff1b1d23U : 0xfff3f4f6U, win = dark ? 0xff2b2e36U : 0xffffffffU;
    gfx_fill(c, x + 15, y + 12, 120, 62, bg);
    gfx_fill(c, x + 30, y + 22, 90, 44, win);
    gfx_fill(c, x + 30, y + 22, 90, 9, t->accent_col);
    gfx_fill(c, x + 15, y + 66, 120, 8, dark ? 0xff111216U : 0xffd4d8dfU);
    const char *label = dark ? "Oscuro" : "Claro";
    gfx_text(c, x + (150 - gfx_text_w(label)) / 2, y + 84, label, t->win_text);
}

static void page_look(struct canvas *c, int x, int y)
{
    const struct theme *t = &ui_theme;
    heading(c, x, y, "Modo de color");
    mode_card(c, x, y + 32, 0);
    mode_card(c, x + 166, y + 32, 1);

    y += 168;
    heading(c, x, y, "Color de acento");
    for (int k = 0; k < THEME_ACCENTS; k++) {
        int sx = x + k * 52, sy = y + 34;
        ui_zone(sx, sy, 44, 44, Z_ACCENT, k);
        if (t->accent == k) gfx_frame(c, sx - 3, sy - 3, 50, 50, t->win_text);
        gfx_fill(c, sx, sy, 44, 44, theme_accent_color(k));
        if (ui_hover(sx, sy, 44, 44)) gfx_frame(c, sx, sy, 44, 44, 0xffffffffU);
    }
    gfx_text(c, x, y + 88, theme_accent_name(t->accent), t->win_muted);

    y += 124;
    heading(c, x, y, "Fondo de escritorio");
    for (int k = 0; k < THEME_WALLPAPERS; k++) {
        int sx = x + k * 108, sy = y + 34;
        struct theme tmp = *t;
        tmp.wallpaper = k;
        theme_apply(&tmp);
        ui_zone(sx, sy, 100, 82, Z_WALL, k);
        if (t->wallpaper == k) gfx_frame(c, sx - 3, sy - 3, 106, 66, t->accent_col);
        gfx_vgrad(c, sx, sy, 100, 60, tmp.wall_top, tmp.wall_bottom);
        if (ui_hover(sx, sy, 100, 60)) gfx_frame(c, sx, sy, 100, 60, 0xffffffffU);
        gfx_text_fit(c, sx, sy + 66, 100, theme_wallpaper_name(k), t->wall_top == tmp.wall_top ? t->win_text : t->win_muted);
    }
}

/* ---------------- Teclado ---------------- */

static bool installed(int l)
{
    for (int k = 0; k < ui_theme.nkb; k++) if (ui_theme.kb[k] == l) return true;
    return false;
}

static void small_button(struct canvas *c, int x, int y, int w, const char *label, int id, int arg, bool enabled)
{
    if (enabled) ui_zone(x, y, w, 26, id, arg);
    ui_button(c, x, y, w, 26, label, enabled && ui_hover(x, y, w, 26), 0);
    if (!enabled) gfx_fill(c, x + 1, y + 1, w - 2, 24, gfx_mix(ui_theme.button_bg, ui_theme.win_bg, 160));
    if (!enabled) gfx_text(c, x + (w - gfx_text_w(label)) / 2, y + 5, label, ui_theme.win_muted);
}

static void page_keyboard(struct canvas *c, int x, int y, int w)
{
    const struct theme *t = &ui_theme;
    heading(c, x, y, "Distribuciones instaladas");
    gfx_text_fit(c, x, y + 28, w, "Cambia entre ellas con Super + Espacio o en la barra de tareas.", t->win_muted);
    int ry = y + 56, bw = w < 560 ? 60 : 78;
    for (int k = 0; k < t->nkb; k++, ry += 44) {
        int l = t->kb[k];
        ui_panel(c, x, ry, w, 38);
        gfx_fill(c, x + 10, ry + 7, 44, 24, t->accent_col);
        const char *sh = keymap_layout_short(l);
        gfx_text(c, x + 10 + (44 - gfx_text_w(sh)) / 2, ry + 11, sh, t->accent_text);
        int bx = x + w - 3 * (bw + 6) - 4, room = bx - (x + 66) - 8;
        gfx_text_fit(c, x + 66, ry + 11, room, keymap_layout_name(l), t->win_text);
        int used = gfx_text_w(keymap_layout_name(l));
        if (k == 0 && used + 140 < room) gfx_text(c, x + 66 + used + 12, ry + 11, "(predeterminada)", t->win_muted);
        small_button(c, bx, ry + 6, bw, "Subir", Z_KB_UP, k, k > 0);
        small_button(c, bx + bw + 6, ry + 6, bw, "Bajar", Z_KB_DOWN, k, k < t->nkb - 1);
        small_button(c, bx + 2 * (bw + 6), ry + 6, bw, "Quitar", Z_KB_DEL, k, t->nkb > 1);
    }

    ry += 14;
    heading(c, x, ry, "Agregar una distribución");
    ry += 30;
    int col = 0;
    for (int l = 0; l < LAYOUT_COUNT; l++) {
        if (installed(l)) continue;
        int bx = x + col * (w / 2), cw = w / 2 - 8;
        ui_zone(bx, ry, cw, 30, Z_KB_ADD, l);
        gfx_fill(c, bx, ry, cw, 30, ui_hover(bx, ry, cw, 30) ? t->hover_bg : t->win_bg);
        gfx_frame(c, bx, ry, cw, 30, t->win_border);
        gfx_text(c, bx + 10, ry + 7, "+", t->accent_col);
        gfx_text_fit(c, bx + 28, ry + 7, cw - 36, keymap_layout_name(l), t->win_text);
        if (++col == 2) { col = 0; ry += 36; }
    }
    if (col) ry += 36;

    ry += 12;
    heading(c, x, ry, "Prueba el teclado");
    ui_zone(x, ry + 30, w, 26, Z_TRY, 0);
    ui_input(c, x, ry + 30, w, try_focus || try_text[0] ? try_text : "Haz clic y escribe: ñ á ü ç ¿?", (int)strlen(try_text), try_focus);
}

/* ---------------- Ventanas ---------------- */

static void page_windows(struct canvas *c, int x, int y, int w)
{
    const struct theme *t = &ui_theme;
    heading(c, x, y, "Mosaico");
    ui_panel(c, x, y + 32, w, 64);
    gfx_text(c, x + 14, y + 42, "Ventanas en mosaico (estilo i3)", t->win_text);
    gfx_text_fit(c, x + 14, y + 64, w - 90, "Las ventanas se reparten la pantalla sin encimarse.", t->win_muted);
    ui_zone(x + w - 60, y + 54, 40, 20, Z_TILING, 0);
    ui_toggle(c, x + w - 60, y + 54, t->tiling);

    ui_panel(c, x, y + 104, w, 50);
    gfx_text(c, x + 14, y + 121, "Separación entre ventanas", t->win_text);
    char g[16];
    snprintf(g, sizeof g, "%d px", t->gaps);
    int bx = x + w - 150;
    ui_zone(bx, y + 116, 32, 26, Z_GAP_MINUS, 0);
    ui_button(c, bx, y + 116, 32, 26, "-", ui_hover(bx, y + 116, 32, 26), 0);
    gfx_text(c, bx + 44, y + 121, g, t->win_text);
    ui_zone(bx + 100, y + 116, 32, 26, Z_GAP_PLUS, 0);
    ui_button(c, bx + 100, y + 116, 32, 26, "+", ui_hover(bx + 100, y + 116, 32, 26), 0);

    static const char *const keys[][2] = {
        { "Super", "Menú de inicio" }, { "Super + Espacio", "Siguiente distribución de teclado" },
        { "Super + Enter", "Terminal" }, { "Super + E / Super + I", "Archivos / Configuración" },
        { "Super + T", "Mosaico sí / no" }, { "Super + F", "Esta ventana libre / en mosaico" },
        { "Super + flechas", "Maximizar, minimizar, media pantalla" }, { "Super + D", "Mostrar el escritorio" },
        { "Alt + Tab", "Siguiente ventana" }, { "Alt + F4", "Cerrar la ventana" },
    };
    int ky = y + 176;
    heading(c, x, ky, "Atajos de teclado");
    ky += 30;
    for (unsigned k = 0; k < sizeof keys / sizeof *keys; k++, ky += 22) {
        gfx_text(c, x + 4, ky, keys[k][0], t->accent_col);
        gfx_text_fit(c, x + 200, ky, w - 200, keys[k][1], t->win_text);
    }
}

/* ---------------- Acerca de ---------------- */

static long meminfo(const char *key)
{
    FILE *f = fopen("/proc/meminfo", "r");
    char line[128];
    long v = -1;
    size_t n = strlen(key);
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, key, n) && line[n] == ':') { v = atol(line + n + 1); break; }
    if (f) fclose(f);
    return v;
}

static void page_about(struct canvas *c, int x, int y, int w)
{
    const struct theme *t = &ui_theme;
    gfx_fill(c, x, y, 64, 64, gfx_mix(t->win_bg, t->accent_col, 60));
    struct canvas big = *c;
    for (int r = 0; r < 2; r++)
        for (int k = 0; k < 2; k++)
            gfx_fill(&big, x + 10 + k * 23, y + 10 + r * 23, 20, 20, (r + k) % 2 ? t->accent_col : t->win_text);
    gfx_text_big(c, x + 84, y + 6, "GNU/seL4", t->win_text, 2);
    gfx_text(c, x + 84, y + 44, "Escritorio sobre el micronúcleo seL4", t->win_muted);

    struct utsname u;
    char host[64] = "?", mem[48] = "?", krn[160] = "?";
    if (uname(&u) == 0) snprintf(krn, sizeof krn, "%s %s (%s)", u.sysname, u.release, u.machine);
    gethostname(host, sizeof host);
    long total = meminfo("MemTotal"), avail = meminfo("MemAvailable");
    if (total > 0) snprintf(mem, sizeof mem, "%ld MiB (%ld MiB libres)", total / 1024, avail > 0 ? avail / 1024 : 0);
    const char *user = getenv("USER");
    const char *rows[][2] = {
        { "Equipo", host }, { "Usuario", user ? user : "?" }, { "Sistema", krn },
        { "Memoria", mem }, { "Pantalla", "Compositor Wayland propio (wl_shm, xdg-shell)" },
    };
    int ry = y + 96;
    ui_panel(c, x, ry, w, 5 * 30 + 16);
    for (int k = 0; k < 5; k++) {
        gfx_text(c, x + 14, ry + 12 + k * 30, rows[k][0], t->win_muted);
        gfx_text_fit(c, x + 130, ry + 12 + k * 30, w - 144, rows[k][1], t->win_text);
    }
}

/* ---------------- the window ---------------- */

static void draw(struct canvas *c)
{
    const struct theme *t = &ui_theme;
    int nav = 210;
    gfx_fill(c, 0, 0, nav, ui_h, t->dark ? gfx_mix(t->win_bg, 0xff000000U, 50) : gfx_mix(t->win_bg, 0xff000000U, 10));
    gfx_text_big(c, 18, 18, "Ajustes", t->win_text, 2);
    for (int k = 0; k < PG_COUNT; k++) {
        int y = 72 + k * 40;
        ui_zone(8, y, nav - 16, 36, Z_PAGE, k);
        if (k == page) gfx_fill(c, 8, y, nav - 16, 36, t->sel_bg);
        else if (ui_hover(8, y, nav - 16, 36)) gfx_fill(c, 8, y, nav - 16, 36, t->hover_bg);
        if (k == page) gfx_fill(c, 8, y + 8, 3, 20, t->accent_col);
        gfx_icon(c, 22, y + 10, pages[k].icon, k == page ? t->sel_text : t->win_text, t->accent_col);
        gfx_text(c, 48, y + 10, pages[k].name, k == page ? t->sel_text : t->win_text);
    }
    if (status[0]) gfx_text_fit(c, 18, ui_h - 30, nav - 30, status, t->win_muted);

    struct canvas cc = *c;
    gfx_clip(&cc, nav, 0, ui_w - nav, ui_h);
    int x = nav + 28, y = 24 - scroll_y, w = ui_w - nav - 56;
    gfx_text_big(&cc, x, y, pages[page].name, t->win_text, 2);
    y += 52;
    if (page == PG_LOOK) page_look(&cc, x, y);
    else if (page == PG_KEYBOARD) page_keyboard(&cc, x, y, w);
    else if (page == PG_WINDOWS) page_windows(&cc, x, y, w);
    else page_about(&cc, x, y, w);
}

static void move_kb(int k, int to)
{
    int t = ui_theme.kb[k];
    ui_theme.kb[k] = ui_theme.kb[to];
    ui_theme.kb[to] = t;
}

static void pointer(int x, int y, int button, int pressed)
{
    if (button != UI_LEFT || !pressed) return;
    int arg, z = ui_zone_at(x, y, &arg);
    struct theme *t = &ui_theme;
    try_focus = z == Z_TRY;
    switch (z) {
    case Z_PAGE: page = arg; scroll_y = 0; status[0] = 0; break;
    case Z_MODE: t->dark = arg; save(); break;
    case Z_ACCENT: t->accent = arg; save(); break;
    case Z_WALL: t->wallpaper = arg; save(); break;
    case Z_KB_UP: move_kb(arg, arg - 1); save(); break;
    case Z_KB_DOWN: move_kb(arg, arg + 1); save(); break;
    case Z_KB_DEL:
        if (t->nkb > 1) {
            memmove(&t->kb[arg], &t->kb[arg + 1], (size_t)(t->nkb - arg - 1) * sizeof t->kb[0]);
            t->nkb--;
            save();
        }
        break;
    case Z_KB_ADD: if (t->nkb < THEME_MAX_KB) { t->kb[t->nkb++] = arg; save(); } break;
    case Z_TILING: t->tiling = !t->tiling; save(); break;
    case Z_GAP_MINUS: if (t->gaps > 0) { t->gaps -= 2; save(); } break;
    case Z_GAP_PLUS: if (t->gaps < 32) { t->gaps += 2; save(); } break;
    }
    ui_redraw();
}

static void text(const char *s)
{
    if (!try_focus) return;
    size_t n = strlen(try_text), m = strlen(s);
    if (n + m < sizeof try_text) memcpy(try_text + n, s, m + 1);
}

static void key(int code)
{
    if (code == UK_ESC && !try_focus) ui_quit();
    if (try_focus && code == UK_BACKSPACE) {
        size_t n = strlen(try_text);
        while (n > 0 && ((unsigned char)try_text[n - 1] & 0xc0) == 0x80) n--;
        if (n) try_text[n - 1] = 0;
    }
    if (try_focus && code == UK_ESC) try_focus = 0;
    if (code == UK_TAB && !try_focus) { page = (page + 1) % PG_COUNT; scroll_y = 0; }
}

static void scroll(int x, int y, int steps)
{
    (void)x; (void)y;
    scroll_y += steps * 40;
    if (scroll_y < 0) scroll_y = 0;
    if (scroll_y > 400) scroll_y = 400;
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--keyboard")) page = PG_KEYBOARD;
        else if (!strcmp(argv[i], "--windows")) page = PG_WINDOWS;
        else if (!strcmp(argv[i], "--about")) page = PG_ABOUT;
    }
    struct ui_app app = {
        .title = "Configuración", .app_id = "settings", .w = 860, .h = 600,
        .draw = draw, .key = key, .text = text, .pointer = pointer, .scroll = scroll,
    };
    return ui_run(&app);
}
