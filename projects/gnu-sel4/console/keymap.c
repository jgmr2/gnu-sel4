/*
 * Keyboard decoding: modifiers, dead keys (´ ¨ ` ^ ~), AltGr and terminal sequences over the
 * layouts of layouts.c.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "keymap.h"
#include "layouts.h"

static keymap_send_fn k_send;
static keymap_vt_fn k_vt;
static int cur_layout = LAYOUT_LATAM;

static bool shift_l, shift_r, ctrl, alt, altgr, caps, e0;
static uint16_t dead;       /* 0 or the KD_* dead key waiting for its letter */

void keymap_set_callbacks(keymap_send_fn send_fn, keymap_vt_fn vt_fn)
{
    k_send = send_fn;
    k_vt = vt_fn;
}

void keymap_set_layout(int layout)
{
    if (layout >= 0 && layout < LAYOUT_COUNT) cur_layout = layout;
    dead = 0;
}
int  keymap_get_layout(void) { return cur_layout; }
static int valid(int l) { return l >= 0 && l < LAYOUT_COUNT ? l : LAYOUT_US; }
const char *keymap_layout_code(int l) { return kb_layouts[valid(l)].code; }
const char *keymap_layout_name(int l) { return kb_layouts[valid(l)].name; }
const char *keymap_layout_short(int l) { return kb_layouts[valid(l)].short_name; }
int keymap_layout_by_code(const char *code)
{
    for (int i = 0; i < LAYOUT_COUNT; i++) {      /* no libc in the console driver: by hand */
        const char *a = kb_layouts[i].code, *b = code;
        while (*a && *a == *b) a++, b++;
        if (!*a && (!*b || *b == '\n' || *b == ',')) return i;
    }
    return -1;
}

static void emit(const char *s, size_t n) { if (k_send && n) k_send(s, n); }
static void emit_str(const char *s) { size_t n = 0; while (s[n]) n++; emit(s, n); }

static void emit_utf8(uint32_t cp)
{
    char buf[4];
    if (cp < 0x80) {
        buf[0] = (char)cp;
        emit(buf, 1);
    } else if (cp < 0x800) {
        buf[0] = (char)(0xc0 | (cp >> 6));
        buf[1] = (char)(0x80 | (cp & 0x3f));
        emit(buf, 2);
    } else {
        buf[0] = (char)(0xe0 | (cp >> 12));
        buf[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        buf[2] = (char)(0x80 | (cp & 0x3f));
        emit(buf, 3);
    }
}

/* A dead key and the letter after it: the accented letter, or 0 */
static uint32_t apply_dead(uint16_t d, uint32_t c)
{
    static const char base[] = "aeiouyAEIOUYncNC";
    static const uint16_t comp[5][16] = {
        /*  a     e     i     o     u     y     A     E     I     O     U     Y     n  c  N  C */
        { 0xe1, 0xe9, 0xed, 0xf3, 0xfa, 0xfd, 0xc1, 0xc9, 0xcd, 0xd3, 0xda, 0xdd, 0, 0xe7, 0, 0xc7 },
        { 0xe4, 0xeb, 0xef, 0xf6, 0xfc, 0xff, 0xc4, 0xcb, 0xcf, 0xd6, 0xdc, 0, 0, 0, 0, 0 },
        { 0xe0, 0xe8, 0xec, 0xf2, 0xf9, 0, 0xc0, 0xc8, 0xcc, 0xd2, 0xd9, 0, 0, 0, 0, 0 },
        { 0xe2, 0xea, 0xee, 0xf4, 0xfb, 0, 0xc2, 0xca, 0xce, 0xd4, 0xdb, 0, 0, 0, 0, 0 },
        { 0xe3, 0, 0, 0xf5, 0, 0, 0xc3, 0, 0, 0xd5, 0, 0, 0xf1, 0, 0xd1, 0 },
    };
    for (int i = 0; base[i]; i++)
        if ((uint32_t)base[i] == c) return comp[d - KD_ACUTE][i];
    return 0;
}

/* What a dead key types by itself (before a space or a letter it does not go on) */
static uint32_t dead_alone(uint16_t d)
{
    static const uint16_t latin[5] = { 0xb4, 0xa8, '`', '^', '~' };
    static const uint16_t ascii[5] = { '\'', '"', '`', '^', '~' };
    return (kb_layouts[cur_layout].ascii_dead ? ascii : latin)[d - KD_ACUTE];
}

/* Letters change case with Caps Lock (Latin-1 too: ñ, é, ü...) */
static uint32_t caps_swap(uint32_t cp)
{
    if ((cp >= 'a' && cp <= 'z') || (cp >= 0xe0 && cp <= 0xfe && cp != 0xf7)) return cp - 32;
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 0xc0 && cp <= 0xde && cp != 0xd7)) return cp + 32;
    return cp;
}

static void handle_scancode(uint8_t sc, bool ext, bool up, bool app_cursor)
{
    switch (sc) {
    case 0x2a: if (!ext) shift_l = !up; return;
    case 0x36: shift_r = !up; return;
    case 0x1d: ctrl = !up; return;
    case 0x38: if (ext) altgr = !up; else alt = !up; return;
    case 0x3a: if (!up) caps = !caps; return;
    }
    if (up) return;

    /* Ctrl+Alt+Space toggles US <-> Latam layout */
    if (ctrl && alt && sc == 0x39) {
        keymap_set_layout((cur_layout + 1) % LAYOUT_COUNT);
        return;
    }

    if (ext) {
        const char *s = NULL;
        switch (sc) {
        case 0x48: s = app_cursor ? "\033OA" : "\033[A"; break;
        case 0x50: s = app_cursor ? "\033OB" : "\033[B"; break;
        case 0x4d: s = app_cursor ? "\033OC" : "\033[C"; break;
        case 0x4b: s = app_cursor ? "\033OD" : "\033[D"; break;
        case 0x47: s = app_cursor ? "\033OH" : "\033[H"; break;
        case 0x4f: s = app_cursor ? "\033OF" : "\033[F"; break;
        case 0x49: s = "\033[5~"; break;
        case 0x51: s = "\033[6~"; break;
        case 0x52: s = "\033[2~"; break;
        case 0x53: s = "\033[3~"; break;
        case 0x1c: s = "\r"; break;
        case 0x35: s = "/"; break;
        }
        if (s) emit_str(s);
        return;
    }

    /* Alt+F1..F4 switches virtual consoles 0..3 */
    if (alt && sc >= 0x3b && sc <= 0x3e) {
        if (k_vt) k_vt(sc - 0x3b);
        return;
    }

    static const char *const fkeys[12] = {
        "\033OP", "\033OQ", "\033OR", "\033OS", "\033[15~", "\033[17~",
        "\033[18~", "\033[19~", "\033[20~", "\033[21~", "\033[23~", "\033[24~",
    };
    if (sc >= 0x3b && sc <= 0x44) { emit_str(fkeys[sc - 0x3b]); return; }
    if (sc == 0x57 || sc == 0x58) { emit_str(fkeys[10 + sc - 0x57]); return; }

    bool shift = shift_l || shift_r;
    const struct kb_layout *L = &kb_layouts[cur_layout];
    uint32_t cp = 0;
    if (sc >= KB_KEYS) return;
    if (altgr && L->altgr[sc]) cp = L->altgr[sc];
    else cp = (shift ? L->shift : L->norm)[sc];
    if (!cp) return;

    if (cp >= KD_ACUTE && cp <= KD_TILDE) {
        if (dead) {                         /* the same dead key twice: the accent by itself */
            emit_utf8(dead_alone(dead));
            dead = 0;
            return;
        }
        dead = (uint16_t)cp;
        return;
    }

    if (caps) cp = caps_swap(cp);

    if (dead) {
        uint32_t comb = apply_dead(dead, cp);
        uint16_t prev = dead;
        dead = 0;
        if (comb) { emit_utf8(comb); return; }
        emit_utf8(dead_alone(prev));
        if (cp == ' ') return;
    }

    if (ctrl && cp < 128) {
        uint32_t c = cp;
        if (c >= 'a' && c <= 'z') c -= 'a' - 1;
        else if (c >= 'A' && c <= 'Z') c -= 'A' - 1;
        else if (c == ' ' || c == '2' || c == '@') c = 0;
        else if (c == '[' || c == '3') c = 27;
        else if (c == '\\' || c == '4') c = 28;
        else if (c == ']' || c == '5') c = 29;
        else if (c == '6' || c == '^') c = 30;
        else if (c == '/' || c == '-' || c == '_' || c == '7') c = 31;
        else if (c == '8' || c == '?') c = 127;
        if (alt) emit("\033", 1);
        char b = (char)c;
        emit(&b, 1);
        return;
    }
    if (alt) emit("\033", 1);
    emit_utf8(cp);
}

void keymap_ps2_scancode(uint8_t sc, bool app_cursor)
{
    if (sc == 0xe0) { e0 = true; return; }
    bool up = sc & 0x80, ext = e0;
    e0 = false;
    handle_scancode(sc & 0x7f, ext, up, app_cursor);
}

void keymap_evdev_key(uint16_t code, int32_t value, bool app_cursor)
{
    bool up = (value == 0);
    if (code <= 0x58) {
        handle_scancode((uint8_t)code, false, up, app_cursor);
        return;
    }
    uint8_t sc = 0;
    switch (code) {
    case 96:  sc = 0x1c; break; /* KEY_KPENTER */
    case 97:  sc = 0x1d; break; /* KEY_RIGHTCTRL */
    case 98:  sc = 0x35; break; /* KEY_KPSLASH */
    case 100: sc = 0x38; break; /* KEY_RIGHTALT (AltGr) */
    case 102: sc = 0x47; break; /* KEY_HOME */
    case 103: sc = 0x48; break; /* KEY_UP */
    case 104: sc = 0x49; break; /* KEY_PAGEUP */
    case 105: sc = 0x4b; break; /* KEY_LEFT */
    case 106: sc = 0x4d; break; /* KEY_RIGHT */
    case 107: sc = 0x4f; break; /* KEY_END */
    case 108: sc = 0x50; break; /* KEY_DOWN */
    case 109: sc = 0x51; break; /* KEY_PAGEDOWN */
    case 110: sc = 0x52; break; /* KEY_INSERT */
    case 111: sc = 0x53; break; /* KEY_DELETE */
    }
    if (sc) handle_scancode(sc, true, up, app_cursor);
}
