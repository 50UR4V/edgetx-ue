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

#include "alerts.h"

#include "edgetx_core.h"
#include "notices.h"
#include "sdcard.h"
#include "hal/key_driver.h"
#include "warning_checks.h"
#include "trainer.h"
#include "telemetry/telemetry.h"

#include <string.h>

// The radio's words for each id: the strings the screens used before the ids
// existed, so nothing a pilot reads changes.
const char* alertTitle(AlertId id)
{
  switch (id) {
    case ALERT_CHECK_SD_FULL:         return STR_SD_CARD;
    case ALERT_CHECK_THROTTLE:        return STR_THROTTLE_UPPERCASE;
    case ALERT_CHECK_SWITCHES:        return STR_SWITCHWARN;
    case ALERT_CHECK_FAILSAFE:        return STR_FAILSAFEWARN;
    case ALERT_CHECK_MULTI_LOWPOWER:  return "MULTI";
    case ALERT_CHECK_CHECKLIST:       return STR_CHECKLIST;
    case ALERT_BOOT_KEYS_STUCK:       return STR_KEYSTUCK;
    case ALERT_BOOT_RTC_BATTERY:      return STR_BATTERY;
    case ALERT_BOOT_SOUND_OFF:        return STR_ALARMSWARN;
    case ALERT_BOOT_RESTARTED:        return "Restarted";
    case ALERT_ANTENNA_BAD:           return STR_WARNING;
    case ALERT_STORAGE_ERROR:         return STR_STORAGE_WARNING;
    case ALERT_CURVES_REPAIRED:       return "Invalid curve data repaired";
    case ALERT_BIND_DONE:             return STR_BIND_OK;
    case ALERT_FW_UPDATE_FAILED:      return STR_FIRMWARE_UPDATE_ERROR;
    case ALERT_FW_UPDATE_DONE:        return STR_FIRMWARE_UPDATE_SUCCESS;
    case ALERT_MULTI_FAILSAFE:        return STR_NO_FAILSAFE;
    case ALERT_RSSI_LOW:              return STR_LOWALARM;
    case ALERT_RSSI_CRITICAL:         return STR_CRITICALALARM;
    case ALERT_TELEMETRY_LOST:        return STR_MENUTELEMETRY;
    case ALERT_TX_BATTERY_LOW:        return STR_BATTERYWARNING;
    case ALERT_TRAINER_LOST:          return STR_TRAINER;
    default:                          return STR_WARNING;
  }
}

const char* alertMessage(AlertId id)
{
  switch (id) {
    case ALERT_CHECK_SD_FULL:         return STR_SDCARD_FULL;
    case ALERT_CHECK_THROTTLE:        return STR_THROTTLE_NOT_IDLE;
    case ALERT_CHECK_FAILSAFE:        return STR_NO_FAILSAFE;
    case ALERT_CHECK_MULTI_LOWPOWER:  return STR_WARN_MULTI_LOWPOWER;
    case ALERT_BOOT_RTC_BATTERY:      return STR_WARN_RTC_BATTERY_LOW;
    case ALERT_BOOT_SOUND_OFF:        return STR_ALARMSDISABLED;
    case ALERT_ANTENNA_BAD:           return STR_ANTENNAPROBLEM;
    case ALERT_CURVES_REPAIRED:       return "check your curves, logic switches";
    default:                          return nullptr;
  }
}

// The alert table -----------------------------------------------------------

// Notices live here between their slot and their acknowledge
#define MAX_TABLE_NOTICES 4

struct TableNotice {
  AlertEntry entry;
  tmr10ms_t since;
};

static AlertTable s_table;
static TableNotice s_notices[MAX_TABLE_NOTICES];
static uint8_t s_noticeCount = 0;
static uint8_t s_noticeGen = 0;
static AlertRemoteAckPolicy s_remotePolicy = nullptr;

// The card-full condition reads the card: not every cycle
static bool s_sdFull = false;
static tmr10ms_t s_sdReadAt = 0;
static bool s_sdRead = false;

#if !defined(GUI)
// Without a screen nobody dismisses a notice on the radio: it stays this long
// for anything else that presents it (a link), then goes
constexpr tmr10ms_t NOTICE_LIFETIME = 6000;  // 60 s
#endif

static AlertId checkAlertId(WarningCheckState state)
{
  switch (state) {
    case WCS_CHECK_KEYS:      return ALERT_BOOT_KEYS_STUCK;
    case WCS_CHECK_SD:        return ALERT_CHECK_SD_FULL;
    case WCS_CHECK_THROTTLE:  return ALERT_CHECK_THROTTLE;
    case WCS_CHECK_SWITCHES:  return ALERT_CHECK_SWITCHES;
    case WCS_CHECK_FAILSAFE:  return ALERT_CHECK_FAILSAFE;
    case WCS_CHECK_MULTI:     return ALERT_CHECK_MULTI_LOWPOWER;
    case WCS_CHECK_CHECKLIST: return ALERT_CHECK_CHECKLIST;
    default:                  return ALERT_NONE;
  }
}

static WarningCheckState checkStateOf(AlertId id)
{
  switch (id) {
    case ALERT_BOOT_KEYS_STUCK:      return WCS_CHECK_KEYS;
    case ALERT_CHECK_SD_FULL:        return WCS_CHECK_SD;
    case ALERT_CHECK_THROTTLE:       return WCS_CHECK_THROTTLE;
    case ALERT_CHECK_SWITCHES:       return WCS_CHECK_SWITCHES;
    case ALERT_CHECK_FAILSAFE:       return WCS_CHECK_FAILSAFE;
    case ALERT_CHECK_MULTI_LOWPOWER: return WCS_CHECK_MULTI;
    case ALERT_CHECK_CHECKLIST:      return WCS_CHECK_CHECKLIST;
    default:                         return WCS_IDLE;
  }
}

// Switches (p0) and pots (p1) away from where the model wants them, as the
// switch warning screen lists them (the pots as isSwitchWarningRequired()
// finds them)
static uint32_t switchesOutOfPlace(uint16_t& pots)
{
  uint32_t sw = 0;
  isSwitchWarningRequired(pots);
  for (int i = 0; i < switchGetMaxAllSwitches() && i < 32; i++) {
    if (!SWITCH_WARNING_ALLOWED(i)) continue;
    uint8_t warnState = g_model.getSwitchWarning(i);
    if (warnState && warnState != g_model.getSwitchStateForWarning(i))
      sw |= 1u << i;
  }
  return sw;
}

// Modules whose failsafe is not set, as isFailsafeWarningRequired() sees them
static uint32_t modulesWithoutFailsafe()
{
  uint32_t mask = 0;
  for (int i = 0; i < NUM_MODULES; i++) {
#if defined(MULTIMODULE)
    if (isModuleMultimodule(i)) break;
#endif
    if (isModuleFailsafeAvailable(i) &&
        g_model.moduleData[i].failsafeMode == FAILSAFE_NOT_SET)
      mask |= 1u << i;
  }
  return mask;
}

static void add(AlertEntry* list, uint8_t& n, AlertId id, uint8_t level,
                uint8_t flags, uint8_t gen = 0, uint32_t p0 = 0,
                uint16_t p1 = 0)
{
  if (n >= MAX_ALERTS) return;
  list[n++] = {id, level, flags, gen, p1, p0, nullptr, nullptr};
}

static void noticeIn(const AlertEntry& entry)
{
  // full: the oldest of the least urgent goes (never a check: they are not
  // kept here)
  if (s_noticeCount == MAX_TABLE_NOTICES) {
    uint8_t victim = 0;
    for (uint8_t i = 1; i < s_noticeCount; i++)
      if (s_notices[i].entry.level < s_notices[victim].entry.level)
        victim = i;
    memmove(&s_notices[victim], &s_notices[victim + 1],
            (s_noticeCount - victim - 1) * sizeof(TableNotice));
    s_noticeCount--;
  }
  TableNotice& n = s_notices[s_noticeCount++];
  n.entry = entry;
  n.entry.flags = ALERT_F_ACKABLE;
  n.entry.gen = ++s_noticeGen;
  n.since = get_tmr10ms();
}

static void noticeOut(uint8_t i)
{
  memmove(&s_notices[i], &s_notices[i + 1],
          (s_noticeCount - i - 1) * sizeof(TableNotice));
  s_noticeCount--;
}

void alertRaise(AlertId id, NoticeLevel level, uint32_t p0, uint16_t p1)
{
  noticeIn({id, (uint8_t)level, 0, 0, p1, p0, nullptr, nullptr});
}

// Rebuild the table from its sources; the sequence moves only when the
// result differs from what presenters last saw.
static void rebuild(bool cardAvailable)
{
  AlertEntry list[MAX_ALERTS];
  uint8_t n = 0;

  // the check on display
  WarningCheckState state = activeWarningCheck();
  AlertId checkId = checkAlertId(state);
  if (checkId != ALERT_NONE) {
    uint8_t flags = ALERT_F_CHECK | ALERT_F_ACKABLE;
    if (warningChecksHoldRf()) flags |= ALERT_F_HOLDS_RF;
    uint8_t level = NOTICE_WARNING;
    uint32_t p0 = 0;
    uint16_t p1 = 0;
    switch (state) {
      case WCS_CHECK_THROTTLE:
        flags |= ALERT_F_CONFIRM;
        p0 = g_model.enableCustomThrottleWarning
                 ? (uint8_t)g_model.customThrottleWarningPosition
                 : 0xFF;
        break;
      case WCS_CHECK_SWITCHES:
        flags |= ALERT_F_CONFIRM;
        p0 = switchesOutOfPlace(p1);
        break;
      case WCS_CHECK_FAILSAFE:
        p0 = modulesWithoutFailsafe();
        break;
      case WCS_CHECK_KEYS:
        p0 = readKeys();
        break;
      case WCS_CHECK_SD:
      case WCS_CHECK_MULTI:
        level = NOTICE_CAUTION;
        break;
      case WCS_CHECK_CHECKLIST:
        level = NOTICE_ADVISORY;
        break;
      default:
        break;
    }
    add(list, n, checkId, level, flags, warningCheckGen(), p0, p1);
  }

  // conditions: a check that was passed is not gone while its cause lasts
  if (cardAvailable &&
      (!s_sdRead || (tmr10ms_t)(get_tmr10ms() - s_sdReadAt) >= 3000)) {
    s_sdFull = sdIsFull();
    s_sdRead = true;
    s_sdReadAt = get_tmr10ms();
  }
  if (s_sdFull && checkId != ALERT_CHECK_SD_FULL)
    add(list, n, ALERT_CHECK_SD_FULL, NOTICE_CAUTION, ALERT_F_CONDITION);
  uint32_t noFailsafe = modulesWithoutFailsafe();
  if (checkId != ALERT_CHECK_FAILSAFE && noFailsafe)
    add(list, n, ALERT_CHECK_FAILSAFE, NOTICE_WARNING, ALERT_F_CONDITION, 0,
        noFailsafe);
#if defined(MULTIMODULE)
  if (checkId != ALERT_CHECK_MULTI_LOWPOWER && isMultiLowPowerWarningRequired())
    add(list, n, ALERT_CHECK_MULTI_LOWPOWER, NOTICE_CAUTION, ALERT_F_CONDITION);
#endif

  // alarm conditions: the states behind the alarm sounds, read where they are
  // kept (nothing changes in how or when the sounds play). No live values in
  // them (RSSI, voltage): the table changes only when a condition does.
  if (!g_model.disableTelemetryWarning && TELEMETRY_STREAMING()) {
    if (TELEMETRY_RSSI() < g_model.rfAlarms.critical)
      add(list, n, ALERT_RSSI_CRITICAL, NOTICE_WARNING, ALERT_F_CONDITION);
    else if (TELEMETRY_RSSI() < g_model.rfAlarms.warning)
      add(list, n, ALERT_RSSI_LOW, NOTICE_CAUTION, ALERT_F_CONDITION);
  }
  if (telemetryState == TELEMETRY_KO)
    add(list, n, ALERT_TELEMETRY_LOST, NOTICE_WARNING, ALERT_F_CONDITION);
  if (IS_TXBATT_WARNING())
    add(list, n, ALERT_TX_BATTERY_LOW, NOTICE_CAUTION, ALERT_F_CONDITION);
  if (trainerSignalLost())
    add(list, n, ALERT_TRAINER_LOST, NOTICE_CAUTION, ALERT_F_CONDITION);

  // notices, the most urgent first, in the order they came
  for (int level = NOTICE_LEVELS - 1; level >= 0; level--) {
    for (uint8_t i = 0; i < s_noticeCount; i++) {
      if (s_notices[i].entry.level == level && n < MAX_ALERTS)
        list[n++] = s_notices[i].entry;
    }
  }

  if (n != s_table.count ||
      memcmp(list, s_table.entries, n * sizeof(AlertEntry)) != 0) {
    memcpy(s_table.entries, list, n * sizeof(AlertEntry));
    s_table.count = n;
    s_table.seq++;
  }
}

static bool s_cardAvailable = true;

void alertsRun(bool cardAvailable)
{
  s_cardAvailable = cardAvailable;

  Notice notice;
  while (noticeTake(notice)) {
    noticeIn({notice.id, (uint8_t)notice.level, 0, 0, notice.p1, notice.p0,
              notice.text, notice.info});
  }

#if !defined(GUI)
  tmr10ms_t now = get_tmr10ms();
  for (uint8_t i = 0; i < s_noticeCount;) {
    if ((tmr10ms_t)(now - s_notices[i].since) >= NOTICE_LIFETIME) noticeOut(i);
    else i++;
  }
#endif

  rebuild(cardAvailable);
}

const AlertTable& alertsTable() { return s_table; }

bool alertsChanged(uint16_t& lastSeq)
{
  if (lastSeq == s_table.seq) return false;
  lastSeq = s_table.seq;
  return true;
}

const AlertEntry* alertFind(AlertId id)
{
  for (uint8_t i = 0; i < s_table.count; i++)
    if (s_table.entries[i].id == id) return &s_table.entries[i];
  return nullptr;
}

void alertsSetRemoteAckPolicy(AlertRemoteAckPolicy policy)
{
  s_remotePolicy = policy;
}

AlertAckResult alertAck(AlertId id, uint8_t gen, AlertAckSource source,
                        bool confirmed)
{
  const AlertEntry* entry = nullptr;
  bool conditionOnly = false;
  for (uint8_t i = 0; i < s_table.count; i++) {
    const AlertEntry& e = s_table.entries[i];
    if (e.id != id) continue;
    if (e.flags & ALERT_F_CONDITION) { conditionOnly = true; continue; }
    if (e.gen == gen) entry = &e;
  }
  if (!entry) return conditionOnly ? ALERT_ACK_REFUSED : ALERT_ACK_STALE;
  if (!(entry->flags & ALERT_F_ACKABLE)) return ALERT_ACK_REFUSED;

  if (source == ALERT_ACK_REMOTE) {
    if (s_remotePolicy && !s_remotePolicy(*entry)) return ALERT_ACK_REFUSED;
    if ((entry->flags & ALERT_F_CONFIRM) && !confirmed)
      return ALERT_ACK_UNCONFIRMED;
  }

  if (entry->flags & ALERT_F_CHECK) {
    acknowledgeWarningCheck(checkStateOf(id), gen);
    if (source == ALERT_ACK_REMOTE) {
      // the pilot holding the radio hears that a check was passed elsewhere
      // (an alarm-class sound: it plays in the "alarms only" beep mode too)
      AUDIO_ERROR();
#if defined(HAPTIC)
      haptic.play(15, 3, PLAY_NOW);
#endif
    }
    return ALERT_ACK_DONE;
  }

  for (uint8_t i = 0; i < s_noticeCount; i++) {
    if (s_notices[i].entry.id == id && s_notices[i].entry.gen == gen) {
      noticeOut(i);
      rebuild(s_cardAvailable);
      return ALERT_ACK_DONE;
    }
  }
  return ALERT_ACK_STALE;
}

void alertsReset()
{
  noticesReset();
  s_noticeCount = 0;
  s_table.count = 0;
  s_table.seq++;
  s_sdRead = false;
  s_remotePolicy = nullptr;
}
