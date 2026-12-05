/*
 * The window manager: stacking, focus, placement, maximize, snap, and the i3-like tiling
 * (one window fills the screen; with more, the first takes the left half and the others
 * share the right one).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "compositor.h"
#include <string.h>

enum { CF_MAX = 1, CF_TILED = 2, CF_ACTIVE = 4 };

static void work_area(const struct comp *c, int *x, int *y, int *w, int *h)
{
    *x = 0;
    *y = 0;
    *w = c->fb_w;
    *h = c->fb_h - TASKBAR_H;
}

bool wm_tiled(const struct comp *c, const struct comp_window *w)
{
    return c->th.tiling && !w->floating && !w->maximized;
}

static bool visible(const struct comp_window *w) { return w->used && w->mapped && !w->minimized; }

int wm_count(const struct comp *c)
{
    int n = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) n += c->wins[i].used && c->wins[i].mapped;
    return n;
}

enum gfx_icon wm_icon(const struct comp_window *w)
{
    if (!strcmp(w->app_id, "wlterm")) return ICON_TERMINAL;
    if (!strcmp(w->app_id, "files")) return ICON_FOLDER;
    if (!strcmp(w->app_id, "settings")) return ICON_GEAR;
    if (!strcmp(w->app_id, "editor")) return ICON_EDIT;
    return ICON_WINDOWS;
}

void wm_client_rect(const struct comp_window *w, int *x, int *y, int *cw, int *ch)
{
    *x = w->x + 1;
    *y = w->y + TITLE_H;
    *cw = w->w - 2;
    *ch = w->h - TITLE_H - 1;
}

/* ---------------- stacking ---------------- */

static void z_remove(struct comp *c, int i)
{
    int k = 0;
    for (int j = 0; j < c->nz; j++)
        if (c->z[j] != i) c->z[k++] = c->z[j];
    c->nz = k;
}

static void z_top(struct comp *c, int i)
{
    z_remove(c, i);
    c->z[c->nz++] = i;
}

/* the topmost window still on screen, but `skip` */
static int top_visible(const struct comp *c, int skip)
{
    for (int j = c->nz - 1; j >= 0; j--)
        if (c->z[j] != skip && visible(&c->wins[c->z[j]])) return c->z[j];
    return -1;
}

int wm_at(const struct comp *c, int x, int y)
{
    /* the order they are drawn in, from the top: free windows above tiled ones */
    for (int pass = 0; pass < 2; pass++)
        for (int j = c->nz - 1; j >= 0; j--) {
            const struct comp_window *w = &c->wins[c->z[j]];
            if (!visible(w) || wm_tiled(c, w) != (pass == 1)) continue;
            int g = wm_tiled(c, w) || w->maximized ? 0 : EDGE_GRIP;
            if (x >= w->x - g && x < w->x + w->w + g && y >= w->y - g && y < w->y + w->h + g)
                return c->z[j];
        }
    return -1;
}

enum hit wm_hit(const struct comp *c, int i, int x, int y, int *edges)
{
    const struct comp_window *w = &c->wins[i];
    *edges = 0;
    if (!wm_tiled(c, w) && !w->maximized) {
        if (x < w->x + 3) *edges |= EDGE_L;
        if (x >= w->x + w->w - 3) *edges |= EDGE_R;
        if (y < w->y + 3) *edges |= EDGE_T;
        if (y >= w->y + w->h - 3) *edges |= EDGE_B;
        if (*edges) return HIT_EDGE;
    }
    if (x < w->x || x >= w->x + w->w || y < w->y || y >= w->y + w->h) return HIT_NONE;
    if (y < w->y + TITLE_H) {
        int r = w->x + w->w - x;
        if (r <= 46) return HIT_CLOSE;
        if (r <= 92) return HIT_MAX;
        if (r <= 138) return HIT_MIN;
        return HIT_TITLE;
    }
    return HIT_CLIENT;
}

/* ---------------- life ---------------- */

int wm_new(struct comp *c, struct comp_surface *s)
{
    int i = 0;
    while (i < MAX_WINDOWS && c->wins[i].used) i++;
    if (i == MAX_WINDOWS) return -1;
    struct comp_window *w = &c->wins[i];
    memset(w, 0, sizeof *w);
    w->used = true;
    w->surf = s;
    w->seq = ++c->seq;
    int ax, ay, aw, ah;
    work_area(c, &ax, &ay, &aw, &ah);
    int k = (int)(w->seq % 8);
    w->w = aw - 160 < 820 ? aw - 160 : 820;
    w->h = ah - 100 < 540 ? ah - 100 : 540;
    w->x = (aw - w->w) / 2 - 105 + k * 30;
    w->y = (ah - w->h) / 2 - 75 + k * 22;
    if (w->x < 0) w->x = 0;
    if (w->y < 0) w->y = 0;
    w->rx = w->x; w->ry = w->y; w->rw = w->w; w->rh = w->h;
    return i;
}

/* A free window's frame around the size its program chose, centred (a little cascaded) */
static void fit_to_buffer(struct comp *c, struct comp_window *w)
{
#ifdef WEBDESK
    if (!w->surf || !w->surf->px) return;
    int bw = w->surf->w, bh = w->surf->h;
#else
    struct wl_shm_buffer *b = w->surf && w->surf->buf_res ? wl_shm_buffer_get(w->surf->buf_res) : NULL;
    if (!b) return;
    int bw = wl_shm_buffer_get_width(b), bh = wl_shm_buffer_get_height(b);
#endif
    int ax, ay, aw, ah;
    work_area(c, &ax, &ay, &aw, &ah);
    w->w = bw + 2 < aw ? bw + 2 : aw;
    w->h = bh + TITLE_H + 1 < ah ? bh + TITLE_H + 1 : ah;
    int k = (int)(w->seq % 6) - 2;
    w->x = ax + (aw - w->w) / 2 + k * 28;
    w->y = ay + (ah - w->h) / 2 + k * 22;
    if (w->x < ax) w->x = ax;
    if (w->y < ay) w->y = ay;
    if (w->x + w->w > ax + aw) w->x = ax + aw - w->w;
    if (w->y + w->h > ay + ah) w->y = ay + ah - w->h;
    w->rx = w->x; w->ry = w->y; w->rw = w->w; w->rh = w->h;
    wm_client_rect(w, &ax, &ay, &w->cfg_w, &w->cfg_h);   /* what it already has */
    if (w->cfg_w != bw || w->cfg_h != bh) w->cfg_w = -1;   /* too big for the screen: tell it */
}

void wm_map(struct comp *c, int i)
{
    struct comp_window *w = &c->wins[i];
    if (w->cfg_w == 0 && !wm_tiled(c, w)) fit_to_buffer(c, w);
    w->mapped = true;
    z_top(c, i);
    wm_layout(c);
    wm_focus(c, i);
}

void wm_remove(struct comp *c, int i)
{
    struct comp_window *w = &c->wins[i];
    if (!w->used) return;
    bool was_mapped = w->mapped;
    z_remove(c, i);
    w->used = w->mapped = false;
    if (c->ptr_win == i) c->ptr_win = -1;
    if (c->grab_win == i) c->grab_win = -1;
    if (c->hover_win == i) c->hover_win = -1;
    if (c->drag_win == i) c->drag = 0;
    if (c->focus == i) {
        c->focus = -1;
        int next = top_visible(c, -1);
        if (next >= 0) wm_focus(c, next);
    }
    if (was_mapped) wm_layout(c);
    c->dirty = true;
}

void wm_focus(struct comp *c, int i)
{
    if (i >= 0 && !c->wins[i].used) i = -1;
    if (i >= 0) {
        if (c->wins[i].minimized) {
            c->wins[i].minimized = false;
            wm_layout(c);
        }
        z_top(c, i);
    }
    if (c->focus != i) {
        int old = c->focus;
        c->focus = i;
        proto_kbd_focus(c, old, i);
        if (old >= 0 && c->wins[old].used) wm_configure(c, old);
        if (i >= 0) wm_configure(c, i);
    }
    c->dirty = true;
}

void wm_minimize(struct comp *c, int i)
{
    if (i < 0 || !c->wins[i].used) return;
    c->wins[i].minimized = true;
    if (c->focus == i) wm_focus(c, top_visible(c, i));
    wm_layout(c);
}

static void save_geometry(struct comp_window *w)
{
    if (w->maximized || w->snap) return;
    w->rx = w->x; w->ry = w->y; w->rw = w->w; w->rh = w->h;
}

static void restore_geometry(struct comp_window *w)
{
    w->x = w->rx; w->y = w->ry; w->w = w->rw; w->h = w->rh;
}

void wm_toggle_max(struct comp *c, int i)
{
    if (i < 0 || !c->wins[i].used) return;
    struct comp_window *w = &c->wins[i];
    if (w->maximized) {
        w->maximized = false;
        if (!w->snap) restore_geometry(w);
    } else {
        save_geometry(w);
        w->maximized = true;
    }
    wm_focus(c, i);
    wm_layout(c);
}

void wm_snap(struct comp *c, int i, int side)
{
    if (i < 0 || !c->wins[i].used) return;
    struct comp_window *w = &c->wins[i];
    if (side) {
        save_geometry(w);
        w->snap = side;
        w->maximized = false;
    } else {
        if (w->snap || w->maximized) restore_geometry(w);
        w->snap = 0;
        w->maximized = false;
    }
    wm_layout(c);
}

void wm_close(struct comp *c, int i)
{
#ifdef WEBDESK
    if (i >= 0 && c->wins[i].used) proto_close(c, i);
#else
    if (i >= 0 && c->wins[i].used && c->wins[i].toplevel) xdg_toplevel_send_close(c->wins[i].toplevel);
#endif
}

/* Alt+Tab: the window at the bottom comes up, so repeating it goes through them all */
void wm_cycle(struct comp *c)
{
    for (int j = 0; j < c->nz; j++) {
        int i = c->z[j];
        if (c->wins[i].used && c->wins[i].mapped && i != c->focus) { wm_focus(c, i); return; }
    }
}

void wm_show_desktop(struct comp *c)
{
    bool any = false;
    for (int i = 0; i < MAX_WINDOWS; i++) any |= visible(&c->wins[i]);
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (c->wins[i].used && c->wins[i].mapped) c->wins[i].minimized = any;
    if (any) wm_focus(c, -1);
    else wm_focus(c, top_visible(c, -1));
    wm_layout(c);
}

/* ---------------- layout ---------------- */

/* the tiled windows in tiling order (creation order, which Super+Shift+arrows changes) */
static int tiled_list(const struct comp *c, int *out)
{
    int n = 0;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (visible(&c->wins[i]) && wm_tiled(c, &c->wins[i])) out[n++] = i;
    for (int a = 1; a < n; a++)
        for (int b = a; b > 0 && c->wins[out[b]].seq < c->wins[out[b - 1]].seq; b--) {
            int t = out[b]; out[b] = out[b - 1]; out[b - 1] = t;
        }
    return n;
}

void wm_swap(struct comp *c, int i, int dir)
{
    int list[MAX_WINDOWS], n = tiled_list(c, list);
    for (int k = 0; k < n; k++)
        if (list[k] == i && k + dir >= 0 && k + dir < n) {
            uint32_t t = c->wins[i].seq;
            c->wins[i].seq = c->wins[list[k + dir]].seq;
            c->wins[list[k + dir]].seq = t;
            wm_layout(c);
            return;
        }
}

static void place(struct comp_window *w, int x, int y, int ww, int hh)
{
    w->x = x; w->y = y; w->w = ww; w->h = hh;
}

void wm_layout(struct comp *c)
{
    int ax, ay, aw, ah;
    work_area(c, &ax, &ay, &aw, &ah);
    for (int i = 0; i < MAX_WINDOWS; i++) {
        struct comp_window *w = &c->wins[i];
        if (!visible(w) || wm_tiled(c, w)) continue;
        if (w->maximized) place(w, ax, ay, aw, ah);
        else if (w->snap) place(w, w->snap < 0 ? ax : ax + aw / 2, ay, aw / 2, ah);
    }
    int list[MAX_WINDOWS], n = tiled_list(c, list), g = c->th.gaps;
    if (n == 1) {
        place(&c->wins[list[0]], ax + g, ay + g, aw - 2 * g, ah - 2 * g);
    } else if (n > 1) {
        int mw = (aw - 3 * g) / 2;
        place(&c->wins[list[0]], ax + g, ay + g, mw, ah - 2 * g);
        int sx = ax + 2 * g + mw, sw = aw - 3 * g - mw;
        int each = (ah - g * n) / (n - 1);
        for (int k = 1; k < n; k++) {
            int y = ay + g + (k - 1) * (each + g);
            int h = k == n - 1 ? ah - g - y : each;
            place(&c->wins[list[k]], sx, y, sw, h);
        }
    }
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (visible(&c->wins[i])) wm_configure(c, i);
    c->dirty = true;
}

void wm_configure(struct comp *c, int i)
{
    struct comp_window *w = &c->wins[i];
    if (!w->toplevel || !w->xdg_surf) return;
    int x, y, cw, ch;
    wm_client_rect(w, &x, &y, &cw, &ch);
    if (cw < 64) cw = 64;
    if (ch < 32) ch = 32;
    int flags = (w->maximized ? CF_MAX : 0) | (wm_tiled(c, w) ? CF_TILED : 0) | (c->focus == i ? CF_ACTIVE : 0);
    if (cw == w->cfg_w && ch == w->cfg_h && flags == w->cfg_flags) return;
    w->cfg_w = cw;
    w->cfg_h = ch;
    w->cfg_flags = flags;
    proto_configure(c, i, cw, ch, flags);
}
