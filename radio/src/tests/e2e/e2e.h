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

#include "edgetx.h"
#include "simulib.h"
#include "tasks/mixer_task.h"

#include <atomic>
#include <functional>
#include <vector>

#define E2E_MAX_ANALOG 32

// ADC image the firmware samples (0..4096, centre 2048)
extern std::atomic<uint16_t> e2eAnalog[E2E_MAX_ANALOG];
// bytes of audio the firmware has produced so far
extern std::atomic<uint32_t> e2eAudioBytes;

// How the firmware is started for a scenario
enum E2eBoot : uint8_t {
  E2E_BOOT_PLAIN,            // no start-up checks: the radio is flying at once
  E2E_BOOT_CHECKS,           // with the start-up safety checks on
  E2E_BOOT_RESTART,          // restarted by the watchdog, nothing was held
  E2E_BOOT_RESTART_IN_HOLD,  // restarted by the watchdog while the checks held the RF
  E2E_BOOT_CHECKS_KEY_HELD,  // with the checks, and a key held down from power-on
  E2E_BOOT_CHECKS_RTC_LOW,   // with the checks, and the RTC battery low
  E2E_BOOT_UE_AUX_FLOOD,     // UltraEdge: AUX1 in UltraEdge mode from power-up, a peer flooding it with garbage
  E2E_BOOT_RESTART_IN_BOOT,  // restarted by the watchdog in a boot step (serial ports)
  E2E_BOOT_RESTART_BOOT_LOOP,// ...for the third time in a row
};

// E2E_BOOT_UE_AUX_FLOOD: prepares the radio settings and starts the flooding peer before the firmware starts
// (scenarios_uelink.cpp, UltraEdge AUX-link builds only; a no-op elsewhere)
void e2eUeFloodStart();

struct E2eScenario {
  const char* name;
  void (*fn)();
  E2eBoot boot;
};

struct E2eRegister {
  E2eRegister(const char* name, void (*fn)(), E2eBoot boot = E2E_BOOT_PLAIN);
};

#define E2E_SCENARIO(name)                                \
  static void e2e_##name();                               \
  static E2eRegister e2e_reg_##name(#name, e2e_##name);   \
  static void e2e_##name()

// A scenario that boots with the start-up safety checks on. The firmware may
// still be holding the RF off when the scenario body starts.
#define E2E_SCENARIO_BOOT_CHECKS(name)                          \
  static void e2e_##name();                                     \
  static E2eRegister e2e_reg_##name(#name, e2e_##name, E2E_BOOT_CHECKS); \
  static void e2e_##name()

// A scenario with its own kind of start (E2eBoot)
#define E2E_SCENARIO_BOOT(name, boot)                           \
  static void e2e_##name();                                     \
  static E2eRegister e2e_reg_##name(#name, e2e_##name, boot);   \
  static void e2e_##name()

void e2eFail(const char* file, int line, const char* what);
#define E2E_CHECK(cond) \
  do { if (!(cond)) e2eFail(__FILE__, __LINE__, #cond); } while (0)

// Poll until cond() holds or timeoutMs of wall-clock passed (a bound, not a
// measurement). Returns the final cond().
bool e2eWaitFor(const std::function<bool()>& cond, uint32_t timeoutMs = 5000);
// Let the firmware run for a number of its own 10 ms ticks
void e2eWaitTicks(uint32_t ticks);
// All main sticks to one ADC value, everything else centred
void e2eSticks(uint16_t value);
// Host folder that is the radio's SD card for this run
const char* e2eSdPath();
// Edit g_model / g_eeGeneral while the mixer is held
void e2eWithModel(const std::function<void()>& edit);
// Run something on the firmware's menus task, as the radio's own menus would
// (loading or switching a model, anything that reads the SD card)
void e2eOnMenusTask(const std::function<void()>& fn);
