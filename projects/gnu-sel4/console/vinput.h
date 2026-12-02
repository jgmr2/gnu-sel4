/*
 * Minimal virtio-input (virtio-mmio v2) driver for ARM64 fbcon:
 * reads struct virtio_input_event from eventq (queue 0) on IRQ.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef CONSOLE_VINPUT_H
#define CONSOLE_VINPUT_H

#include <stdint.h>

typedef void (*vinput_ev_fn)(int dev_idx, uint16_t type, uint16_t code, int32_t value);

void vinput_init(int dev_idx, uintptr_t mmio, uintptr_t dma_vaddr, uint64_t dma_paddr);
void vinput_irq(int dev_idx, vinput_ev_fn cb);

#endif
