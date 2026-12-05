/*
 * fbcon: the GNU/seL4 graphical console. To the rest of the system it is the
 * sDDF "serial driver" (same queues as the UART), so posix_server's terminal
 * and switching to the VM console work the same; plus shared fbcon_ipc for
 * /dev/fb0, /dev/input/event0..1, virtual consoles, and Latam/US keymaps.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdbool.h>
#include <stdint.h>
#include <microkit.h>
#include <sddf/serial/queue.h>
#include <sddf/serial/config.h>
#include <sel4posix/fbcon_ipc.h>
#include "term.h"
#include "keymap.h"
#include "font_spleen.h"
#ifdef __aarch64__
#include "vinput.h"
#endif

__attribute__((__section__(".serial_driver_config"))) serial_driver_config_t config;

/* Regions and resources (meta.py) */
uintptr_t fb_base;                  /* linear framebuffer */
uintptr_t fb_regs;                  /* bochs-display MMIO registers */
uintptr_t fb_ipc_vaddr;             /* struct fbcon_ipc shared with posix_server */
#ifdef __aarch64__
uintptr_t fb_ecam;                  /* bochs-display PCIe ECAM config page */
uintptr_t input_mmio;               /* virtio-mmio page 0x0a000000 */
uintptr_t input_dma;                /* 64 KiB DMA region at INPUT_DMA_PADDR */
#define INPUT_DMA_PADDR 0x58000000ULL
#endif

#define KBD_IRQ_CH    10
#define MOUSE_IRQ_CH  11
#define SERVER_CH     12
#define IOPORT_DATA   0             /* 0x60 */
#define IOPORT_CMD    1             /* 0x64 */

#ifndef FB_W
#define FB_W 1280
#define FB_H 800
#endif
#ifndef FB_STRIDE
#define FB_STRIDE FB_W
#endif
#ifndef FONT_SCALE
#define FONT_SCALE 1
#endif

static serial_queue_handle_t rx_q, tx_q;
static struct fbcon_ipc *fb_ipc;

/* ---------------- screen ---------------- */

enum { VBE_XRES = 1, VBE_YRES, VBE_BPP, VBE_ENABLE, VBE_BANK, VBE_VIRT_W, VBE_VIRT_H, VBE_XOFF, VBE_YOFF };
static void vbe(int i, uint16_t v) { *(volatile uint16_t *)(fb_regs + 0x500 + 2 * i) = v; }

static void display_init(void)
{
#ifdef FB_LINEAR
    for (size_t i = 0; i < (size_t)FB_STRIDE * FB_H; i++) ((volatile uint32_t *)fb_base)[i] = 0;
    return;
#endif
#ifdef __aarch64__
    if (fb_ecam) {
        volatile uint32_t *cfg32 = (volatile uint32_t *)fb_ecam;
        volatile uint16_t *cfg16 = (volatile uint16_t *)fb_ecam;
        uint32_t bar0 = cfg32[0x10 / 4];
        cfg32[0x10 / 4] = 0x10000000U;
        if ((bar0 & 0x6U) == 0x4U) cfg32[0x14 / 4] = 0;
        cfg32[0x18 / 4] = 0x11000000U;      /* BAR2: MMIO registers */
        cfg16[0x04 / 2] = 0x0002;           /* Command: Memory Space Enable */
        __asm__ volatile("dsb sy" ::: "memory");
    }
#endif
    vbe(VBE_ENABLE, 0);
    vbe(VBE_XRES, FB_W);
    vbe(VBE_YRES, FB_H);
    vbe(VBE_BPP, 32);
    vbe(VBE_VIRT_W, FB_W);
    vbe(VBE_VIRT_H, FB_H);
    vbe(VBE_XOFF, 0);
    vbe(VBE_YOFF, 0);
    vbe(VBE_ENABLE, 0x01 | 0x40);
}

static const uint8_t *glyph(uint32_t ch)
{
    int lo = 0, hi = FONT_N - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (font_cp[mid] == ch) return font_bits[mid];
        if (font_cp[mid] < ch) lo = mid + 1; else hi = mid - 1;
    }
    return ch == '?' ? font_bits[0] : glyph('?');
}

void fb_draw_cell(int col, int row, uint32_t ch, uint32_t fg, uint32_t bg, int attrs)
{
    if (fb_ipc && fb_ipc->fb_owner) return;
    if ((attrs & ATTR_REVERSE) ^ ((attrs & ATTR_CURSOR) ? ATTR_REVERSE : 0)) {
        uint32_t t = fg; fg = bg; bg = t;
    }
    const uint8_t *g = glyph(ch);
    volatile uint32_t *p = (volatile uint32_t *)fb_base + (size_t)row * FONT_H * FONT_SCALE * FB_STRIDE
                         + (size_t)col * FONT_W * FONT_SCALE;
    for (int y = 0; y < FONT_H * FONT_SCALE; y++, p += FB_STRIDE) {
        uint8_t bits = g[y / FONT_SCALE];
        if ((attrs & ATTR_UNDERLINE) && y / FONT_SCALE == FONT_H - 1) bits = 0xff;
        for (int x = 0; x < FONT_W * FONT_SCALE; x++) p[x] = (bits & (0x80 >> (x / FONT_SCALE))) ? fg : bg;
    }
}

/* ---------------- sDDF queues ---------------- */

static bool rx_sent;

static void send(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (serial_queue_full(&rx_q, rx_q.queue->tail)) break;
        serial_enqueue(&rx_q, s[i]);
        rx_sent = true;
    }
}

void term_reply(const char *s, size_t n) { send(s, n); }

static void flush_rx(void)
{
    if (rx_sent) microkit_notify(config.rx.id);
    rx_sent = false;
}

static void tx_drain(void)
{
    uint8_t buf[512];
    bool got = false;
    for (;;) {
        size_t n = 0;
        char c;
        while (n < sizeof buf && !serial_dequeue(&tx_q, &c)) buf[n++] = c;
        if (!n) break;
        term_input(buf, n);
        got = true;
    }
    if (got) {
        if (!fb_ipc || !fb_ipc->fb_owner) term_render();
        if (serial_require_consumer_signal(&tx_q)) {
            serial_cancel_consumer_signal(&tx_q);
            microkit_notify(config.tx.id);
        }
    }
    flush_rx();
}

static void on_vt_switch(int vt)
{
    if (!fb_ipc) return;
    fb_ipc->active_vt = (uint32_t)vt;
    fb_ipc->vt_seq++;
    fb_ipc->fb_owner = 0;
    term_render();
    microkit_notify(SERVER_CH);
}

/* ---------------- input (x86 PS/2 or ARM64 virtio-input) ---------------- */

#ifdef __x86_64__
static uint8_t m_pkt[4];
static int m_idx, m_len = 3;            /* 4 with a wheel (IntelliMouse) */
static uint8_t m_btns;

static void i8042_wait_write(void) { for (int i = 0; i < 100000 && (microkit_x86_ioport_read_8(IOPORT_CMD, 0x64) & 2); i++); }
static void i8042_wait_read(void) { for (int i = 0; i < 100000 && !(microkit_x86_ioport_read_8(IOPORT_CMD, 0x64) & 1); i++); }

static void ps2_mouse_byte(uint8_t b)
{
    if (m_idx == 0 && !(b & 0x08)) return;
    m_pkt[m_idx++] = b;
    if (m_idx < m_len) return;
    m_idx = 0;
    if (!fb_ipc) return;
    int32_t dx = (int32_t)(int8_t)m_pkt[1];
    int32_t dy = -(int32_t)(int8_t)m_pkt[2];
    int32_t dz = m_len == 4 ? -(int32_t)(int8_t)(uint8_t)(m_pkt[3] << 4) / 16 : 0;  /* 4-bit, up > 0 */
    uint8_t btns = m_pkt[0] & 7;
    if (dx) fbcon_ring_push(&fb_ipc->mouse, EV_REL, REL_X, dx);
    if (dy) fbcon_ring_push(&fb_ipc->mouse, EV_REL, REL_Y, dy);
    if (dz) fbcon_ring_push(&fb_ipc->mouse, EV_REL, REL_WHEEL, dz);
    static const uint16_t bcode[3] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE };
    for (int i = 0; i < 3; i++) {
        if ((btns ^ m_btns) & (1 << i))
            fbcon_ring_push(&fb_ipc->mouse, EV_KEY, bcode[i], (btns >> i) & 1);
    }
    m_btns = btns;
    fbcon_ring_push(&fb_ipc->mouse, EV_SYN, SYN_REPORT, 0);
    microkit_notify(SERVER_CH);
}

/* PS/2 set 1 -> Linux evdev key codes: below 0x59 they are the same; the 0xe0-prefixed ones
 * (arrows, AltGr, Super...) have codes of their own. 0 = none (the fake shifts of Print Screen) */
static uint16_t set1_ext_to_evdev(uint8_t sc)
{
    switch (sc) {
    case 0x1c: return 96;  case 0x1d: return 97;  case 0x35: return 98;  case 0x38: return 100;
    case 0x47: return 102; case 0x48: return 103; case 0x49: return 104; case 0x4b: return 105;
    case 0x4d: return 106; case 0x4f: return 107; case 0x50: return 108; case 0x51: return 109;
    case 0x52: return 110; case 0x53: return 111; case 0x5b: return 125; case 0x5c: return 126;
    case 0x5d: return 127;
    }
    return 0;
}

static void kbd_irq(void)
{
    uint8_t st;
    while ((st = microkit_x86_ioport_read_8(IOPORT_CMD, 0x64)) & 1) {
        uint8_t b = microkit_x86_ioport_read_8(IOPORT_DATA, 0x60);
        if (st & 0x20) {
            ps2_mouse_byte(b);
        } else {
            static bool ext;
            if (b == 0xe0) {
                ext = true;
            } else if (fb_ipc) {
                uint16_t code = ext ? set1_ext_to_evdev(b & 0x7f) : (uint16_t)(b & 0x7f);
                ext = false;
                if (code) {
                    fbcon_ring_push(&fb_ipc->kbd, EV_KEY, code, (b & 0x80) ? 0 : 1);
                    fbcon_ring_push(&fb_ipc->kbd, EV_SYN, SYN_REPORT, 0);
                    microkit_notify(SERVER_CH);
                }
            }
            if (!fb_ipc || !fb_ipc->fb_owner) keymap_ps2_scancode(b, term_app_cursor());
        }
    }
    flush_rx();
}

/* A command byte to the mouse, and its acknowledgement (0xfa) */
static void mouse_cmd(uint8_t b)
{
    i8042_wait_write();
    microkit_x86_ioport_write_8(IOPORT_CMD, 0x64, 0xd4);
    i8042_wait_write();
    microkit_x86_ioport_write_8(IOPORT_DATA, 0x60, b);
    i8042_wait_read();
    microkit_x86_ioport_read_8(IOPORT_DATA, 0x60);
}

static void kbd_init(void)
{
    while (microkit_x86_ioport_read_8(IOPORT_CMD, 0x64) & 1)
        microkit_x86_ioport_read_8(IOPORT_DATA, 0x60);
    microkit_x86_ioport_write_8(IOPORT_CMD, 0x64, 0xa8);        /* enable aux (mouse) */
    microkit_x86_ioport_write_8(IOPORT_CMD, 0x64, 0x20);
    i8042_wait_read();
    uint8_t cfg = microkit_x86_ioport_read_8(IOPORT_DATA, 0x60) | 0x01 | 0x02 | 0x40;
    cfg &= (uint8_t)~0x20;                                      /* enable mouse clock */
    microkit_x86_ioport_write_8(IOPORT_CMD, 0x64, 0x60);
    i8042_wait_write();
    microkit_x86_ioport_write_8(IOPORT_DATA, 0x60, cfg);
    i8042_wait_write();
    /* IntelliMouse: sample rates 200, 100, 80 turn on the wheel; the ID then reads 3 */
    static const uint8_t magic[] = { 0xf3, 200, 0xf3, 100, 0xf3, 80 };
    for (unsigned i = 0; i < sizeof magic; i++) mouse_cmd(magic[i]);
    mouse_cmd(0xf2);
    i8042_wait_read();
    if (microkit_x86_ioport_read_8(IOPORT_CMD, 0x64) & 1)
        m_len = microkit_x86_ioport_read_8(IOPORT_DATA, 0x60) == 3 ? 4 : 3;
    mouse_cmd(0xf4);                                            /* mouse: enable data reporting */
}
#endif

#ifdef __aarch64__
static void on_vinput_ev(int dev_idx, uint16_t type, uint16_t code, int32_t value)
{
    if (fb_ipc) {
        fbcon_ring_push(dev_idx == 0 ? &fb_ipc->kbd : &fb_ipc->mouse, type, code, value);
        if (type == EV_SYN) microkit_notify(SERVER_CH);
    }
    if (dev_idx == 0 && type == EV_KEY && value != 0 && (!fb_ipc || !fb_ipc->fb_owner))
        keymap_evdev_key(code, value, term_app_cursor());
    else if (dev_idx == 0 && type == EV_KEY && value == 0 && (!fb_ipc || !fb_ipc->fb_owner))
        keymap_evdev_key(code, 0, term_app_cursor());
}
#endif

/* ---------------- Microkit ---------------- */

void init(void)
{
    serial_queue_init(&rx_q, config.rx.queue.vaddr, config.rx.data.size, config.rx.data.vaddr);
    serial_queue_init(&tx_q, config.tx.queue.vaddr, config.tx.data.size, config.tx.data.vaddr);
    display_init();
    if (fb_ipc_vaddr) {
        fb_ipc = (struct fbcon_ipc *)fb_ipc_vaddr;
        fb_ipc->magic = FBCON_MAGIC;
        fb_ipc->fb_w = FB_W;
        fb_ipc->fb_h = FB_H;
        fb_ipc->fb_stride = FB_STRIDE;
        fb_ipc->fb_bpp = 32;
    }
    keymap_set_callbacks(send, on_vt_switch);
    term_init(FB_W / (FONT_W * FONT_SCALE), FB_H / (FONT_H * FONT_SCALE));
    static const char hello[] = "GNU/seL4: console ready (Latam keymap; Ctrl+Alt+Space toggles US).\r\n";
    term_input((const uint8_t *)hello, sizeof hello - 1);
    term_render();
#ifdef __x86_64__
    kbd_init();
#endif
#ifdef __aarch64__
    if (input_mmio) {
        vinput_init(0, input_mmio + 0x400, input_dma, INPUT_DMA_PADDR);
        vinput_init(1, input_mmio + 0x600, input_dma + 4096, INPUT_DMA_PADDR + 4096);
    }
#endif
}

void notified(microkit_channel ch)
{
    if (ch == config.tx.id) {
        tx_drain();
    } else if (ch == KBD_IRQ_CH) {
#ifdef __x86_64__
        kbd_irq();
#else
        vinput_irq(0, on_vinput_ev);
        flush_rx();
#endif
        microkit_irq_ack(KBD_IRQ_CH);
    } else if (ch == MOUSE_IRQ_CH) {
#ifdef __x86_64__
        kbd_irq();
#else
        vinput_irq(1, on_vinput_ev);
#endif
        microkit_irq_ack(MOUSE_IRQ_CH);
    } else if (ch == config.rx.id) {
        flush_rx();
    } else if (ch == SERVER_CH) {
        if (fb_ipc && !fb_ipc->fb_owner) term_render();
    }
}
