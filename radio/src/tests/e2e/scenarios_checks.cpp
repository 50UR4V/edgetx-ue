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

// The start-up safety checks: what the radio does before it lets the RF out.

#include "e2e.h"
#include "warning_checks.h"
#include "hal/watchdog_driver.h"
#include "mixes.h"
#include "pulses/pulses.h"
#include "storage/storage.h"
#include "storage/sdcard_common.h"

#include <filesystem>

// Let whatever is not the throttle check pass: with a screen, a key press
// acknowledges it; without one the firmware does that by itself.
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

// Switched on with the throttle stick up: the mixer and the RF stay off until
// the stick is lowered, for as long as that takes, and start right after.
E2E_SCENARIO_BOOT_CHECKS(rf_held_until_throttle_is_low)
{
  // the harness boots with every stick centred: half throttle
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(!mixerTaskRunning());

  // nothing but the stick releases it
  e2eWaitTicks(150);
  E2E_CHECK(activeWarningCheck() == WCS_CHECK_THROTTLE);
  E2E_CHECK(!mixerTaskRunning());

  // every stick fully down: throttle idle
  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(passRemainingChecks());
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }, 10000));

  // and the radio flies: sticks reach the outputs
  e2eSticks(4095);
  E2E_CHECK(e2eWaitFor([]() {
    int n = 0;
    for (int ch = 0; ch < 4; ch++) n += (channelOutputs[ch] > 900);
    return n == 4;
  }));
}

// A held check is not a hung radio. The watchdog is fed for as long as the
// checks keep the mixer off: longer than the 5 s for which a model load makes
// the timer interrupt feed it, and far longer than the watchdog period.
// Otherwise the radio resets in the pilot's hands with the throttle up.
E2E_SCENARIO_BOOT_CHECKS(watchdog_fed_while_checks_hold)
{
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(!mixerTaskRunning());
  // and the hold is on record for a restart to find
  E2E_CHECK(simuChecksHoldRecorded());

  simuWatchdogWorstGap(true);
  uint32_t feeds = simuWatchdogFeeds();
  e2eWaitTicks(700);
  E2E_CHECK(activeWarningCheck() == WCS_CHECK_THROTTLE);
  E2E_CHECK(!mixerTaskRunning());
  E2E_CHECK(simuWatchdogFeeds() > feeds + 100);
  E2E_CHECK(simuWatchdogWorstGap() <= WDG_DURATION / 10);

  // released: the radio flies and the record is gone
  e2eSticks(0);
  E2E_CHECK(passRemainingChecks());
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }, 10000));
  E2E_CHECK(!simuChecksHoldRecorded());
  E2E_CHECK(simuWatchdogWorstGap() <= WDG_DURATION / 10);
}

// The watchdog restarts the radio while the checks hold the RF off (throttle
// up): it must come back holding, not transmitting, and release as before.
E2E_SCENARIO_BOOT(restart_during_check_hold_stays_held, E2E_BOOT_RESTART_IN_HOLD)
{
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(!mixerTaskRunning());
  e2eWaitTicks(150);
  E2E_CHECK(activeWarningCheck() == WCS_CHECK_THROTTLE);
  E2E_CHECK(!mixerTaskRunning());
  E2E_CHECK(simuChecksHoldRecorded());

  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(passRemainingChecks());
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }, 10000));
  E2E_CHECK(!simuChecksHoldRecorded());

  e2eSticks(4095);
  E2E_CHECK(e2eWaitFor([]() {
    int n = 0;
    for (int ch = 0; ch < 4; ch++) n += (channelOutputs[ch] > 900);
    return n == 4;
  }));
}

// The watchdog restarts the radio in flight (nothing was held): the RF is
// back at once, with the throttle wherever it is, and no check is run.
E2E_SCENARIO_BOOT(restart_in_flight_resumes_rf_at_once, E2E_BOOT_RESTART)
{
  // the harness boots with every stick centred: half throttle
  E2E_CHECK(mixerTaskRunning());
  E2E_CHECK(warningChecksIdle());
  E2E_CHECK(!simuChecksHoldRecorded());

  e2eSticks(4095);
  E2E_CHECK(e2eWaitFor([]() {
    int n = 0;
    for (int ch = 0; ch < 4; ch++) n += (channelOutputs[ch] > 900);
    return n == 4;
  }));
  E2E_CHECK(warningChecksIdle());
}

// While the checks hold the RF off, the start is theirs: nothing else may
// start the mixer or the pulses. Here the hold is the one a stick mode change
// makes (mixer stopped, throttle check), and the intruders are what the radio
// really runs meanwhile: the model reload done when USB mass storage is left,
// a direct start, a module restart, and the stop/start around a mix edit.
E2E_SCENARIO(nothing_but_the_checks_starts_the_rf)
{
  E2E_CHECK(mixerTaskRunning());   // flying, throttle at half

  e2eOnMenusTask([]() {
    mixerTaskStop();
    warningChecksStart(WCC_STICK_MODE);
  });
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(!mixerTaskRunning());

  // leaving USB mass storage: edgeTxResume() reloads everything
  e2eOnMenusTask([]() { storageReadAll(); });
  E2E_CHECK(!mixerTaskRunning());

  e2eOnMenusTask([]() {
    pulsesStart();
    mixerTaskStart();
    postModelLoadFinish();
    restartModule(0);
    uint8_t n = getMixCount();
    insertMix(n, 0);
    deleteMix(n);
  });
  e2eWaitTicks(20);
  E2E_CHECK(!mixerTaskRunning());
  E2E_CHECK(activeWarningCheck() == WCS_CHECK_THROTTLE);

  // the checks release it, and only then
  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([]() { return warningChecksIdle(); }, 10000));
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }, 10000));

  e2eSticks(4095);
  E2E_CHECK(e2eWaitFor([]() {
    int n = 0;
    for (int ch = 0; ch < 4; ch++) n += (channelOutputs[ch] > 900);
    return n == 4;
  }));
}

// Switching to another model in flight order: the new model's checks run
// before it transmits. With the throttle at half the mixer stays stopped
// until the throttle is lowered. This holds on a radio without a screen too,
// where whatever switches the model (a phone link) cannot be asked to confirm.
E2E_SCENARIO(model_switch_holds_rf_until_throttle_is_low)
{
  E2E_CHECK(mixerTaskRunning());   // flying, throttle at half

  // a second model on the card: a copy of the current one
  e2eOnMenusTask([]() {
    storageDirty(EE_MODEL);
    storageCheck(true);
  });
  namespace fs = std::filesystem;
  fs::path models = fs::path(e2eSdPath()) / "MODELS";
  fs::path current;
  std::error_code ec;
  for (auto& f : fs::directory_iterator(models, ec)) {
    std::string name = f.path().filename().string();
    if (name.rfind("model", 0) == 0 && f.path().extension() == ".yml")
      current = f.path();
  }
  E2E_CHECK(!current.empty());
  fs::copy_file(current, models / "model77.yml",
                fs::copy_options::overwrite_existing, ec);
  E2E_CHECK(!ec);

  // what selecting a model does
  e2eOnMenusTask([]() { loadModel("model77.yml", true); });
  E2E_CHECK(!mixerTaskRunning());
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));

  // nothing but the stick releases it
  e2eWaitTicks(150);
  E2E_CHECK(activeWarningCheck() == WCS_CHECK_THROTTLE);
  E2E_CHECK(!mixerTaskRunning());

  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(passRemainingChecks());
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }, 10000));

  e2eSticks(4095);
  E2E_CHECK(e2eWaitFor([]() {
    int n = 0;
    for (int ch = 0; ch < 4; ch++) n += (channelOutputs[ch] > 900);
    return n == 4;
  }));
}

// A flight reset (or a model switch) that arms the checks again while the
// boot sequence is still holding the RF must not lose the start the boot
// sequence owes: the radio would never transmit until the next restart.
E2E_SCENARIO_BOOT_CHECKS(rearming_during_the_boot_hold_keeps_the_start)
{
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(!mixerTaskRunning());

  e2eOnMenusTask([]() { flightReset(); });
  e2eWaitTicks(20);
  E2E_CHECK(!mixerTaskRunning());
  E2E_CHECK(simuChecksHoldRecorded());

  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(passRemainingChecks());
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }, 10000));
  E2E_CHECK(!simuChecksHoldRecorded());
}

// The other way round: a stick mode change (mixer stopped by its caller)
// arrives while a flight-reset sequence, which owes nothing, is still
// showing its throttle warning. The mixer start the stick mode change owes
// must not get lost in the merge.
E2E_SCENARIO(stick_mode_change_during_a_flight_reset_check_restarts_the_mixer)
{
  E2E_CHECK(mixerTaskRunning());   // flying, throttle at half

  e2eOnMenusTask([]() { flightReset(); });
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(mixerTaskRunning());   // a flight reset stops nothing

  e2eOnMenusTask([]() {
    mixerTaskStop();
    warningChecksStart(WCC_STICK_MODE);
  });
  e2eWaitTicks(20);
  E2E_CHECK(!mixerTaskRunning());

  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(passRemainingChecks());
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }, 10000));
}

#if defined(GUI) && !defined(COLORLCD)
// One press of a key passes one warning. A key that is kept down, or the
// release of the press that passed the warning before, must not pass the
// next one: the throttle, switch and failsafe warnings each need a press of
// their own, made while they are on the screen.
E2E_SCENARIO_BOOT_CHECKS(one_key_press_passes_one_warning)
{
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  // a switch away from where the model wants it: a second warning follows
  e2eWithModel([]() { g_model.setSwitchWarning(0, 3); });

  // key down and kept down: the throttle warning is passed...
  simuSetKey(KEY_EXIT, true);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_SWITCHES; }, 10000));
  // ...the switch warning is not, however long the key stays down
  e2eWaitTicks(200);
  E2E_CHECK(activeWarningCheck() == WCS_CHECK_SWITCHES);
  E2E_CHECK(!mixerTaskRunning());
  // nor by letting the key go
  simuSetKey(KEY_EXIT, false);
  e2eWaitTicks(50);
  E2E_CHECK(activeWarningCheck() == WCS_CHECK_SWITCHES);
  E2E_CHECK(!mixerTaskRunning());

  // a press of its own passes it
  simuSetKey(KEY_EXIT, true);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_SWITCHES; }, 10000));
  simuSetKey(KEY_EXIT, false);
  e2eWaitTicks(8);
  E2E_CHECK(passRemainingChecks());
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }, 10000));
}
#endif

// An acknowledge names the check it answers. One that arrives after its check
// passed by itself (the stick was lowered meanwhile), or that carries the
// generation of another showing, must not pass the check now on display:
// that is how a late tap, or a late message from a link, would wave through a
// switch warning nobody saw.
E2E_SCENARIO_BOOT_CHECKS(late_acknowledge_does_not_pass_the_next_check)
{
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  static uint8_t throttleGen;
  throttleGen = warningCheckGen();
  // a switch away from where the model wants it: a second warning follows
  e2eWithModel([]() { g_model.setSwitchWarning(0, 3); });

  // the throttle check passes by itself
  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_SWITCHES; }, 10000));
  E2E_CHECK(warningCheckGen() != throttleGen);

  // the late acknowledge of the throttle check, and one for the switch check
  // with the throttle check's generation: both are ignored
  e2eOnMenusTask([]() {
    acknowledgeWarningCheck(WCS_CHECK_THROTTLE, throttleGen);
    acknowledgeWarningCheck(WCS_CHECK_SWITCHES, throttleGen);
  });
  e2eWaitTicks(50);
  E2E_CHECK(activeWarningCheck() == WCS_CHECK_SWITCHES);
  E2E_CHECK(!mixerTaskRunning());

  // the acknowledge of the switch check as shown passes it
  e2eOnMenusTask([]() {
    acknowledgeWarningCheck(WCS_CHECK_SWITCHES, warningCheckGen());
  });
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_SWITCHES; }, 10000));
  E2E_CHECK(passRemainingChecks());
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }, 10000));
}
