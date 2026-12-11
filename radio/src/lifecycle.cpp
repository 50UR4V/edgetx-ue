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

#include "lifecycle.h"

#include "hal/abnormal_reboot.h"
#include "hal/watchdog_driver.h"
#include "notices.h"
#include "tasks/mixer_task.h"
#include "timers_driver.h"

#include <stdio.h>

using namespace lifecycle;

static BootVerdict s_verdict = {STAGE_NONE, 0, false, false, false};
static bool s_armed = false;
static volatile bool s_running = false;
static volatile bool s_shuttingDown = false;
static volatile uint32_t s_menusBeatMs = 0;
static bool s_stallRecorded = false;

__attribute__((weak)) void ueSafeModeBoot() {}

static void record(uint8_t stage)
{
  // the count of resets in boot travels with every boot stage until the main
  // loop runs; then it is cleared
  uint8_t count = isBootStage(stage) ? s_verdict.bootResets : 0;
  abnormalRebootWriteStage(encode(stage, count));
}

void lifecycleBootBegin()
{
  s_verdict = onBoot(abnormalRebootReadStage(), UNEXPECTED_SHUTDOWN());
  s_armed = false;
  s_running = false;
  s_shuttingDown = false;
  s_stallRecorded = false;
  if (s_verdict.safeMode) ueSafeModeBoot();
}

void lifecycleArmBootWatchdog()
{
  if (s_armed) return;
  s_armed = true;
  WDG_ENABLE(WDG_DURATION);
}

void lifecycleStage(Stage stage, uint16_t budget10ms)
{
  record(stage);
  // fed by the timer interrupt for the stage's budget: a step that takes
  // longer stops being fed and the watchdog restarts the radio
  if (s_armed) watchdogSuspend(budget10ms ? budget10ms : stageBudget(stage));
}

void lifecycleBootEnd()
{
  lifecycleArmBootWatchdog();
  // until the mixer's first feeds (it starts right after edgeTxInit returns)
  lifecycleStage(STAGE_PULSES);

  if (s_verdict.watchdogReset && s_verdict.lastStage != STAGE_NONE) {
    static char info[48];
    snprintf(info, sizeof(info), "stage %u: %s%s", (unsigned)s_verdict.lastStage,
             stageName(s_verdict.lastStage),
             s_verdict.safeMode ? " (safe mode)" : "");
    noticePost(Notice{ALERT_BOOT_RESTARTED, NOTICE_CAUTION, s_verdict.bootResets,
                      s_verdict.lastStage, nullptr, info});
  }
}

void lifecycleRun()
{
  s_menusBeatMs = timersGetMsTick();
  s_running = true;
  record(STAGE_RUN);
}

void lifecycleShutdown()
{
  s_shuttingDown = true;
  record(STAGE_SHUTDOWN);
}

void lifecycleMenusBeat() { s_menusBeatMs = timersGetMsTick(); }

bool lifecycleMenusAlive()
{
  uint32_t age = timersGetMsTick() - s_menusBeatMs;
  if (liveness(s_running, s_shuttingDown, age, mixerTaskRunning()) == LIVE_FEED)
    return true;
  if (!s_stallRecorded) {
    s_stallRecorded = true;
    record(STAGE_UI_STALLED);
  }
  return false;
}

bool lifecycleStoppedInBoot() { return s_verdict.stoppedInBoot; }
bool lifecycleSafeMode() { return s_verdict.safeMode; }

uint8_t ueLastResetStage() { return s_verdict.watchdogReset ? s_verdict.lastStage : STAGE_NONE; }
uint8_t ueBootResetCount() { return s_verdict.bootResets; }
