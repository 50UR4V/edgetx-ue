/*
 * Copyright (C) EdgeTX
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#pragma once

#include <stdint.h>

// Overrun detection for a circular RX DMA ring that is read by polling (no DMA
// interrupts). Without it, a writer that laps the reader is invisible: the
// reader computes (widx - ridx) & mask and hands out overwritten bytes as new.
//
// The caller reads and clears the stream's half-transfer (HT) and
// transfer-complete (TC) flags, then reads the DMA write index, then clears the
// flags once more (a boundary crossed in between is then covered by the write
// index itself). A boundary flag that the forward span since the last poll does
// not explain means at least one extra full lap; new data that reaches unread
// data means the writer passed the reader. Either way the unread data is no
// longer trustworthy: the caller drops it (ridx = widx).
//
// Pure arithmetic, no HAL: unit-tested in radio/src/tests/serial_hardening.cpp.

struct stm32_dma_ring_track {
  uint32_t last_widx;  // DMA write index at the previous poll
  uint32_t overruns;   // laps detected since init
};

static inline void stm32_dma_ring_reset(stm32_dma_ring_track* t, uint32_t widx)
{
  t->last_widx = widx;
  t->overruns = 0;
}

// len must be a power of two (as every serial RX buffer is).
static inline bool stm32_dma_ring_lapped(stm32_dma_ring_track* t, uint32_t widx,
                                         uint32_t ridx, uint32_t len, bool tc,
                                         bool ht)
{
  const uint32_t mask = len - 1;
  const uint32_t half = len / 2;
  const uint32_t prev = t->last_widx & mask;
  const uint32_t moved = (widx - prev) & mask;   // forward progress, modulo one lap
  const uint32_t unread = (prev - ridx) & mask;  // not yet consumed at the last poll

  // Did the forward span (prev, prev + moved] cross index 0 or index len/2?
  const uint32_t end = prev + moved;
  const bool crossed_zero = moved > 0 && end >= len;
  const bool crossed_half =
      moved > 0 && ((prev < half && end >= half) || (prev >= half && end >= len + half));

  const bool lapped = (tc && !crossed_zero) || (ht && !crossed_half) ||
                      (unread + moved >= len);

  t->last_widx = widx & mask;
  if (lapped) t->overruns++;
  return lapped;
}
