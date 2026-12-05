/*
 * theme: the desktop's look (see theme.h).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "theme.h"
#include "gfx.h"
#include "keymap.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const struct { const char *name; uint32_t col; } accents[THEME_ACCENTS] = {
    { "Azul", 0xff3b82f6U }, { "Verde", 0xff22c55eU }, { "Morado", 0xff8b5cf6U },
    { "Naranja", 0xfff97316U }, { "Rojo", 0xffef4444U }, { "Turquesa", 0xff14b8a6U },
};

static const struct { const char *name; uint32_t top, bottom; } walls[THEME_WALLPAPERS] = {
    { "Amanecer", 0xff1e3a8aU, 0xff7c3aedU }, { "Bosque", 0xff064e3bU, 0xff65a30dU },
    { "Atardecer", 0xff9a3412U, 0xfffbbf24U }, { "Océano", 0xff0c4a6eU, 0xff22d3eeU },
    { "Grafito", 0xff1f2937U, 0xff4b5563U },
};

const char *theme_accent_name(int i) { return i >= 0 && i < THEME_ACCENTS ? accents[i].name : "?"; }
const char *theme_wallpaper_name(int i) { return i >= 0 && i < THEME_WALLPAPERS ? walls[i].name : "?"; }
uint32_t theme_accent_color(int i) { return accents[i >= 0 && i < THEME_ACCENTS ? i : 0].col; }

void theme_defaults(struct theme *t)
{
    memset(t, 0, sizeof *t);
    t->dark = 1;
    t->accent = 0;
    t->wallpaper = 0;
    t->tiling = 0;
    t->gaps = 6;
    t->kb[0] = LAYOUT_LATAM;
    t->kb[1] = LAYOUT_US;
    t->nkb = 2;
    theme_apply(t);
}

void theme_apply(struct theme *t)
{
    if (t->accent < 0 || t->accent >= THEME_ACCENTS) t->accent = 0;
    if (t->wallpaper < 0 || t->wallpaper >= THEME_WALLPAPERS) t->wallpaper = 0;
    if (t->gaps < 0 || t->gaps > 32) t->gaps = 6;
    if (t->nkb < 1 || t->nkb > THEME_MAX_KB) { t->kb[0] = LAYOUT_LATAM; t->nkb = 1; }
    uint32_t a = accents[t->accent].col;
    t->wall_top = walls[t->wallpaper].top;
    t->wall_bottom = walls[t->wallpaper].bottom;
    t->accent_col = a;
    t->accent_text = 0xffffffffU;
    t->danger = 0xffe81123U;
    if (t->dark) {
        t->panel = 0xff1b1d23U;          t->panel_hover = 0xff2c2f38U;
        t->panel_active = 0xff383c47U;   t->panel_text = 0xffeef0f4U;    t->panel_muted = 0xff9aa1adU;
        t->win_bg = 0xff23262eU;         t->win_text = 0xffe6e8ecU;      t->win_muted = 0xff9aa1adU;
        t->win_border = 0xff3a3f4bU;
        t->title_inactive = 0xff2b2e36U; t->title_text_inactive = 0xff9aa1adU;
        t->input_bg = 0xff1a1c22U;       t->input_border = 0xff4b5160U;
        t->button_bg = 0xff353a45U;      t->button_text = 0xffeef0f4U;
        t->hover_bg = 0xff30343eU;
    } else {
        t->panel = 0xfff3f4f6U;          t->panel_hover = 0xffe2e5eaU;
        t->panel_active = 0xffd4d8dfU;   t->panel_text = 0xff1f2329U;    t->panel_muted = 0xff5f6672U;
        t->win_bg = 0xfffafafbU;         t->win_text = 0xff1f2329U;      t->win_muted = 0xff6b7280U;
        t->win_border = 0xffc9ced6U;
        t->title_inactive = 0xffe9ebefU; t->title_text_inactive = 0xff6b7280U;
        t->input_bg = 0xffffffffU;       t->input_border = 0xffb8bec8U;
        t->button_bg = 0xffe4e7ecU;      t->button_text = 0xff1f2329U;
        t->hover_bg = 0xffeceef2U;
    }
    t->title_active = gfx_mix(t->dark ? 0xff23262eU : 0xffffffffU, a, t->dark ? 90 : 60);
    t->title_text = t->dark ? 0xffffffffU : 0xff111318U;
    t->sel_bg = gfx_mix(t->win_bg, a, 110);
    t->sel_text = t->dark ? 0xffffffffU : 0xff0b0d10U;
}

static void parse(struct theme *t, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "theme")) t->dark = strncmp(v, "light", 5) != 0;
        else if (!strcmp(k, "accent")) t->accent = atoi(v);
        else if (!strcmp(k, "wallpaper")) t->wallpaper = atoi(v);
        else if (!strcmp(k, "layout")) t->tiling = !strncmp(v, "tiling", 6);
        else if (!strcmp(k, "gaps")) t->gaps = atoi(v);
        else if (!strcmp(k, "keyboards")) {
            int n = 0;
            for (const char *p = v; *p && n < THEME_MAX_KB; ) {
                int l = keymap_layout_by_code(p);
                int dup = 0;
                for (int i = 0; i < n; i++) dup |= t->kb[i] == l;
                if (l >= 0 && !dup) t->kb[n++] = l;
                const char *comma = strchr(p, ',');
                if (!comma) break;
                p = comma + 1;
            }
            if (n) t->nkb = n;
        }
    }
    fclose(f);
}

static int user_path(char *out, size_t n, int make_dirs)
{
    const char *home = getenv("HOME");
    if (!home || !*home) return -ENOENT;
    if (make_dirs) {
        snprintf(out, n, "%s/.config", home);
        mkdir(out, 0755);
        snprintf(out, n, "%s/.config/gnu-sel4", home);
        mkdir(out, 0755);
    }
    snprintf(out, n, "%s/.config/gnu-sel4/desktop.conf", home);
    return 0;
}

void theme_load(struct theme *t)
{
    theme_defaults(t);
    parse(t, "/etc/desktop.conf");
    char p[256];
    if (user_path(p, sizeof p, 0) == 0) parse(t, p);
    theme_apply(t);
}

int theme_save(const struct theme *t)
{
    char p[256], tmp[272];
    if (user_path(p, sizeof p, 1) < 0) return -ENOENT;
    snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *f = fopen(tmp, "w");
    if (!f) return -errno;
    fprintf(f, "# GNU/seL4 desktop (written by Configuracion)\ntheme=%s\naccent=%d\nwallpaper=%d\nlayout=%s\ngaps=%d\nkeyboards=",
            t->dark ? "dark" : "light", t->accent, t->wallpaper, t->tiling ? "tiling" : "floating", t->gaps);
    for (int i = 0; i < t->nkb; i++) fprintf(f, "%s%s", i ? "," : "", keymap_layout_code(t->kb[i]));
    fputc('\n', f);
    if (fclose(f) != 0) return -errno;
    return rename(tmp, p) == 0 ? 0 : -errno;
}

/* A hash of the user's file: ext2 keeps whole seconds, so two quick changes of the same size
 * would look alike by mtime */
long theme_stamp(void)
{
    char p[256], buf[512];
    if (user_path(p, sizeof p, 0) < 0) return 0;
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    unsigned long h = 1469598103UL;
    for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)buf[i]) * 16777619UL;
    return (long)(h | 1);
}
