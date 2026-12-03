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

// The radio's side of "no display": what the rest of the firmware calls when
// it wants something shown, built when GUI=NO. Every function here is one a
// GUI family (128x64, 212x64, colorlcd) implements with pixels.
//
// The list is the interface between the firmware core and whatever presents
// it. Keep it short: a new entry means the core has grown a new way of
// depending on a screen.

#include "edgetx.h"
#include "hal/abnormal_reboot.h"
#include "notices.h"
#include "alerts.h"
#include "warning_checks.h"

// The board's LCD driver, when the radio has a panel, still sends a frame
// buffer to it. It stays blank.
pixel_t displayBuf[DISPLAY_BUFFER_SIZE];

void lcdClear() { memset(displayBuf, 0, sizeof(displayBuf)); }

void startSplash() {}
void drawStartupAnimation(uint32_t, uint32_t) {}
void drawShutdownAnimation(uint32_t, uint32_t, const char*) {}
void drawSleepBitmap() {}

// "Set screen" special function: there is none to set
void showTelemScreen(uint8_t) {}

// Nothing can be shown: light the error LED where the board has one, stay
// here, keep the watchdog quiet and let the power switch work.
void runFatalErrorScreen(const char*)
{
  LED_ERROR_BEGIN();
  while (true) {
    WDG_RESET();
    if (pwrCheck() == e_power_off) {
      boardOff();
      return;  // only in the simulator
    }
  }
}

// A sound by urgency, and for a warning the error LED for three seconds
// where the board has one
static tmr10ms_t ledOffAt = 0;

static void announce(uint8_t level)
{
  switch (level) {
    case NOTICE_WARNING:
      AUDIO_ERROR();
      LED_ERROR_BEGIN();
      ledOffAt = get_tmr10ms() + 300;
      break;
    case NOTICE_CAUTION:
      AUDIO_WARNING1();
      break;
    default:
      AUDIO_KEY_PRESS();
      break;
  }
}

// The start-up and model-load checks (warning_checks.h) with no screen and
// possibly no keys, read from the alert table (alerts.h):
//
// - throttle not idle, switches or pots out of place: the state machine keeps
//   the RF off until the controls are where the model wants them. Nothing to
//   do here but say so, and repeat it while it lasts.
// - SD card full, failsafe not set, MULTI low power: on a screen these wait
//   for a key. Here they are announced once and acknowledged, which is what
//   pressing the key does. They stay in the table as conditions for as long
//   as their cause lasts, for anything else that presents it (a link).
// - model checklist: cannot be shown; the state machine skips it without GUI.
void presentWarningChecks()
{
  static AlertId told = ALERT_NONE;
  static uint8_t toldGen = 0;
  static tmr10ms_t lastSaid = 0;

  const AlertEntry* check = nullptr;
  const AlertTable& table = alertsTable();
  for (uint8_t i = 0; i < table.count; i++)
    if (table.entries[i].flags & ALERT_F_CHECK) check = &table.entries[i];

  if (!check) {
    if (told != ALERT_NONE) LED_ERROR_END();
    told = ALERT_NONE;
    return;
  }

  // a position check is passed by moving the control, nothing else here
  bool held = (check->flags & ALERT_F_CONFIRM) ||
              check->id == ALERT_BOOT_KEYS_STUCK;
  tmr10ms_t now = get_tmr10ms();

  // A held check keeps the error LED on for as long as it lasts, whatever
  // the sound settings are: with the radio in quiet mode it is otherwise a
  // radio that silently does not transmit.
  if (held) LED_ERROR_BEGIN();

  if (check->id != told || check->gen != toldGen) {
    announce(NOTICE_WARNING);
    told = check->id;
    toldGen = check->gen;
    lastSaid = now;
  } else if (held && (tmr10ms_t)(now - lastSaid) >= 300) {
    // still waiting for the pilot: say so again every 3 s, and by haptic
    // too, which the sound settings do not silence
    lastSaid = now;
    AUDIO_ERROR();
#if defined(HAPTIC)
    haptic.play(15, 3, PLAY_NOW);
#endif
  }

  if (!held) alertAck(check->id, check->gen, ALERT_ACK_LOCAL);
}

// Notices (notices.h) without a screen: each one is announced once when it
// enters the alert table. It stays there for anything else that presents it
// (a link) until acknowledged there or until it expires.
void presentNotices()
{
  static uint8_t lastGen = 0;
  static bool any = false;

  const AlertTable& table = alertsTable();
  uint8_t newest = lastGen;
  bool newestSet = any;
  int8_t urgent = -1;
  for (uint8_t i = 0; i < table.count; i++) {
    const AlertEntry& e = table.entries[i];
    if (e.flags & (ALERT_F_CHECK | ALERT_F_CONDITION)) continue;
    // notice generations only grow (modulo 256): newer than the last told
    if (!any || (int8_t)(e.gen - lastGen) > 0) {
      if ((int8_t)e.level > urgent) urgent = e.level;
      if (!newestSet || (int8_t)(e.gen - newest) > 0) newest = e.gen;
      newestSet = true;
    }
  }
  if (urgent >= 0) {
    announce(urgent);
    lastGen = newest;
    any = true;
  }

  if (ledOffAt && (int32_t)(get_tmr10ms() - ledOffAt) >= 0) {
    ledOffAt = 0;
    LED_ERROR_END();
  }
}
