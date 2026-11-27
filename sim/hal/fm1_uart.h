/* SPDX-License-Identifier: GPL-3.0-only */
/* zp12 simulator: no TRS MIDI IN (firmware/hal/fm1_uart.h's UART1 + DMA): the ring stays empty (27.11.2026: since
 * 2.4.3 midi_uart.c took the real registers and the simulator no longer built) */
#pragma once
#include <stdint.h>
#include "fm1_cc.h"
FM1_INLINE void fm1_uart1_midi_init(volatile uint8_t *ring, uint32_t len) { (void)ring; (void)len; }
FM1_INLINE uint32_t fm1_uart1_rx_take(void) { return 0; }
