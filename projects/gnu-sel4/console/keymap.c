/*
 * US & Latin American (latam) keyboard layouts with dead keys (´, ¨) and AltGr.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "keymap.h"

static keymap_send_fn k_send;
static keymap_vt_fn k_vt;
static int cur_layout = LAYOUT_LATAM;

static bool shift_l, shift_r, ctrl, alt, altgr, caps, e0;
static uint8_t dead;        /* 0 = none, 1 = acute (´), 2 = diaeresis (¨) */

void keymap_set_callbacks(keymap_send_fn send_fn, keymap_vt_fn vt_fn)
{
    k_send = send_fn;
    k_vt = vt_fn;
}

void keymap_set_layout(int layout) { cur_layout = layout ? LAYOUT_LATAM : LAYOUT_US; dead = 0; }
int  keymap_get_layout(void) { return cur_layout; }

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

/* US layout (Set 1 scancodes 0..0x57) */
static const uint16_t us_norm[128] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 127, '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\r', 0, 'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\', 'z', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0, 0, '\\',
};
static const uint16_t us_shift[128] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 127, '\t',
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\r', 0, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0, 0, '|',
};

/* Latin American layout: 0x0101 = dead acute (´), 0x0102 = dead diaeresis (¨) */
#define DEAD_ACUTE 0x0101
#define DEAD_DIAER 0x0102
static const uint16_t la_norm[128] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '\'', 0xbf /* ¿ */, 127, '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', DEAD_ACUTE, '+', '\r', 0, 'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', 0xf1 /* ñ */, '{', '|', 0, '}', 'z', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '-', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0, 0, '<',
};
static const uint16_t la_shift[128] = {
    0, 27, '!', '"', '#', '$', '%', '&', '/', '(', ')', '=', '?', 0xa1 /* ¡ */, 127, '\t',
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', DEAD_DIAER, '*', '\r', 0, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', 0xd1 /* Ñ */, '[', 0xb0 /* ° */, 0, ']', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', ';', ':', '_', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0, 0, '>',
};
static const uint16_t la_altgr[128] = {
    0, 0, 0, '@', 0, 0, 0, 0, 0, 0, 0, 0, '\\', 0, 0, 0,
    '@', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, '~', 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, '^', 0xac /* ¬ */, 0, '`', 0, 0, 0, 0,
    0, 0, 0, 0, 0, '\\', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static uint32_t apply_dead(uint8_t d, uint32_t c)
{
    if (d == 1) {
        switch (c) {
        case 'a': return 0xe1; case 'e': return 0xe9; case 'i': return 0xed;
        case 'o': return 0xf3; case 'u': return 0xfa;
        case 'A': return 0xc1; case 'E': return 0xc9; case 'I': return 0xcd;
        case 'O': return 0xd3; case 'U': return 0xda;
        case ' ': return '\'';
        }
    } else if (d == 2) {
        switch (c) {
        case 'u': return 0xfc; case 'U': return 0xdc;
        case ' ': return '"';
        }
    }
    return 0;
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
        keymap_set_layout(cur_layout == LAYOUT_LATAM ? LAYOUT_US : LAYOUT_LATAM);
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
    uint16_t cp = 0;
    if (cur_layout == LAYOUT_LATAM) {
        if (altgr && la_altgr[sc]) cp = la_altgr[sc];
        else cp = (shift ? la_shift : la_norm)[sc];
    } else {
        cp = (shift ? us_shift : us_norm)[sc];
    }
    if (!cp) return;

    if (cp == DEAD_ACUTE) { dead = 1; return; }
    if (cp == DEAD_DIAER) { dead = 2; return; }

    if (caps) {
        if (!shift && ((cp >= 'a' && cp <= 'z') || cp == 0xf1)) cp = (cp == 0xf1) ? 0xd1 : cp - 32;
        else if (shift && ((cp >= 'A' && cp <= 'Z') || cp == 0xd1)) cp = (cp == 0xd1) ? 0xf1 : cp + 32;
    }

    if (dead) {
        uint32_t comb = apply_dead(dead, cp);
        uint8_t prev = dead;
        dead = 0;
        if (comb) { emit_utf8(comb); return; }
        emit_utf8(prev == 1 ? 0xb4 : 0xa8);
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
