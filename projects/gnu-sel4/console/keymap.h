/*
 * Keyboard layouts (US and Latin American) + PS/2 Set 1 / Linux evdev decoding.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef CONSOLE_KEYMAP_H
#define CONSOLE_KEYMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { LAYOUT_US = 0, LAYOUT_LATAM = 1 };

typedef void (*keymap_send_fn)(const char *s, size_t n);
typedef void (*keymap_vt_fn)(int vt);

void keymap_set_callbacks(keymap_send_fn send_fn, keymap_vt_fn vt_fn);
void keymap_set_layout(int layout);
int  keymap_get_layout(void);

/* PS/2 Set 1 scancode byte (handles 0xe0 prefix internally) */
void keymap_ps2_scancode(uint8_t sc, bool app_cursor);

/* Linux evdev keycode (virtio-input): pressed=1, released=0, repeat=2 */
void keymap_evdev_key(uint16_t code, int32_t value, bool app_cursor);

#endif
