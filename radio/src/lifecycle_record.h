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

#pragma once

#include <stdint.h>

// Where the radio is in its life (boot steps, running, shutting down), kept
// where a watchdog reset does not erase it (lifecycle.cpp: an RTC backup
// register on STM32), so that a radio that stopped can tell where, and a
// radio that keeps stopping in the same place during boot can get out of it.
//
// Pure decisions only (no hardware): host-tested in tests/lifecycle_record.cpp.

namespace lifecycle {

// Stable numbers: they are shown to the pilot and leave the radio (a
// companion's diagnostics). Append only.
enum Stage : uint8_t {
  STAGE_NONE = 0,
  // boot, in the order edgeTxInit() runs them
  STAGE_POWER_ON = 1,         // power latched (startup animation done)
  STAGE_SD_LOGS = 2,          // SD card mounted, logs
  STAGE_LUA_INIT = 3,         // Lua state, widgets (colour)
  STAGE_STORAGE_READ = 4,     // storageReadAll(): radio and active model
  STAGE_BOOT_DEFAULTS = 5,    // defaults applied after the read
  STAGE_SERIAL_PORTS = 6,     // initSerialPorts()
  STAGE_AUDIO_FILES = 7,      // system sounds, audio queue
  STAGE_SPLASH_CHECKS = 8,    // splash, calibration or start-up checks
  STAGE_PULSES = 9,           // pulses, watchdog handed to the mixer
  STAGE_RADIO_SETTINGS = 10,  // radio.yml, read before the power-on animation
  STAGE_BOOT_LAST = STAGE_RADIO_SETTINGS,
  // after boot
  STAGE_RUN = 16,             // main loop
  STAGE_SHUTDOWN = 17,        // power off in progress
  STAGE_UI_STALLED = 18,      // the menus task stopped running (RF off)
};

inline bool isBootStage(uint8_t s) { return s >= STAGE_POWER_ON && s <= STAGE_BOOT_LAST; }

inline const char* stageName(uint8_t s)
{
  switch (s) {
    case STAGE_POWER_ON:       return "power on";
    case STAGE_SD_LOGS:        return "SD card, logs";
    case STAGE_LUA_INIT:       return "Lua";
    case STAGE_STORAGE_READ:   return "reading models";
    case STAGE_BOOT_DEFAULTS:  return "radio defaults";
    case STAGE_SERIAL_PORTS:   return "serial ports";
    case STAGE_AUDIO_FILES:    return "sounds";
    case STAGE_SPLASH_CHECKS:  return "splash, checks";
    case STAGE_PULSES:         return "starting RF";
    case STAGE_RADIO_SETTINGS: return "radio settings";
    case STAGE_RUN:            return "running";
    case STAGE_SHUTDOWN:       return "shutting down";
    case STAGE_UI_STALLED:     return "screen task stalled";
    default:                   return "unknown";
  }
}

// The record: one 32-bit word. A word without the magic is no record (a
// first power-on, a radio whose backup domain was never opened): the radio
// then behaves exactly as before this record existed.
//   [31:16] magic  [15:8] consecutive watchdog resets in boot  [7:0] stage
constexpr uint32_t RECORD_MAGIC = 0x4C43;  // "LC"

inline uint32_t encode(uint8_t stage, uint8_t bootResets)
{
  return (RECORD_MAGIC << 16) | ((uint32_t)bootResets << 8) | stage;
}
inline bool valid(uint32_t record) { return (record >> 16) == RECORD_MAGIC; }
inline uint8_t stageOf(uint32_t record) { return record & 0xFF; }
inline uint8_t bootResetsOf(uint32_t record) { return (record >> 8) & 0xFF; }

// After this many watchdog resets in a row, each in a boot stage, the radio
// boots in safe mode (the optional link layer stays off) instead of trying
// the same thing again.
constexpr uint8_t SAFE_MODE_AFTER = 3;

struct BootVerdict {
  uint8_t lastStage;      // where the radio was when it last stopped (NONE: no record)
  uint8_t bootResets;     // consecutive watchdog resets in boot, this one included
  bool watchdogReset;     // this boot follows a watchdog reset
  bool stoppedInBoot;     // ...that hit the radio in a boot stage: the RF was never started
  bool safeMode;
};

// What this boot makes of the record left by the last one
inline BootVerdict onBoot(uint32_t record, bool watchdogReset)
{
  BootVerdict v{STAGE_NONE, 0, watchdogReset, false, false};
  if (!valid(record)) return v;
  v.lastStage = stageOf(record);
  if (watchdogReset && isBootStage(v.lastStage)) {
    v.stoppedInBoot = true;
    uint8_t n = bootResetsOf(record);
    v.bootResets = n < 0xFF ? n + 1 : 0xFF;
  }
  v.safeMode = v.bootResets >= SAFE_MODE_AFTER;
  return v;
}

// How long each boot stage may take before the watchdog restarts the radio,
// in 10 ms ticks (watchdogSuspend() units: the timer interrupt feeds the
// watchdog for that long). Generous: these catch a stall, not a slow card.
inline uint16_t stageBudget(uint8_t s)
{
  switch (s) {
    case STAGE_RADIO_SETTINGS:  // SD mount and radio.yml
    case STAGE_POWER_ON:        // SD mount (a large FAT32 card counts its free space), logs
    case STAGE_LUA_INIT:        // colour: every widget script
    case STAGE_STORAGE_READ:    // model YAML
    case STAGE_AUDIO_FILES:     // a stat for each system sound
      return 1500;              // 15 s
    case STAGE_SPLASH_CHECKS:   // plus the splash's own wait (SPLASH_TIMEOUT, up to 15 s), added by the caller
      return 1000;              // 10 s
    default:
      return 500;               // 5 s
  }
}

// Liveness of the menus task, checked by the mixer before each feed. The
// longest legitimate stall found in the menus task without a feed of its own
// is a free-space count of a large FAT32 card (several seconds on SPI); twice
// that, with margin.
constexpr uint32_t MENUS_LIVENESS_MS = 20000;

enum Liveness : uint8_t {
  LIVE_FEED,   // feed the watchdog
  LIVE_STALL,  // the menus task stalled with the RF off: let the watchdog restart the radio
};

// running: the main loop has started (boot is the boot watchdog's job);
// shuttingDown: the menus task left its loop on purpose; ageMs: since the
// menus task last went round its loop; rfOn: the mixer and pulses run.
// A stalled menus task with the RF on is never a reason to reset: the control
// loop keeps flying (a restart in the air costs about a second of RF), and the
// mixer's own 10 s power-off hold still works.
inline Liveness liveness(bool running, bool shuttingDown, uint32_t ageMs, bool rfOn)
{
  if (!running || shuttingDown) return LIVE_FEED;
  if (ageMs < MENUS_LIVENESS_MS) return LIVE_FEED;
  return rfOn ? LIVE_FEED : LIVE_STALL;
}

}  // namespace lifecycle
