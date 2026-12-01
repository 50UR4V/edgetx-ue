/*
 * Copyright (C) EdgeTX
 *
 * Based on code named
 *   opentx - https://github.com/opentx/opentx
 *   th9x - http://code.google.com/p/th9x
 *   er9x - http://code.google.com/p/er9x
 *   gruvin9x - http://code.google.com/p/gruvin9x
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

#include "warning_checks.h"

#include "alerts.h"
#include "hal/key_driver.h"
#include "keys.h"

#include "edgetx.h"
#include "switches.h"
#include "sdcard.h"
#include "audio.h"
#include "pulses/pulses.h"
#include "tasks/mixer_task.h"
#include "storage/storage.h"
#include "hal/adc_driver.h"
#include "hal/abnormal_reboot.h"
#include "os/sleep.h"

#if defined(GUI)
#include "gui/gui_common.h"
#endif

#if defined(COLORLCD)
#include "libui/fullscreen_dialog.h"
#include "libui/mainwindow.h"
#include "libui/popups.h"
#endif

#include <cstdio>
#include <cstring>

// Warning predicates and the input refresh they rely on --------------------

// Refresh the input readings the warning predicates rely on. Kept separate from
// the predicates themselves so they stay pure: the driver (the state machine, or
// the boot/flightReset blocking loops) refreshes once per tick, then queries the
// predicates and the warning views read the same fresh state.
void refreshInputsForWarnings()
{
  if (!mixerTaskRunning()) getADC();
  evalInputs(e_perout_mode_notrainer);
  getMovedSwitch();
}

bool isThrottleWarningAlertNeeded()
{
  if (g_model.disableThrottleWarning) {
    return false;
  }

  SourceRef thrSrc = g_model.thrTraceSrc;

  // in case an output channel is chosen as throttle source
  // we assume the throttle stick is the input (no computed channels yet)
  if (thrSrc.type == SOURCE_TYPE_CHANNEL) {
    thrSrc = SourceRef_(SOURCE_TYPE_STICK, (uint16_t)inputMappingGetThrottle());
  }

  // Default (none) means use throttle stick
  if (thrSrc.isNone()) {
    thrSrc = SourceRef_(SOURCE_TYPE_STICK, (uint16_t)inputMappingGetThrottle());
  }

  int16_t v = getValue(thrSrc);

  // TODO: this looks fishy....
  if (!g_model.thrTraceSrc.isNone() && g_model.throttleReversed) {
    v = -v;
  }

  if (g_model.enableCustomThrottleWarning) {
    int16_t idleValue = (int32_t)RESX *
                        (int32_t)g_model.customThrottleWarningPosition /
                        (int32_t)100;
    return abs(v - idleValue) > THRCHK_DEADBAND;
  } else {
#if defined(SURFACE_RADIO) // surface radio, stick centered
    return v > THRCHK_DEADBAND;
#else
    return v > THRCHK_DEADBAND - RESX;
#endif
  }
}

bool isFailsafeWarningRequired()
{
  for (int i=0; i<NUM_MODULES; i++) {
#if defined(MULTIMODULE)
    // use delayed check for MPM
    if (isModuleMultimodule(i)) break;
#endif
    if (isModuleFailsafeAvailable(i)) {
      ModuleData & moduleData = g_model.moduleData[i];
      if (moduleData.failsafeMode == FAILSAFE_NOT_SET) {
        return true;
      }
    }
  }
  return false;
}

#if defined(MULTIMODULE)
bool isMultiLowPowerWarningRequired()
{
  for (uint8_t i = 0; i < MAX_MODULES; i++) {
    if (isModuleMultimodule(i) &&
        g_model.moduleData[i].multi.lowPowerMode) {
      return true;
    }
  }
  return false;
}
#endif

void checkBootNotices()
{
  if (!g_eeGeneral.disableAlarmWarning && IS_SOUND_OFF()) {
    alertRaise(ALERT_BOOT_SOUND_OFF, NOTICE_CAUTION);
  }

  if (!g_eeGeneral.disableRtcWarning) {
    enableVBatBridge();
    if (!mixerTaskRunning()) getADC();
    if (getRTCBatteryVoltage() < 200) {
      alertRaise(ALERT_BOOT_RTC_BATTERY, NOTICE_CAUTION);
    }
  }
  disableVBatBridge();
}

#if defined(GUI)
void checkBootSpecificWarnings()
{
#if defined(EXTERNAL_ANTENNA) && defined(INTERNAL_MODULE_PXX1)
  checkExternalAntenna();
#endif
}
#endif // GUI

static WarningCheckState s_state = WCS_IDLE;
static WarningCheckContext s_ctx = WCC_MODEL_SWITCH;  // what armed the machine
static bool s_entered = false;     // entry evaluation done for the current state
static bool s_warnActive = false;  // a warning dialog should be shown for the current state
static bool s_ack = false;         // view reported a "press any key to skip"
static uint8_t s_gen = 0;          // changes on every entry into a state

static char s_warnText[64];
static tmr10ms_t s_keysSince = 0;  // when the keys check found a key down

// What the machine is holding back and owes at its terminal. Kept apart from
// the context because it is also what a restart has to know: it is mirrored
// where a watchdog reset does not erase it, so that a radio reset while the
// checks hold the RF off comes back holding it (edgeTxInit()).
enum : uint8_t {
  OWES_PULSES     = 1 << 0,  // boot: pulsesStart()
  OWES_MODEL_TAIL = 1 << 1,  // model switch: postModelLoadFinish()
  OWES_MIXER      = 1 << 2,  // stick mode change: mixerTaskStart()
};
static uint8_t s_owed = 0;

static void setOwed(uint8_t owed)
{
  s_owed = owed;
  // while something is owed, nothing but the terminal below starts the mixer
  mixerTaskHoldStart(owed != 0);
  abnormalRebootSetChecksHold(owed != 0);
}

bool warningChecksIdle() { return s_state == WCS_IDLE; }

bool warningChecksHoldRf() { return s_owed != 0; }

WarningCheckState activeWarningCheck()
{
  return s_warnActive ? s_state : WCS_IDLE;
}

const char* warningCheckText() { return s_warnText; }

uint8_t warningCheckGen() { return s_gen; }

void acknowledgeWarningCheck(WarningCheckState state, uint8_t gen)
{
  if (s_warnActive && state == s_state && gen == s_gen) s_ack = true;
}

void warningChecksStart(WarningCheckContext ctx)
{
  static const uint8_t owes[] = {
    OWES_MODEL_TAIL,  // WCC_MODEL_SWITCH
    OWES_PULSES,      // WCC_BOOT
    0,                // WCC_FLIGHT_RESET: nothing was stopped
    OWES_MIXER,       // WCC_STICK_MODE
  };
  // Arming over a sequence that is still pending (a model switch or a flight
  // reset during the boot hold) keeps what that one owes and adds what this
  // one does: the terminal pays everything owed, whichever context came last.
  setOwed(s_owed | owes[ctx]);
  // A stick-mode change that arrives during a longer sequence does not
  // shorten that sequence to its throttle check (what it owes is kept above).
  if (s_state != WCS_IDLE && ctx == WCC_STICK_MODE) ctx = s_ctx;
  s_ctx = ctx;
  // The stick-mode change only needs the throttle check; every other context
  // runs the full sequence from the top.
  // A start-up begins with the keys: a key held from before must not pass the
  // checks after it.
  s_state = (ctx == WCC_STICK_MODE) ? WCS_CHECK_THROTTLE
            : (ctx == WCC_BOOT)     ? WCS_CHECK_KEYS
                                    : WCS_CHECK_SD;
  s_gen++;
  s_entered = false;
  s_warnActive = false;
  s_ack = false;
}

static void buildThrottleText()
{
  if (g_model.enableCustomThrottleWarning) {
    snprintf(s_warnText, sizeof(s_warnText), "%s (%d%%)", STR_THROTTLE_NOT_IDLE,
             g_model.customThrottleWarningPosition);
  } else {
    strncpy(s_warnText, STR_THROTTLE_NOT_IDLE, sizeof(s_warnText) - 1);
    s_warnText[sizeof(s_warnText) - 1] = '\0';
  }
}

// The labels of the keys that are down, for the keys check
static void buildKeysText()
{
  s_warnText[0] = '\0';
  uint32_t keys = readKeys();
  size_t len = 0;
  for (int i = 0; i < (int)MAX_KEYS && len < sizeof(s_warnText) - 1; i++) {
    if (!(keys & (1 << i))) continue;
    const char* label = keysGetLabel(EnumKeys(i));
    if (!label) continue;
    len += snprintf(s_warnText + len, sizeof(s_warnText) - len, "%s%s",
                    len ? " " : "", label);
  }
}

static void gotoNextState()
{
  s_gen++;
  s_ack = false;
  s_entered = false;
  s_warnActive = false;
  // The stick-mode context only runs the throttle check, then terminates.
  if (s_ctx == WCC_STICK_MODE) {
    s_state = WCS_COMPLETE;
    return;
  }
  switch (s_state) {
    case WCS_CHECK_KEYS:      s_state = WCS_CHECK_SD;        break;
    case WCS_CHECK_SD:        s_state = WCS_CHECK_THROTTLE;  break;
    case WCS_CHECK_THROTTLE:  s_state = WCS_CHECK_SWITCHES;  break;
    case WCS_CHECK_SWITCHES:  s_state = WCS_CHECK_FAILSAFE;  break;
    case WCS_CHECK_FAILSAFE:  s_state = WCS_CHECK_MULTI;     break;
    case WCS_CHECK_MULTI:     s_state = WCS_CHECK_CHECKLIST; break;
    case WCS_CHECK_CHECKLIST: s_state = WCS_COMPLETE;    break;
    default:                  s_state = WCS_COMPLETE;    break;
  }
}

void warningChecksRun()
{
  if (s_state == WCS_IDLE) return;

  // Refresh the input readings once per tick, then query the pure predicates
  // below; the warning views read the same fresh state.
  refreshInputsForWarnings();

  // Loop so that any run of states that don't need a warning collapses into a
  // single tick (the no-warning case reaches WCS_COMPLETE immediately).
  for (;;) {
    switch (s_state) {
      case WCS_IDLE:
        return;

      case WCS_CHECK_KEYS: {
        if (!s_entered) {
          s_entered = true;
          s_warnActive = false;
          s_keysSince = get_tmr10ms();
          if (!keyDown()) { gotoNextState(); continue; }
        }
        // As before: a key may be down for up to 3 s at power-on without a
        // word (a press to skip the splash). Only then is it a stuck key,
        // shown for up to 5 s. Released, or still down after that: a stuck
        // key does not keep the radio from starting. Either way the checks
        // that follow ignore a key that was down before them.
        tmr10ms_t held = get_tmr10ms() - s_keysSince;
        if (s_ack || !keyDown() || held >= 800) {
          s_ack = false; gotoNextState(); continue;
        }
        if (!s_warnActive && held >= 300) {
          s_warnActive = true;
          buildKeysText();
        }
        return;
      }

      case WCS_CHECK_SD:
        if (!s_entered) { s_entered = true; s_warnActive = sdIsFull(); }
        if (!s_warnActive) { gotoNextState(); continue; }
        if (s_ack) { s_ack = false; gotoNextState(); continue; }
        return;

      case WCS_CHECK_THROTTLE:
        if (!s_entered) {
          s_entered = true;
          // Don't check the throttle stick if the radio is not calibrated; the
          // stick-mode change is exempt (its old direct call never gated on it).
#if defined(GUI)
          s_warnActive = (s_ctx == WCC_STICK_MODE ||
                          g_eeGeneral.chkSum == evalChkSum()) &&
                         isThrottleWarningAlertNeeded();
#else
          // Without a screen there is no calibration screen to send the pilot
          // to, so an uncalibrated radio is not excused: the RF stays off
          // until the throttle reads idle.
          s_warnActive = isThrottleWarningAlertNeeded();
#endif
          if (s_warnActive) buildThrottleText();
        }
        if (!s_warnActive) { gotoNextState(); continue; }
        // Auto-advance when the stick is lowered (pure predicate, evaluated on
        // this tick's fresh inputs), or skip on key press (view acknowledge).
        if (s_ack || !isThrottleWarningAlertNeeded()) {
          s_ack = false; gotoNextState(); continue;
        }
        return;

      case WCS_CHECK_SWITCHES: {
        uint16_t bad_pots = 0;
        if (!s_entered) {
          s_entered = true;
          s_warnActive = isSwitchWarningRequired(bad_pots);
        }
        if (!s_warnActive) { gotoNextState(); continue; }
        // Auto-advance when the switches/pots are corrected, or skip on key
        // press (view acknowledge).
        if (s_ack || !isSwitchWarningRequired(bad_pots)) {
          s_ack = false; gotoNextState(); continue;
        }
        return;
      }

      case WCS_CHECK_FAILSAFE:
        if (!s_entered) { s_entered = true; s_warnActive = isFailsafeWarningRequired(); }
        if (!s_warnActive) { gotoNextState(); continue; }
        if (s_ack) { s_ack = false; gotoNextState(); continue; }
        return;

      case WCS_CHECK_MULTI:
#if defined(MULTIMODULE)
        if (!s_entered) { s_entered = true; s_warnActive = isMultiLowPowerWarningRequired(); }
        if (!s_warnActive) { gotoNextState(); continue; }
        if (s_ack) { s_ack = false; gotoNextState(); continue; }
        return;
#else
        gotoNextState();
        continue;
#endif

      case WCS_CHECK_CHECKLIST:
#if defined(GUI)
        if (!s_entered) {
          s_entered = true;
          s_warnActive = (g_model.displayChecklist && modelHasNotes());
        }
        if (!s_warnActive) { gotoNextState(); continue; }
        if (s_ack) { s_ack = false; gotoNextState(); continue; }
        return;
#else
        gotoNextState();
        continue;
#endif

      case WCS_COMPLETE:
        // All checks cleared. Mirror the old blocking order: settle into the
        // silence period, announce the model, then run the context-specific
        // terminal action (restart pulses/mixer and/or the model-load tail).
        // The silence period is started before PLAY_MODEL_NAME() and the tail to
        // match the pre-refactor sequence (checkAll() ended with
        // START_SILENCE_PERIOD(), then the caller did PLAY_MODEL_NAME() + restart).
        if (s_ctx != WCC_STICK_MODE) START_SILENCE_PERIOD();
        {
          // The terminal pays what is owed, not what the last context would
          // have: a flight reset armed during the boot hold still ends in
          // pulsesStart(). Nothing is held from here on (and a restart must
          // transmit at once), so the hold is dropped before anything starts.
          uint8_t owed = s_owed;
          setOwed(0);
          if (owed & (OWES_MODEL_TAIL | OWES_PULSES)) PLAY_MODEL_NAME();
          // runtime switch: pulses were stopped in preModelLoad; restart them
          // and run the rest of the model-load tail (audio refs, LUA, failsafe)
          if (owed & OWES_MODEL_TAIL) postModelLoadFinish();
          // boot: postModelLoadFinish() already ran at load time (with the
          // mixer not yet started, so it skipped pulses); start pulses now
          if (owed & OWES_PULSES) pulsesStart();
          // stick-mode change: the caller stopped the mixer; restart it
          if (owed & OWES_MIXER) mixerTaskStart();
          // a flight reset alone owes nothing: it never stopped the pulses
        }
        s_state = WCS_IDLE;
        s_warnActive = false;
        s_entered = false;
        return;
    }
  }
}
