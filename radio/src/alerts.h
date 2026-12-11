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

#pragma once

#include <stdint.h>

// What the radio tells the pilot, by number.
//
// Every start-up check, notice and alarm condition has a stable id. Code that
// raises one names it by id and, where it matters, gives one or two numbers
// (which switches are out of place, the custom idle position). The words are
// the presenter's: a screen looks them up in its own translations, a radio
// without a screen turns the level into a tone, and anything that relays them
// further (a companion link, a log) needs no text at all.
//
// Append only: ids are never renumbered or reused.
enum AlertId : uint8_t {
  ALERT_NONE = 0,

  // start-up and model-load checks (warning_checks.h)
  ALERT_CHECK_SD_FULL = 1,
  ALERT_CHECK_THROTTLE = 2,        // p0: custom idle position in %, or 0xFF
  ALERT_CHECK_SWITCHES = 3,        // p0: switches out of place, p1: pots
  ALERT_CHECK_FAILSAFE = 4,        // p0: modules without a failsafe
  ALERT_CHECK_MULTI_LOWPOWER = 5,
  ALERT_CHECK_CHECKLIST = 6,

  // start-up only
  ALERT_BOOT_KEYS_STUCK = 16,      // p0: the keys held
  ALERT_BOOT_RTC_BATTERY = 17,
  ALERT_BOOT_EXT_ANTENNA = 18,     // reserved: the antenna question stays on the radio
  ALERT_BOOT_SOUND_OFF = 19,
  ALERT_BOOT_RESTARTED = 20,      // p0: lifecycle stage it stopped in, p1: resets in boot in a row

  // one-off notices
  ALERT_ANTENNA_BAD = 32,
  ALERT_LOG_ERROR = 33,            // text: what went wrong
  ALERT_STORAGE_ERROR = 34,        // info: what went wrong
  ALERT_CURVES_REPAIRED = 35,
  ALERT_BIND_DONE = 36,
  ALERT_FW_UPDATE_FAILED = 37,     // info: what went wrong
  ALERT_FW_UPDATE_DONE = 38,
  ALERT_MULTI_FAILSAFE = 39,

  // conditions: on while their cause lasts
  ALERT_RSSI_LOW = 48,
  ALERT_RSSI_CRITICAL = 49,
  ALERT_TELEMETRY_LOST = 50,
  ALERT_TX_BATTERY_LOW = 51,
  ALERT_TRAINER_LOST = 52,

  // free text, for callers that have no id (Lua, old code): radio only
  ALERT_TEXT = 255,
};

// How urgent an alert is (notices.h uses the same levels)
enum NoticeLevel : uint8_t {
  NOTICE_ADVISORY,  // for information
  NOTICE_CAUTION,   // needs attention soon
  NOTICE_WARNING,   // needs attention now: taken before lower levels
  NOTICE_LEVELS
};

// The radio's own words for an alert: a title, and the line under it (may be
// null). For ALERT_TEXT there are none: the text travels with the alert.
const char* alertTitle(AlertId id);
const char* alertMessage(AlertId id);

// The alert table -----------------------------------------------------------
//
// Everything the radio has to tell the pilot right now, in one place, owned by
// the system half of the main loop (alertsRun(), menus task). Three kinds of
// entry:
//
//  - the check on display: the start-up / model-load check the machine of
//    warning_checks.h is waiting on, with whether it holds the RF off;
//  - notices: one-off messages (notices.h) drained from their slots;
//  - conditions: on while their cause lasts (a model without failsafe after
//    its check was passed, telemetry lost, TX battery low). Nothing to
//    acknowledge: they leave when the cause does.
//
// Presenters (each GUI family, the screenless presenter, a companion link)
// read the table; none of them takes from it, so every one of them sees every
// alert. An alert leaves the table when it is acknowledged (alertAck), when
// its cause is gone, or, for a notice on a radio without a screen, 60 s after
// it came in. The table is written and read in the menus task only.

enum AlertFlags : uint8_t {
  ALERT_F_HOLDS_RF = 1 << 0,   // the RF stays off until this has passed
  ALERT_F_CHECK = 1 << 1,      // the check on display (warning_checks.h)
  ALERT_F_ACKABLE = 1 << 2,    // alertAck() may pass it
  ALERT_F_CONFIRM = 1 << 3,    // a remote acknowledge must be a confirmed one
  ALERT_F_CONDITION = 1 << 4,  // on while its cause lasts
};

struct AlertEntry {
  AlertId id;
  uint8_t level;  // NoticeLevel
  uint8_t flags;  // AlertFlags
  uint8_t gen;    // which showing: an acknowledge must name it
  uint16_t p1;
  uint32_t p0;
  const char* text;  // radio only: a caller's own words, or null
  const char* info;  // radio only
};

#define MAX_ALERTS 12

struct AlertTable {
  uint16_t seq;  // changes with every change of the table
  uint8_t count;
  AlertEntry entries[MAX_ALERTS];  // check first, then by level
};

// Brings the table up to date: the check machine's state, the notices posted
// since, the conditions. Called once per main-loop cycle right after
// warningChecksRun(). cardAvailable: the SD card may be read (not handed to a
// USB host), for the card-full condition.
void alertsRun(bool cardAvailable = true);

// The table as of the last alertsRun() (menus task only)
const AlertTable& alertsTable();

// For a presenter: true once after each change of the table since the last
// call with the same lastSeq. Each presenter keeps its own lastSeq.
bool alertsChanged(uint16_t& lastSeq);

// The entry with that id, or null
const AlertEntry* alertFind(AlertId id);

// A notice from the menus task itself, straight into the table (no slot):
// start-up code and the presenters use it. Other tasks use noticePost().
void alertRaise(AlertId id, NoticeLevel level, uint32_t p0 = 0,
                uint16_t p1 = 0);

// Acknowledge: who is asking. LOCAL is the radio's own keys or presenter;
// REMOTE is anything else (a companion link, a script).
enum AlertAckSource : uint8_t { ALERT_ACK_LOCAL, ALERT_ACK_REMOTE };

enum AlertAckResult : uint8_t {
  ALERT_ACK_DONE,         // passed / dismissed
  ALERT_ACK_STALE,        // no such alert showing (passed meanwhile, other gen)
  ALERT_ACK_REFUSED,      // not acknowledgeable, or not from that source
  ALERT_ACK_UNCONFIRMED,  // a remote acknowledge of a position check must be
                          // a confirmed one
};

// Pass the check, or dismiss the notice, named by id and gen. A check
// passed from a remote source is announced on the radio (a beep and the
// haptic), so the pilot holding it knows.
AlertAckResult alertAck(AlertId id, uint8_t gen, AlertAckSource source,
                        bool confirmed = false);

// Who may acknowledge from a remote source. With no policy set, any remote
// acknowledge is allowed (position checks still need it confirmed). A radio
// that pairs its remote peers sets one.
typedef bool (*AlertRemoteAckPolicy)(const AlertEntry& entry);
void alertsSetRemoteAckPolicy(AlertRemoteAckPolicy policy);

// Empties the table and its notices (tests, simulator restart)
void alertsReset();
