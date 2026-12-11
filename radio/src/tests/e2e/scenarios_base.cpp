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

// Baseline behaviour every later change has to keep.

#include "e2e.h"
#include "timers.h"
#include "switches.h"
#include "os/timer.h"
#include "storage/storage.h"
#include "storage/sdcard_common.h"

#include <chrono>
#include <thread>

// The radio boots, every task comes up and firmware time advances.
E2E_SCENARIO(boot)
{
  E2E_CHECK(mixerTaskRunning());
  tmr10ms_t t0 = get_tmr10ms();
  E2E_CHECK(e2eWaitFor([=]() { return (tmr10ms_t)(get_tmr10ms() - t0) >= 50; }));
}

// Sticks reach the channel outputs through the default model's mixes.
E2E_SCENARIO(sticks_to_channels)
{
  auto above = [](int16_t limit) {
    int n = 0;
    for (int ch = 0; ch < 4; ch++) n += (channelOutputs[ch] > limit);
    return n;
  };
  e2eSticks(2048);
  e2eWaitTicks(20);
  E2E_CHECK(above(900) == 0);
  e2eSticks(4095);
  E2E_CHECK(e2eWaitFor([&]() { return above(900) == 4; }));
  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([&]() { return above(-900) == 0; }));
}

// A model timer counts firmware seconds: slow logic runs at its own rate.
E2E_SCENARIO(timer_counts_seconds)
{
  e2eWithModel([]() {
    g_model.timers[0].mode = TMRMODE_ON;
    g_model.timers[0].start = 0;
    timerReset(0);
  });
  tmr10ms_t t0 = get_tmr10ms();
  E2E_CHECK(e2eWaitFor([]() { return timersStates[0].val >= 3; }, 20000));
  int32_t ticks = (tmr10ms_t)(get_tmr10ms() - t0);
  // 3 s of timer took about 300 ticks of firmware time
  E2E_CHECK(ticks >= 250 && ticks <= 420);
}

// A logical switch with a delay turns on after that delay in firmware ticks.
E2E_SCENARIO(logical_switch_delay)
{
  e2eSticks(2048);
  e2eWithModel([]() {
    LogicalSwitchData* ls = lswAllocAt(0);
    memset(ls, 0, sizeof(*ls));
    ls->func = LS_FUNC_VPOS;
    ls->v1.source = SourceRef_(SOURCE_TYPE_CHANNEL, 0);  // CH1 output
    ls->v2.value = 50;
    ls->delay = 10;                // 1.0 s
  });
  e2eWaitTicks(30);
  E2E_CHECK(!getSwitch(SwitchRef_(SWITCH_TYPE_LOGICAL, 0)));
  e2eSticks(4095);
  E2E_CHECK(e2eWaitFor([]() { return channelOutputs[0] > 900 || channelOutputs[1] > 900; }));
  tmr10ms_t t0 = get_tmr10ms();
  E2E_CHECK(e2eWaitFor([]() { return getSwitch(SwitchRef_(SWITCH_TYPE_LOGICAL, 0)); }, 20000));
  int32_t ticks = (tmr10ms_t)(get_tmr10ms() - t0);
  E2E_CHECK(ticks >= 80 && ticks <= 160);
}

// The firmware time base, and with it the mixer's slow logic, keeps running
// while the timer task is blocked. An SD card write in a timer callback does
// exactly this on a radio; here a callback that sleeps stands in for it.
static std::atomic<uint32_t> stallTicks{0};
static std::atomic<int32_t> stallTimerSeconds{-1};

static void stallCallback(timer_handle_t*)
{
  tmr10ms_t t0 = get_tmr10ms();
  tmrval_t s0 = timersStates[0].val;
  std::this_thread::sleep_for(std::chrono::milliseconds(2500));
  stallTimerSeconds = timersStates[0].val - s0;
  stallTicks = (tmr10ms_t)(get_tmr10ms() - t0);
}

E2E_SCENARIO(slow_logic_survives_timer_task_stall)
{
  e2eWithModel([]() {
    g_model.timers[0].mode = TMRMODE_ON;
    g_model.timers[0].start = 0;
    timerReset(0);
  });
  e2eWaitTicks(20);

  static timer_handle_t stall = TIMER_INITIALIZER;
  timer_create(&stall, stallCallback, "stall", 10, false);
  timer_start(&stall);

  E2E_CHECK(e2eWaitFor([]() { return stallTicks.load() != 0 || stallTimerSeconds.load() >= 0; }, 20000));
  // 2.5 s with the timer task blocked: time went on, and the model timer with it
  E2E_CHECK(stallTicks.load() >= 200);
  E2E_CHECK(stallTimerSeconds.load() >= 2);
}

#if !defined(STORAGE_MODELSLIST)
// R-MODELSYNC (field report 2026-12-06): a model renamed from outside the menu
// (the companion link, Lua) kept its old name in the radio's Model Select list
// until a restart: only the menu refreshed modelHeaders[]. The storage write
// does it now, as the colour radios refresh their model cell there.
E2E_SCENARIO(model_list_follows_a_rename_from_outside_the_menu)
{
  static char before[sizeof(g_model.header.name) + 1];
  static char after[sizeof(g_model.header.name) + 1];
  e2eOnMenusTask([]() {
    memcpy(before, modelHeaders[g_eeGeneral.currModel].name, sizeof(g_model.header.name));
  });
  // what cfgSet(CFG_MODEL_NAME) does: the live name, then storageDirty
  e2eWithModel([]() {
    memset(g_model.header.name, ' ', sizeof(g_model.header.name));
    memcpy(g_model.header.name, "RENAMED", 7);
  });
  e2eOnMenusTask([]() {
    storageDirty(EE_MODEL);
    storageCheck(true);
    memcpy(after, modelHeaders[g_eeGeneral.currModel].name, sizeof(g_model.header.name));
  });
  E2E_CHECK(strncmp(before, "RENAMED", 7) != 0);
  E2E_CHECK(strncmp(after, "RENAMED", 7) == 0);
  // and the push path's call: the row is the live model's header, all of it
  e2eWithModel([]() { memcpy(g_model.header.name, "PUSHED ", 7); });
  e2eOnMenusTask([]() {
    refreshCurrentModelHeader();
    memcpy(after, modelHeaders[g_eeGeneral.currModel].name, sizeof(g_model.header.name));
  });
  E2E_CHECK(strncmp(after, "PUSHED", 6) == 0);
}
#endif
