/*
 * The keyboard layout tables keymap.c types with (layouts.c).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef CONSOLE_LAYOUTS_H
#define CONSOLE_LAYOUTS_H

#include <stdint.h>
#include "keymap.h"

#define KB_KEYS 128

/* dead keys: the accent goes on the next letter */
enum { KD_ACUTE = 0x0101, KD_DIAER, KD_GRAVE, KD_CIRC, KD_TILDE };

struct kb_layout {
    const char *code, *name, *short_name;
    const uint16_t *norm, *shift, *altgr;
    int ascii_dead;             /* a dead key then space types ' " ` ^ ~ rather than ´ ¨ ` ^ ~ */
};

extern const struct kb_layout kb_layouts[LAYOUT_COUNT];

#endif
