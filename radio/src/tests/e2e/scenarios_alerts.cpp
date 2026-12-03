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

#include "e2e.h"

#include "edgetx.h"
#include "alerts.h"
#include "notices.h"
#include "warning_checks.h"
#include "storage/storage.h"

#include <filesystem>

// The alert table is the menus task's: read it there
static bool alertNow(AlertId id, AlertEntry& out)
{
  static AlertEntry e;
  static bool found;
  static AlertId want;
  want = id;
  e2eOnMenusTask([]() {
    const AlertEntry* p = alertFind(want);
    found = (p != nullptr);
    if (p) e = *p;
  });
  out = e;
  return found;
}

static AlertAckResult ackNow(AlertId id, uint8_t gen, bool confirmed)
{
  static AlertId i;
  static uint8_t g;
  static bool c;
  static AlertAckResult r;
  i = id; g = gen; c = confirmed;
  e2eOnMenusTask([]() { r = alertAck(i, g, ALERT_ACK_REMOTE, c); });
  return r;
}

// While the throttle check holds the RF off, the table says so: which check,
// that it holds the RF, that a remote acknowledge must be confirmed. That is
// what a phone attached during the hold is told.
E2E_SCENARIO_BOOT_CHECKS(held_check_is_in_the_alert_table)
{
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  AlertEntry e;
  E2E_CHECK(e2eWaitFor([&]() { return alertNow(ALERT_CHECK_THROTTLE, e); }));
  E2E_CHECK(e.flags & ALERT_F_CHECK);
  E2E_CHECK(e.flags & ALERT_F_HOLDS_RF);
  E2E_CHECK(e.flags & ALERT_F_CONFIRM);
  E2E_CHECK(e.level == NOTICE_WARNING);
  E2E_CHECK(e.gen == warningCheckGen());
  E2E_CHECK(!mixerTaskRunning());

  // lowered: the entry goes with the check
  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([&]() { return !alertNow(ALERT_CHECK_THROTTLE, e); }, 10000));
}

// A remote acknowledge of a position check must be a confirmed one; the
// confirmed one passes it (owner decision 2026-11-23: the phone may clear it
// after a hold-to-confirm, and the radio beeps)
E2E_SCENARIO_BOOT_CHECKS(remote_acknowledge_of_a_position_check_needs_confirm)
{
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  AlertEntry e;
  E2E_CHECK(e2eWaitFor([&]() { return alertNow(ALERT_CHECK_THROTTLE, e); }));

  E2E_CHECK(ackNow(ALERT_CHECK_THROTTLE, e.gen, false) == ALERT_ACK_UNCONFIRMED);
  E2E_CHECK(ackNow(ALERT_CHECK_THROTTLE, (uint8_t)(e.gen + 1), true) == ALERT_ACK_STALE);
  e2eWaitTicks(30);
  E2E_CHECK(activeWarningCheck() == WCS_CHECK_THROTTLE);
  E2E_CHECK(!mixerTaskRunning());

  // (the beep that tells the pilot holding the radio is not observed here:
  // the model announcement at the end of the checks plays sound anyway)
  E2E_CHECK(ackNow(ALERT_CHECK_THROTTLE, e.gen, true) == ALERT_ACK_DONE);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_THROTTLE; }, 10000));
}

// Passed is not gone: a model without failsafe set, once its check was
// passed, is still "failsafe not set" in the table, for a phone that attaches
// later. It is a condition: nothing to acknowledge, and the RF is not held.
E2E_SCENARIO(passed_failsafe_check_stays_as_a_condition)
{
  e2eWithModel([]() {
    g_model.moduleData[EXTERNAL_MODULE].type = MODULE_TYPE_R9M_PXX2;
    g_model.moduleData[EXTERNAL_MODULE].failsafeMode = FAILSAFE_NOT_SET;
  });
  static bool required;
  e2eOnMenusTask([]() { required = isFailsafeWarningRequired(); });
  if (!required) return;   // no module with a failsafe on this radio

  AlertEntry e;
  E2E_CHECK(e2eWaitFor([&]() { return alertNow(ALERT_CHECK_FAILSAFE, e); }));
  E2E_CHECK(e.flags & ALERT_F_CONDITION);
  E2E_CHECK(!(e.flags & ALERT_F_HOLDS_RF));
  E2E_CHECK(ackNow(ALERT_CHECK_FAILSAFE, e.gen, true) == ALERT_ACK_REFUSED);
  E2E_CHECK(mixerTaskRunning());

  e2eWithModel([]() {
    g_model.moduleData[EXTERNAL_MODULE].failsafeMode = FAILSAFE_HOLD;
  });
  E2E_CHECK(e2eWaitFor([&]() { return !alertNow(ALERT_CHECK_FAILSAFE, e); }));
  e2eWithModel([]() { g_model.moduleData[EXTERNAL_MODULE].type = MODULE_TYPE_NONE; });
}

// A notice from another task reaches the table and stays for every
// presenter until acknowledged; a remote acknowledge dismisses it
E2E_SCENARIO(notice_from_another_task_waits_in_the_table)
{
  E2E_CHECK(noticePost(ALERT_ANTENNA_BAD, NOTICE_WARNING));
  AlertEntry e;
  E2E_CHECK(e2eWaitFor([&]() { return alertNow(ALERT_ANTENNA_BAD, e); }));
  E2E_CHECK(!(e.flags & (ALERT_F_CHECK | ALERT_F_CONDITION)));
  e2eWaitTicks(100);
  E2E_CHECK(alertNow(ALERT_ANTENNA_BAD, e));
  E2E_CHECK(ackNow(ALERT_ANTENNA_BAD, e.gen, false) == ALERT_ACK_DONE);
  E2E_CHECK(!alertNow(ALERT_ANTENNA_BAD, e));
}

// A key held from power-on is the first check: after 3 s of grace (as
// before: a press to skip the splash is not a stuck key) the radio says which
// key, and waits for it before the checks a key could pass.
E2E_SCENARIO_BOOT(key_held_at_start_is_checked_first, E2E_BOOT_CHECKS_KEY_HELD)
{
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_KEYS; }, 10000));
  AlertEntry e;
  E2E_CHECK(e2eWaitFor([&]() { return alertNow(ALERT_BOOT_KEYS_STUCK, e); }));
  E2E_CHECK(e.p0 != 0);
  E2E_CHECK(e.flags & ALERT_F_HOLDS_RF);
  E2E_CHECK(!mixerTaskRunning());

  simuSetKey(KEY_EXIT, false);
  // released: the throttle check follows (the harness boots at half throttle)
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(!alertNow(ALERT_BOOT_KEYS_STUCK, e));
  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_THROTTLE; }, 10000));
}

// A short press at power-on is not a stuck key: nothing is shown
E2E_SCENARIO_BOOT(short_key_press_at_start_is_not_a_stuck_key, E2E_BOOT_CHECKS_KEY_HELD)
{
  // well inside the 3 s grace
  E2E_CHECK(activeWarningCheck() != WCS_CHECK_KEYS);
  AlertEntry e;
  E2E_CHECK(!alertNow(ALERT_BOOT_KEYS_STUCK, e));
  simuSetKey(KEY_EXIT, false);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  E2E_CHECK(!alertNow(ALERT_BOOT_KEYS_STUCK, e));
}

// A key that stays down gives way 5 s after it is shown, as the blocking
// dialog did, and it does not pass the throttle check that follows
E2E_SCENARIO_BOOT(stuck_key_gives_way_and_passes_nothing, E2E_BOOT_CHECKS_KEY_HELD)
{
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_KEYS; }, 10000));
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  e2eWaitTicks(200);
  E2E_CHECK(activeWarningCheck() == WCS_CHECK_THROTTLE);
  E2E_CHECK(!mixerTaskRunning());
  simuSetKey(KEY_EXIT, false);
  e2eSticks(0);
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_THROTTLE; }, 10000));
}

// The RTC battery warning no longer stops the start-up: it waits in the alert
// table for whatever presents it, on a radio with or without a screen
E2E_SCENARIO_BOOT(rtc_battery_low_is_a_notice, E2E_BOOT_CHECKS_RTC_LOW)
{
  AlertEntry e;
  E2E_CHECK(e2eWaitFor([&]() { return alertNow(ALERT_BOOT_RTC_BATTERY, e); }, 10000));
  E2E_CHECK(e.level == NOTICE_CAUTION);
  E2E_CHECK(!(e.flags & (ALERT_F_CHECK | ALERT_F_CONDITION)));
  // and the checks run meanwhile
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
}

// ue3x-alerts (E3): a model select from the companion link now loads the model
// with its start-up checks, as the radio's own model select does. The overlay
// is not linked into these tests; this runs the same load (loadModel(..., true)
// on the menus task) and checks what the link then reports: the new model's
// switch check holds the RF, and is in the alert table with the switch named.
E2E_SCENARIO(model_select_with_checks_reports_the_holding_check)
{
  E2E_CHECK(mixerTaskRunning());
  e2eSticks(0);   // throttle idle: the switch check is the one that holds

  // a second model on the card whose switch warning is not met
  e2eWithModel([]() { g_model.setSwitchWarning(0, 3); });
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
    if (name.rfind("model", 0) == 0 && f.path().extension() == ".yml") current = f.path();
  }
  E2E_CHECK(!current.empty());
  fs::copy_file(current, models / "model78.yml", fs::copy_options::overwrite_existing, ec);
  E2E_CHECK(!ec);

  e2eOnMenusTask([]() { loadModel("model78.yml", true); });
  E2E_CHECK(!mixerTaskRunning());
  AlertEntry e;
  E2E_CHECK(e2eWaitFor([&]() { return alertNow(ALERT_CHECK_SWITCHES, e); }, 10000));
  E2E_CHECK(e.flags & ALERT_F_HOLDS_RF);
  E2E_CHECK(e.flags & ALERT_F_CONFIRM);
  E2E_CHECK(e.p0 & 1u);   // switch 0 named
  E2E_CHECK(!mixerTaskRunning());

  // the phone's confirmed acknowledge passes it (owner decision Q1); the RF
  // comes back once nothing else holds it
  E2E_CHECK(ackNow(ALERT_CHECK_SWITCHES, e.gen, true) == ALERT_ACK_DONE);
  for (int i = 0; i < 20 && !warningChecksIdle(); i++) {
    static AlertEntry c;
    static bool any;
    e2eOnMenusTask([]() {
      any = false;
      const AlertTable& t = alertsTable();
      for (uint8_t k = 0; k < t.count; k++)
        if (t.entries[k].flags & ALERT_F_CHECK) { c = t.entries[k]; any = true; }
    });
    if (any) ackNow(c.id, c.gen, true);
    e2eWaitTicks(10);
  }
  E2E_CHECK(e2eWaitFor([]() { return mixerTaskRunning(); }, 10000));
}
#if defined(GUI)
// A check passed from a remote source is heard on the radio. In a flight
// reset nothing is owed, so no model announcement follows the checks: any
// sound after the acknowledge is the beep.
E2E_SCENARIO(check_passed_remotely_beeps_on_the_radio)
{
  E2E_CHECK(mixerTaskRunning());   // flying, throttle at half
  e2eOnMenusTask([]() { flightReset(); });
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() == WCS_CHECK_THROTTLE; }, 10000));
  AlertEntry e;
  E2E_CHECK(e2eWaitFor([&]() { return alertNow(ALERT_CHECK_THROTTLE, e); }));
  E2E_CHECK(!(e.flags & ALERT_F_HOLDS_RF));   // a flight reset stops nothing

  // let the warning's own sound finish
  uint32_t before;
  int quiet = 0;
  for (int i = 0; i < 100 && quiet < 3; i++) {
    before = e2eAudioBytes.load();
    e2eWaitTicks(20);
    quiet = (e2eAudioBytes.load() == before) ? quiet + 1 : 0;
  }
  E2E_CHECK(quiet >= 3);
  before = e2eAudioBytes.load();

  E2E_CHECK(ackNow(ALERT_CHECK_THROTTLE, e.gen, true) == ALERT_ACK_DONE);
  E2E_CHECK(e2eWaitFor([&]() { return e2eAudioBytes.load() > before; }, 5000));
  E2E_CHECK(e2eWaitFor([]() { return activeWarningCheck() != WCS_CHECK_THROTTLE; }, 10000));
}
#endif
