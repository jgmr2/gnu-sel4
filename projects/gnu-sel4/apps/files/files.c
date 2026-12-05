/*
 * files: the desktop's file manager (Archivos), Explorer-like: a toolbar (back, up, home, the
 * path, new folder, hidden files), places on the left, the folder's list (name, size, date),
 * and a status bar. Double click or Enter opens: folders here, programs in a terminal, other
 * files in the text editor (vim). Right button: a menu (open, terminal here, rename, delete,
 * new folder). Keys: arrows, Enter, Backspace (up), F2 rename, Delete, F5, Ctrl+H, Ctrl+L
 * (type a path), Ctrl+Shift+N new folder, and letters jump to names.
 *   files [DIRECTORY]
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include "ui.h"
#include "files.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TOOL_H 46
#define SIDE_W 190
#define HEAD_H 26
#define ROW_H  24
#define STAT_H 28

enum { Z_BACK = 1, Z_UP, Z_HOME, Z_PATH, Z_NEWDIR, Z_HIDDEN, Z_PLACE, Z_ROW, Z_LIST, Z_MENU, Z_YES, Z_NO };
enum { EDIT_NONE, EDIT_RENAME, EDIT_PATH };

static char cwd[PATH_MAX], history[16][PATH_MAX];
static int nhist;
static struct entry *ents;
static int nents, cap, sel = -1, top, hidden;
static time_t dir_mtime;
static int edit, edit_cur, edit_all, confirm_del, menu_open, menu_x, menu_y, menu_on_item;
static char edit_buf[PATH_MAX], status[160];
static long click_ms;
static int click_row = -1;

static const struct { const char *name; const char *path; enum gfx_icon icon; } places[] = {
    { "Carpeta personal", NULL, ICON_HOME }, { "Documentos", "~/Documentos", ICON_FOLDER },
    { "Raíz del sistema", "/", ICON_DRIVE }, { "Temporales", "/tmp", ICON_FOLDER },
    { "Programas", "/bin", ICON_FOLDER }, { "Configuración", "/etc", ICON_GEAR },
};
#define NPLACES ((int)(sizeof places / sizeof *places))

static const char *home(void) { const char *h = getenv("HOME"); return h && *h ? h : "/"; }

static void load(void)
{
    int n = dir_read(cwd, hidden, &ents, &cap);
    if (n < 0) { snprintf(status, sizeof status, "No se puede abrir %s: %s", cwd, strerror(-n)); n = 0; }
    nents = n;
    struct stat st;
    dir_mtime = stat(cwd, &st) == 0 ? st.st_mtime : 0;
    if (sel >= nents) sel = nents - 1;
}

static void select_name(const char *name)
{
    for (int i = 0; i < nents; i++) if (!strcmp(ents[i].name, name)) { sel = i; return; }
}

static void go(const char *path, int remember)
{
    char real[PATH_MAX];
    if (path[0] == '~') snprintf(real, sizeof real, "%s%s", home(), path + 1);
    else snprintf(real, sizeof real, "%s", path);
    char resolved[PATH_MAX];
    if (!realpath(real, resolved) || chdir(resolved) < 0) {
        snprintf(status, sizeof status, "%s: %s", real, strerror(errno));
        return;
    }
    if (remember && cwd[0] && nhist < 16) snprintf(history[nhist++], PATH_MAX, "%s", cwd);
    char prev[PATH_MAX];
    snprintf(prev, sizeof prev, "%s", cwd);
    snprintf(cwd, sizeof cwd, "%s", resolved);
    sel = -1;
    top = 0;
    status[0] = 0;
    load();
    /* going up: the folder we came from stays selected */
    size_t n = strlen(cwd);
    if (!strncmp(prev, cwd, n) && (prev[n] == '/' || n == 1)) select_name(prev + n + (n > 1));
    if (sel < 0 && nents) sel = 0;
    char title[PATH_MAX + 16];
    snprintf(title, sizeof title, "%s - Archivos", strrchr(cwd, '/')[1] ? strrchr(cwd, '/') + 1 : cwd);
    ui_set_title(title);
}

static void up(void)
{
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s", cwd);
    char *s = strrchr(p, '/');
    if (s && s != p) *s = 0; else snprintf(p, sizeof p, "/");
    go(p, 1);
}

static void open_entry(int i)
{
    if (i < 0 || i >= nents) return;
    struct entry *e = &ents[i];
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", strcmp(cwd, "/") ? cwd : "", e->name);
    if (e->dir) { go(path, 1); return; }
    int r;
    if (e->mode & 0111) {
        char *argv[] = { "/bin/wlterm", "-t", e->name, "-e", path, NULL };
        r = ui_spawn(argv);
    } else {
        char *argv[] = { "/bin/wlterm", "-a", "editor", "-t", e->name, "-e", "vim", path, NULL };
        r = ui_spawn(argv);
    }
    snprintf(status, sizeof status, r ? "No se pudo abrir %s" : "Abriendo %s", e->name);
}

static void terminal_here(void)
{
    char *argv[] = { "/bin/wlterm", NULL };
    ui_spawn(argv);
}

static void new_folder(void)
{
    char name[64];
    snprintf(name, sizeof name, "Nueva carpeta");
    for (int k = 2; access(name, F_OK) == 0 && k < 100; k++) snprintf(name, sizeof name, "Nueva carpeta (%d)", k);
    if (mkdir(name, 0755) < 0) { snprintf(status, sizeof status, "No se pudo crear la carpeta: %s", strerror(errno)); return; }
    load();
    select_name(name);
    edit = EDIT_RENAME;                     /* like Explorer: name it right away */
    snprintf(edit_buf, sizeof edit_buf, "%s", name);
    edit_cur = (int)strlen(edit_buf);
    edit_all = 1;
}

static void commit_edit(void)
{
    if (edit == EDIT_RENAME && sel >= 0 && edit_buf[0] && strcmp(edit_buf, ents[sel].name)) {
        if (strchr(edit_buf, '/')) snprintf(status, sizeof status, "El nombre no puede llevar /");
        else if (rename(ents[sel].name, edit_buf) < 0) snprintf(status, sizeof status, "No se pudo renombrar: %s", strerror(errno));
        else { char n[256]; snprintf(n, sizeof n, "%s", edit_buf); load(); select_name(n); }
    } else if (edit == EDIT_PATH) {
        edit = EDIT_NONE;
        go(edit_buf, 1);
    }
    edit = EDIT_NONE;
}

static void start_rename(void)
{
    if (sel < 0) return;
    edit = EDIT_RENAME;
    snprintf(edit_buf, sizeof edit_buf, "%s", ents[sel].name);
    edit_cur = (int)strlen(edit_buf);
    edit_all = 1;
}

/* ---------------- drawing ---------------- */

static int list_rows(void) { return (ui_h - TOOL_H - HEAD_H - STAT_H) / ROW_H; }

static void tool_button(struct canvas *c, int x, enum gfx_icon icon, int id, bool enabled)
{
    const struct theme *t = &ui_theme;
    if (enabled) ui_zone(x, 8, 32, 30, id, 0);
    if (enabled && ui_hover(x, 8, 32, 30)) gfx_fill(c, x, 8, 32, 30, t->hover_bg);
    gfx_icon(c, x + 8, 15, icon, enabled ? t->win_text : t->win_muted, t->accent_col);
}

static void draw_toolbar(struct canvas *c)
{
    const struct theme *t = &ui_theme;
    gfx_fill(c, 0, 0, ui_w, TOOL_H, t->dark ? gfx_mix(t->win_bg, 0xff000000U, 40) : gfx_mix(t->win_bg, 0xff000000U, 8));
    gfx_fill(c, 0, TOOL_H - 1, ui_w, 1, t->win_border);
    tool_button(c, 8, ICON_BACK, Z_BACK, nhist > 0);
    tool_button(c, 44, ICON_UP, Z_UP, strcmp(cwd, "/") != 0);
    tool_button(c, 80, ICON_HOME, Z_HOME, true);
    int pw = ui_w - 124 - 270;
    ui_zone(120, 10, pw, 26, Z_PATH, 0);
    if (edit == EDIT_PATH) ui_input(c, 120, 10, pw, edit_buf, edit_cur, 1);
    else {
        gfx_fill(c, 120, 10, pw, 26, t->input_bg);
        gfx_frame(c, 120, 10, pw, 26, ui_hover(120, 10, pw, 26) ? t->accent_col : t->input_border);
        gfx_icon(c, 126, 15, ICON_FOLDER, t->win_muted, t->accent_col);
        struct canvas cc = *c;
        gfx_clip(&cc, 146, 10, pw - 30, 26);
        int tw = gfx_text_w(cwd);
        gfx_text(&cc, tw > pw - 34 ? 146 + pw - 34 - tw : 148, 15, cwd, t->win_text);
    }
    int bx = ui_w - 262;
    ui_zone(bx, 9, 150, 28, Z_NEWDIR, 0);
    ui_button(c, bx, 9, 150, 28, "", ui_hover(bx, 9, 150, 28), 0);
    gfx_icon(c, bx + 10, 15, ICON_NEWFOLDER, t->button_text, t->accent_col);
    gfx_text(c, bx + 32, 15, "Nueva carpeta", t->button_text);
    ui_zone(bx + 158, 9, 96, 28, Z_HIDDEN, 0);
    ui_button(c, bx + 158, 9, 96, 28, hidden ? "Ocultar ." : "Ver ocultos", ui_hover(bx + 158, 9, 96, 28), hidden);
}

static void draw_side(struct canvas *c)
{
    const struct theme *t = &ui_theme;
    int y0 = TOOL_H;
    gfx_fill(c, 0, y0, SIDE_W, ui_h - y0, t->dark ? gfx_mix(t->win_bg, 0xff000000U, 25) : gfx_mix(t->win_bg, 0xff000000U, 5));
    gfx_fill(c, SIDE_W - 1, y0, 1, ui_h - y0, t->win_border);
    gfx_text(c, 14, y0 + 12, "Lugares", t->win_muted);
    for (int k = 0, row = 0; k < NPLACES; k++) {
        int y = y0 + 36 + row * 30;
        char p[PATH_MAX];
        const char *path = places[k].path ? places[k].path : home();
        if (path[0] == '~') snprintf(p, sizeof p, "%s%s", home(), path + 1); else snprintf(p, sizeof p, "%s", path);
        if (places[k].path && path[0] == '~' && access(p, F_OK) != 0) continue;
        row++;
        bool here = !strcmp(p, cwd);
        ui_zone(6, y, SIDE_W - 12, 28, Z_PLACE, k);
        if (here) gfx_fill(c, 6, y, SIDE_W - 12, 28, t->sel_bg);
        else if (ui_hover(6, y, SIDE_W - 12, 28)) gfx_fill(c, 6, y, SIDE_W - 12, 28, t->hover_bg);
        gfx_icon(c, 16, y + 6, places[k].icon, here ? t->sel_text : t->win_text, t->accent_col);
        gfx_text_fit(c, 40, y + 6, SIDE_W - 52, places[k].name, here ? t->sel_text : t->win_text);
    }
}

static void draw_list(struct canvas *c)
{
    const struct theme *t = &ui_theme;
    int x0 = SIDE_W, y0 = TOOL_H, w = ui_w - SIDE_W;
    int cs = ui_w - 290, cd = ui_w - 180;
    gfx_fill(c, x0, y0, w, HEAD_H, t->win_bg);
    gfx_fill(c, x0, y0 + HEAD_H - 1, w, 1, t->win_border);
    gfx_text(c, x0 + 36, y0 + 5, "Nombre", t->win_muted);
    gfx_text(c, cs, y0 + 5, "Tamaño", t->win_muted);
    gfx_text(c, cd, y0 + 5, "Modificado", t->win_muted);
    int ly = y0 + HEAD_H, rows = list_rows();
    ui_zone(x0, ly, w, rows * ROW_H, Z_LIST, 0);
    struct canvas cc = *c;
    gfx_clip(&cc, x0, ly, w, rows * ROW_H);
    if (!nents) gfx_text(&cc, x0 + 36, ly + 12, "Esta carpeta está vacía.", t->win_muted);
    for (int r = 0; r < rows && top + r < nents; r++) {
        int i = top + r, y = ly + r * ROW_H;
        struct entry *e = &ents[i];
        ui_zone(x0, y, w, ROW_H, Z_ROW, i);
        if (i == sel) gfx_fill(&cc, x0 + 2, y, w - 4, ROW_H, t->sel_bg);
        else if (ui_hover(x0, y, w, ROW_H)) gfx_fill(&cc, x0 + 2, y, w - 4, ROW_H, t->hover_bg);
        uint32_t fg = i == sel ? t->sel_text : t->win_text;
        gfx_icon(&cc, x0 + 12, y + 4, e->dir ? ICON_FOLDER : (e->mode & 0111) ? ICON_TERMINAL : ICON_FILE,
                 e->dir ? 0xfff5c542U : fg, e->dir ? 0xffd19a1aU : t->accent_col);
        if (edit == EDIT_RENAME && i == sel) {
            ui_input(&cc, x0 + 32, y - 1, cs - x0 - 44, edit_buf, edit_all ? -1 : edit_cur, 1);
            if (edit_all) {                     /* all selected, like Explorer: typing replaces it */
                gfx_fill(&cc, x0 + 37, y + 3, gfx_text_w(edit_buf), 17, t->accent_col);
                gfx_text(&cc, x0 + 38, y + 4, edit_buf, t->accent_text);
            }
        }
        else gfx_text_fit(&cc, x0 + 36, y + 4, cs - x0 - 48, e->name, fg);
        char sz[32] = "", dt[32];
        if (!e->dir) fmt_size(sz, sizeof sz, e->size);
        else snprintf(sz, sizeof sz, "Carpeta");
        struct tm tm;
        localtime_r(&e->mtime, &tm);
        strftime(dt, sizeof dt, "%d/%m/%Y %H:%M", &tm);
        gfx_text(&cc, cs, y + 4, sz, i == sel ? fg : t->win_muted);
        gfx_text(&cc, cd, y + 4, dt, i == sel ? fg : t->win_muted);
    }
    if (nents > rows) {                                         /* scroll bar */
        int th = rows * ROW_H * rows / nents, ty = ly + rows * ROW_H * top / nents;
        gfx_fill(c, ui_w - 6, ty, 4, th < 20 ? 20 : th, t->win_muted);
    }
}

static void draw_status(struct canvas *c)
{
    const struct theme *t = &ui_theme;
    int y = ui_h - STAT_H;
    gfx_fill(c, SIDE_W, y, ui_w - SIDE_W, STAT_H, t->dark ? gfx_mix(t->win_bg, 0xff000000U, 40) : gfx_mix(t->win_bg, 0xff000000U, 8));
    gfx_fill(c, SIDE_W, y, ui_w - SIDE_W, 1, t->win_border);
    char s[256];
    if (confirm_del && sel >= 0) {
        snprintf(s, sizeof s, "¿Eliminar «%s»%s?", ents[sel].name, ents[sel].dir ? " y todo su contenido" : "");
        gfx_text_fit(c, SIDE_W + 12, y + 6, ui_w - SIDE_W - 220, s, t->danger);
        ui_zone(ui_w - 200, y + 2, 90, 24, Z_YES, 0);
        ui_button(c, ui_w - 200, y + 2, 90, 24, "Eliminar", ui_hover(ui_w - 200, y + 2, 90, 24), 1);
        ui_zone(ui_w - 104, y + 2, 96, 24, Z_NO, 0);
        ui_button(c, ui_w - 104, y + 2, 96, 24, "Cancelar", ui_hover(ui_w - 104, y + 2, 96, 24), 0);
        return;
    }
    if (status[0]) snprintf(s, sizeof s, "%s", status);
    else if (sel >= 0 && !ents[sel].dir) {
        char sz[32];
        fmt_size(sz, sizeof sz, ents[sel].size);
        snprintf(s, sizeof s, "%d elementos    1 seleccionado: %s", nents, sz);
    } else snprintf(s, sizeof s, "%d elementos", nents);
    gfx_text_fit(c, SIDE_W + 12, y + 6, ui_w - SIDE_W - 24, s, t->win_muted);
}

static const char *menu_items_item[] = { "Abrir", "Abrir una terminal aquí", "Cambiar nombre (F2)", "Eliminar (Supr)", "Nueva carpeta" };
static const char *menu_items_bg[] = { "Nueva carpeta", "Abrir una terminal aquí", "Mostrar / ocultar ocultos", "Actualizar (F5)" };

static void draw_menu(struct canvas *c)
{
    const struct theme *t = &ui_theme;
    const char **items = menu_on_item ? menu_items_item : menu_items_bg;
    int n = menu_on_item ? 5 : 4, w = 230, h = n * 28 + 8;
    if (menu_x + w > ui_w) menu_x = ui_w - w;
    if (menu_y + h > ui_h) menu_y = ui_h - h;
    gfx_shade(c, menu_x + 4, menu_y + h, w, 4, 50);
    gfx_fill(c, menu_x, menu_y, w, h, t->dark ? gfx_mix(t->win_bg, 0xffffffffU, 14) : 0xffffffffU);
    gfx_frame(c, menu_x, menu_y, w, h, t->win_border);
    for (int k = 0; k < n; k++) {
        int y = menu_y + 4 + k * 28;
        ui_zone(menu_x, y, w, 28, Z_MENU, k);
        if (ui_hover(menu_x, y, w, 28)) gfx_fill(c, menu_x + 4, y, w - 8, 28, t->hover_bg);
        gfx_text(c, menu_x + 14, y + 6, items[k], t->win_text);
    }
}

static void draw(struct canvas *c)
{
    if (sel >= 0 && sel < top) top = sel;
    if (sel >= top + list_rows()) top = sel - list_rows() + 1;
    draw_list(c);
    draw_side(c);
    draw_toolbar(c);
    draw_status(c);
    if (menu_open) draw_menu(c);
}

/* ---------------- input ---------------- */

static void menu_action(int k)
{
    menu_open = 0;
    if (menu_on_item) {
        if (k == 0) open_entry(sel);
        else if (k == 1) terminal_here();
        else if (k == 2) start_rename();
        else if (k == 3) confirm_del = 1;
        else new_folder();
    } else {
        if (k == 0) new_folder();
        else if (k == 1) terminal_here();
        else if (k == 2) { hidden = !hidden; load(); }
        else load();
    }
}

static void pointer(int x, int y, int button, int pressed)
{
    if (!button || !pressed) return;
    int arg = 0, z = ui_zone_at(x, y, &arg);
    if (menu_open) { if (z == Z_MENU && button == UI_LEFT) menu_action(arg); else menu_open = 0; return; }
    if (edit && !(z == Z_ROW && arg == sel) && z != Z_PATH) commit_edit();
    if (button == UI_RIGHT) {
        if (z == Z_ROW) sel = arg;
        if (z == Z_ROW || z == Z_LIST) {
            menu_open = 1; menu_on_item = z == Z_ROW; menu_x = x; menu_y = y;
        }
        return;
    }
    if (button != UI_LEFT) return;
    if (z != Z_YES) confirm_del = 0;
    switch (z) {
    case Z_BACK: if (nhist) { nhist--; go(history[nhist], 0); } break;
    case Z_UP: up(); break;
    case Z_HOME: go(home(), 1); break;
    case Z_PATH:
        if (edit != EDIT_PATH) { edit = EDIT_PATH; snprintf(edit_buf, sizeof edit_buf, "%s", cwd); edit_cur = (int)strlen(edit_buf); }
        break;
    case Z_NEWDIR: new_folder(); break;
    case Z_HIDDEN: hidden = !hidden; load(); break;
    case Z_PLACE: go(places[arg].path ? places[arg].path : home(), 1); break;
    case Z_ROW:
        if (click_row == arg && ui_now_ms() - click_ms < 450) { click_row = -1; open_entry(arg); break; }
        sel = arg; click_row = arg; click_ms = ui_now_ms();
        status[0] = 0;
        break;
    case Z_LIST: sel = -1; break;
    case Z_YES:
        if (sel >= 0) {
            if (remove_tree(ents[sel].name) < 0) snprintf(status, sizeof status, "No se pudo eliminar: %s", strerror(errno));
            confirm_del = 0;
            load();
        }
        break;
    }
}

static void edit_key(int code)
{
    if (edit_all && (code == UK_BACKSPACE || code == UK_DELETE)) { edit_buf[0] = 0; edit_cur = 0; edit_all = 0; return; }
    if (code != UK_ENTER && code != UK_ESC) edit_all = 0;
    int n = (int)strlen(edit_buf);
    if (code == UK_ENTER) commit_edit();
    else if (code == UK_ESC) edit = EDIT_NONE;
    else if (code == UK_LEFT && edit_cur > 0) { do edit_cur--; while (edit_cur > 0 && (edit_buf[edit_cur] & 0xc0) == 0x80); }
    else if (code == UK_RIGHT && edit_cur < n) { do edit_cur++; while (edit_cur < n && (edit_buf[edit_cur] & 0xc0) == 0x80); }
    else if (code == UK_HOME) edit_cur = 0;
    else if (code == UK_END) edit_cur = n;
    else if (code == UK_BACKSPACE && edit_cur > 0) {
        int s = edit_cur;
        do s--; while (s > 0 && (edit_buf[s] & 0xc0) == 0x80);
        memmove(edit_buf + s, edit_buf + edit_cur, (size_t)(n - edit_cur + 1));
        edit_cur = s;
    } else if (code == UK_DELETE && edit_cur < n) {
        int e = edit_cur;
        do e++; while (e < n && (edit_buf[e] & 0xc0) == 0x80);
        memmove(edit_buf + edit_cur, edit_buf + e, (size_t)(n - e + 1));
    }
}

static void key(int code)
{
    if (edit) { edit_key(code); return; }
    if (menu_open) { if (code == UK_ESC) menu_open = 0; return; }
    if (confirm_del) {
        if (code == UK_ENTER) pointer(ui_w - 160, ui_h - 14, UI_LEFT, 1);
        else if (code == UK_ESC) confirm_del = 0;
        return;
    }
    int rows = list_rows();
    switch (code) {
    case UK_UP: if (sel > 0) sel--; else if (nents) sel = 0; break;
    case UK_DOWN: if (sel < nents - 1) sel++; break;
    case UK_PGUP: sel = sel - rows < 0 ? 0 : sel - rows; break;
    case UK_PGDN: sel = sel + rows >= nents ? nents - 1 : sel + rows; break;
    case UK_HOME: if (nents) sel = 0; break;
    case UK_END: sel = nents - 1; break;
    case UK_ENTER: open_entry(sel); break;
    case UK_BACKSPACE: up(); break;
    case UK_F2: start_rename(); break;
    case UK_DELETE: if (sel >= 0) confirm_del = 1; break;
    case UK_F5: load(); break;
    case UK_ESC: status[0] = 0; break;
    }
    if (ui_ctrl && code == UK_H) { hidden = !hidden; load(); }
    if (ui_ctrl && code == UK_L) { edit = EDIT_PATH; snprintf(edit_buf, sizeof edit_buf, "%s", cwd); edit_cur = (int)strlen(edit_buf); }
    if (ui_ctrl && ui_shift && code == UK_N) new_folder();
}

static void text(const char *s)
{
    if (ui_ctrl) return;
    if (edit) {
        if (edit_all) { edit_buf[0] = 0; edit_cur = 0; edit_all = 0; }
        size_t n = strlen(edit_buf), m = strlen(s);
        if (n + m >= sizeof edit_buf - 1) return;
        memmove(edit_buf + edit_cur + m, edit_buf + edit_cur, n - (size_t)edit_cur + 1);
        memcpy(edit_buf + edit_cur, s, m);
        edit_cur += (int)m;
        return;
    }
    if (confirm_del || menu_open) return;
    for (int k = 1; k <= nents; k++) {                          /* a letter: the next name with it */
        int i = (sel + k) % nents;
        if (!strncasecmp(ents[i].name, s, strlen(s))) { sel = i; return; }
    }
}

static void scroll(int x, int y, int steps)
{
    (void)x; (void)y;
    int rows = list_rows();
    top += steps * 3;
    if (top > nents - rows) top = nents - rows;
    if (top < 0) top = 0;
    if (sel >= 0 && sel < top) sel = top;
    if (sel >= top + rows) sel = top + rows - 1;
}

static void tick(void)
{
    struct stat st;
    if (!edit && stat(cwd, &st) == 0 && st.st_mtime != dir_mtime) {   /* changed by someone else */
        char keep[256] = "";
        if (sel >= 0) snprintf(keep, sizeof keep, "%s", ents[sel].name);
        load();
        if (keep[0]) select_name(keep);
        ui_redraw();
    }
}

int main(int argc, char **argv)
{
    struct ui_app app = {
        .title = "Archivos", .app_id = "files", .w = 900, .h = 580,
        .draw = draw, .key = key, .text = text, .pointer = pointer, .scroll = scroll, .tick = tick,
    };
    go(argc > 1 ? argv[1] : home(), 0);
    if (!cwd[0]) go("/", 0);
    static char title[PATH_MAX + 16];
    snprintf(title, sizeof title, "%s - Archivos", strrchr(cwd, '/')[1] ? strrchr(cwd, '/') + 1 : cwd);
    app.title = title;
    return ui_run(&app);
}
