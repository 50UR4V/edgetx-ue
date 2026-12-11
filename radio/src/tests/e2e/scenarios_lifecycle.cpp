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

// The lifecycle under the watchdog (lifecycle.h): every boot step recorded,
// a restart in boot treated as a first power-on (RF only through the checks),
// repeated restarts in boot giving safe mode, and the pilot told.

#include "e2e.h"

#include "edgetx.h"
#include "alerts.h"
#include "lifecycle.h"
#include "warning_checks.h"
#include "hal/watchdog_driver.h"

extern uint32_t simuLifecycleRecord();

// Let whatever is not the throttle check pass (as scenarios_checks.cpp)
static bool passRemainingChecks()
{
  for (int i = 0; i < 20 && !warningChecksIdle(); i++) {
#if defined(GUI)
    simuSetKey(KEY_EXIT, true);
    e2eWaitTicks(8);
    simuSetKey(KEY_EXIT, false);
#endif
    e2eWaitTicks(8);
  }
  return warningChecksIdle();
}

// A normal boot ends in the main loop with nothing counted against it, and
// the watchdog was fed all along once armed.
E2E_SCENARIO(boot_records_its_stages_and_ends_running)
{
  E2E_CHECK(e2eWaitFor([]() {
    return lifecycle::stageOf(simuLifecycleRecord()) == lifecycle::STAGE_RUN;
  }, 10000));
  E2E_CHECK(lifecycle::valid(simuLifecycleRecord()));
  E2E_CHECK(lifecycle::bootResetsOf(simuLifecycleRecord()) == 0);
  E2E_CHECK(ueLastResetStage() == lifecycle::STAGE_NONE);
  E2E_CHECK(!lifecycleSafeMode());
  simuWatchdogWorstGap(true);
  e2eWaitTicks(200);
  E2E_CHECK(simuWatchdogWorstGap() <= WDG_DURATION / 10);
}

// Restarted by the watchdog in a boot step: the RF had never been on, so it
// is not a restart in flight. It comes back holding for the checks (the
// harness boots at half throttle), says where it stopped, and flies once the
// checks are passed.
E2E_SCENARIO_BOOT(restart_in_boot_holds_rf_for_the_checks, E2E_BOOT_RESTART_IN_BOOT)
{
  E2E_CHECK(lifecycleStoppedInBoot());
  E2E_CHECK(!lifecycleSafeMode());
  E2E_CHECK(ueLastResetStage() == lifecycle::STAGE_SERIAL_PORTS);
  E2E_CHECK(ueBootResetCount() == 1);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(!mixerTaskRunning());
  E2E_CHECK(e2eWaitFor([]() {
    const AlertEntry* e = alertFind(ALERT_BOOT_RESTARTED);
    return e && e->p0 == lifecycle::STAGE_SERIAL_PORTS && e->p1 == 1;
  }, 10000));

  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(passRemainingChecks());
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }, 10000));
  // in the main loop the count starts again
  E2E_CHECK(e2eWaitFor([]() {
    uint32_t r = simuLifecycleRecord();
    return lifecycle::stageOf(r) == lifecycle::STAGE_RUN && lifecycle::bootResetsOf(r) == 0;
  }, 10000));
}

// The third restart in a row in boot: safe mode (the link layer stays off),
// still holding for the checks.
E2E_SCENARIO_BOOT(boot_loop_gives_safe_mode, E2E_BOOT_RESTART_BOOT_LOOP)
{
  E2E_CHECK(lifecycleSafeMode());
  E2E_CHECK(ueBootResetCount() == lifecycle::SAFE_MODE_AFTER);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(!mixerTaskRunning());
  E2E_CHECK(e2eWaitFor([]() {
    const AlertEntry* e = alertFind(ALERT_BOOT_RESTARTED);
    return e && e->p1 == lifecycle::SAFE_MODE_AFTER;
  }, 10000));
}

// A restart in flight is unchanged: RF back at once, no check, recorded as
// running (the old restart_in_flight scenario covers the RF itself).
E2E_SCENARIO_BOOT(restart_in_flight_is_not_a_boot_stop, E2E_BOOT_RESTART)
{
  E2E_CHECK(!lifecycleStoppedInBoot());
  E2E_CHECK(!lifecycleSafeMode());
  E2E_CHECK(ueLastResetStage() == lifecycle::STAGE_RUN);
  E2E_CHECK(mixerTaskRunning());
  E2E_CHECK(warningChecksIdle());
}
