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

// The model arena: model data takes the room the model needs.

#include "e2e.h"
#include "mixes.h"
#include "model_arena.h"
#include "switches.h"
#include "customfn.h"
#include "curves.h"

#include <thread>

// A model that grows well past the arena's first size keeps working: the
// arena grows with it, every added mix takes effect, and the first channels
// still follow the sticks.
E2E_SCENARIO(arena_grows_with_a_large_model)
{
  const uint8_t ADDED = 40;
  const uint8_t FIRST_CH = 8;

  uint8_t mixesBefore = getMixCount();
  uint32_t usedBefore = g_modelArena.usedBytes();

  // insertMix() stops and restarts the mixer itself, as the mix menu does
  uint8_t inserted = 0;
  for (uint8_t i = 0; i < ADDED; i++) {
    uint8_t ch = FIRST_CH + i / 2;   // two per channel, in channel order
    uint8_t idx = getMixCount();
    insertMix(idx, ch);
    if (getMixCount() != idx + 1) break;   // arena full
    e2eWithModel([=]() {
      MixData* mix = mixAddress(idx);
      mix->destCh = ch;
      mix->srcRaw = SourceRef_(SOURCE_TYPE_MAX, 0);
      mix->weight.setNumeric(50);
    });
    inserted++;
  }

  E2E_CHECK(inserted == ADDED);
  E2E_CHECK(getMixCount() == mixesBefore + ADDED);
  E2E_CHECK(g_modelArena.usedBytes() > usedBefore);
  E2E_CHECK(g_modelArena.usedBytes() <= g_modelArena.capacity());

  // the new mixes drive their channels: two of 50% each give full travel
  E2E_CHECK(e2eWaitFor([]() {
    for (uint8_t ch = FIRST_CH; ch < FIRST_CH + 20; ch++)
      if (channelOutputs[ch] < 1000) return false;
    return true;
  }));

  // and the model's own mixes still follow the sticks
  e2eSticks(4095);
  E2E_CHECK(e2eWaitFor([]() {
    int n = 0;
    for (int ch = 0; ch < 4; ch++) n += (channelOutputs[ch] > 900);
    return n == 4;
  }));
}

// Editing logical switches, special functions and curves moves the sections
// behind them in the arena: flight modes (trims) and GVARs among them. The
// mixer reads those every cycle from its own task; it must never compute a
// cycle from data that is half way through a move.
E2E_SCENARIO(arena_edits_do_not_disturb_the_mixer)
{
  // sticks centred, a trim on every stick: the outputs depend on the trims,
  // which live in the flight mode section, behind everything edited below
  e2eSticks(2048);
  e2eWithModel([]() {
    for (uint8_t i = 0; i < 4; i++) flightModeAddress(0)->trim[i].value = 100;
    // grow to the full size once, so that the edits below move sections
    // inside the arena but do not move the arena itself
    lswAllocAt(MAX_LOGICAL_SWITCHES - 1);
    customFnAllocAt(MAX_SPECIAL_FUNCTIONS - 1);
    curveAllocAt(MAX_CURVES - 1);
    lswTrimTrailing();
    customFnTrimTrailing();
    curveTrimTrailing();
  });
  e2eWaitTicks(30);

  int16_t steady[4];
  int trimmed = 0;
  for (int ch = 0; ch < 4; ch++) {
    steady[ch] = channelOutputs[ch];
    trimmed += (steady[ch] != 0);
  }
  E2E_CHECK(trimmed >= 2);   // the trims do reach the outputs

  // watch the outputs as fast as the host allows while the model is edited
  std::atomic<bool> done{false};
  std::atomic<uint32_t> glitches{0};
  std::thread watcher([&]() {
    while (!done) {
      for (int ch = 0; ch < 4; ch++)
        if (channelOutputs[ch] != steady[ch]) glitches++;
    }
  });

  tmr10ms_t start = get_tmr10ms();
  uint32_t edits = 0;
  while ((tmr10ms_t)(get_tmr10ms() - start) < 300) {
    lswAllocAt(MAX_LOGICAL_SWITCHES - 1);
    lswTrimTrailing();
    customFnAllocAt(MAX_SPECIAL_FUNCTIONS - 1);
    customFnTrimTrailing();
    curveAllocAt(MAX_CURVES - 1);
    curveTrimTrailing();
    edits++;
  }
  done = true;
  watcher.join();

  E2E_CHECK(edits > 100);
  E2E_CHECK(glitches == 0);
  E2E_CHECK(mixerTaskRunning());

  // The same edits from code that already keeps the mixer out (as the mix
  // and input editors do) must not block on their own lock.
  e2eWithModel([]() {
    lswAllocAt(5);
    uint8_t n = getMixCount();
    insertMix(n, 5);
    deleteMix(n);
    lswTrimTrailing();
  });
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }));
  for (int ch = 0; ch < 4; ch++) E2E_CHECK(channelOutputs[ch] == steady[ch]);
}
