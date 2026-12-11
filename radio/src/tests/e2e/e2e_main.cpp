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

// End-to-end runtime tests: boot the whole firmware in the simulator library
// (every task on its own thread, storage on a scratch SD folder), drive the
// inputs and observe what the radio does. gtests-radio calls functions one at
// a time; this runs them the way the radio does.
//
// One scenario per process (the firmware keeps state in statics):
//   e2e-radio <scenario>      run it, exit 0 on success
//   e2e-radio --list          list scenarios
//
// Native threads have no priorities: these tests show function and ordering,
// not scheduling latency. Waits are bounded polls, never fixed sleeps, and
// time is measured in firmware ticks, not wall-clock.

#include "e2e.h"
#include "hal/abnormal_reboot.h"
#include "lifecycle_record.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <thread>
#include <unistd.h>

std::atomic<uint16_t> e2eAnalog[E2E_MAX_ANALOG];
std::atomic<uint32_t> e2eAudioBytes{0};

// -- host side of the simulator library --
uint16_t simuGetAnalog(uint8_t idx)
{
  return idx < E2E_MAX_ANALOG ? e2eAnalog[idx].load() : 2048;
}
void simuQueueAudio(const uint8_t*, uint32_t len) { e2eAudioBytes += len; }
void simuTrace(const char*) {}
// The colour UI waits for the host to take each frame before it draws the
// next one: a host thread acknowledges them (see boot()).
static std::atomic<bool> lcdFrameReady{false};
void simuLcdNotify() { lcdFrameReady = true; }
// simulib.cpp provides these itself on radios with aux serial ports
__attribute__((weak)) void simuAuxSerialStart(uint8_t, uint32_t, uint8_t) {}
__attribute__((weak)) void simuAuxSerialStop(uint8_t) {}
__attribute__((weak)) void simuAuxSerialSetBaudrate(uint8_t, uint32_t) {}
__attribute__((weak)) void simuAuxSerialSendBuffer(uint8_t, const uint8_t*, uint32_t) {}
// scenarios_uelink.cpp defines it in UltraEdge AUX-link builds
__attribute__((weak)) void e2eUeFloodStart() {}

static int failures = 0;
static std::string sdPath;

const char* e2eSdPath() { return sdPath.c_str(); }

void e2eFail(const char* file, int line, const char* what)
{
  fprintf(stderr, "  FAIL %s:%d  %s\n", file, line, what);
  failures++;
}

bool e2eWaitFor(const std::function<bool()>& cond, uint32_t timeoutMs)
{
  auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (std::chrono::steady_clock::now() < end) {
    if (cond()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return cond();
}

void e2eWaitTicks(uint32_t ticks)
{
  tmr10ms_t start = get_tmr10ms();
  e2eWaitFor([=]() { return (tmr10ms_t)(get_tmr10ms() - start) >= ticks; },
             ticks * 10 * 20 + 2000);
}

void e2eSticks(uint16_t value)
{
  for (uint8_t i = 0; i < E2E_MAX_ANALOG; i++) e2eAnalog[i] = 2048;
  for (uint8_t i = 0; i < MAX_STICKS; i++) e2eAnalog[i] = value;
}

void e2eWithModel(const std::function<void()>& edit)
{
  mixerTaskLock();
  edit();
  mixerTaskUnlock();
}

void e2eOnMenusTask(const std::function<void()>& fn)
{
  simuCallOnMenusTask(
      [](void* p) { (*static_cast<const std::function<void()>*>(p))(); },
      const_cast<void*>(static_cast<const void*>(&fn)));
}

static std::vector<E2eScenario>& scenarios()
{
  static std::vector<E2eScenario> s;
  return s;
}

E2eRegister::E2eRegister(const char* name, void (*fn)(), E2eBoot boot)
{
  scenarios().push_back({name, fn, boot});
}

static bool boot(E2eBoot how)
{
  // After a restart the firmware skips the start-up sequence; whether it then
  // holds the RF is its own decision, so wait as for a boot with checks.
  bool checks = (how != E2E_BOOT_PLAIN);
  if (how == E2E_BOOT_RESTART || how == E2E_BOOT_RESTART_IN_HOLD)
    simuSetRebootState(ARC_Watchdog, how == E2E_BOOT_RESTART_IN_HOLD);
  // where the radio was when it stopped (lifecycle_record.h)
  extern void simuSetLifecycleRecord(uint32_t);
  if (how == E2E_BOOT_RESTART || how == E2E_BOOT_RESTART_IN_HOLD)
    simuSetLifecycleRecord(lifecycle::encode(lifecycle::STAGE_RUN, 0));
  if (how == E2E_BOOT_RESTART_IN_BOOT || how == E2E_BOOT_RESTART_BOOT_LOOP) {
    simuSetRebootState(ARC_Watchdog, false);
    simuSetLifecycleRecord(lifecycle::encode(
        lifecycle::STAGE_SERIAL_PORTS, how == E2E_BOOT_RESTART_BOOT_LOOP ? 2 : 0));
  }

  namespace fs = std::filesystem;
  fs::path sd = fs::temp_directory_path() /
                ("edgetx-e2e-" + std::to_string((long)getpid()));
  fs::remove_all(sd);
  fs::create_directories(sd);
  sdPath = sd.string();

  e2eSticks(2048);
  simuInit();
  simuFatfsSetPaths(sd.c_str(), sd.c_str());
  simuCreateDefaults();
  std::thread([]() {
    for (;;) {
      if (lcdFrameReady.exchange(false)) simuLcdFlushed();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }).detach();
  extern uint16_t simuRtcBatteryVoltage;
  simuRtcBatteryVoltage = (how == E2E_BOOT_CHECKS_RTC_LOW) ? 150 : 300;
  if (how == E2E_BOOT_CHECKS_KEY_HELD) simuSetKey(KEY_EXIT, true);
  if (how == E2E_BOOT_UE_AUX_FLOOD) { checks = false; e2eUeFloodStart(); }
  if (checks) simuStartWithChecks();
  else simuStart(false);

  // Boot is complete once the GUI loop runs and the model is loaded: an edit
  // made earlier would be overwritten by the model load.
  // With the checks on, the firmware may rightly be holding the mixer and
  // the menus (and so the Lua scripts) back: initialised is all it will be.
  bool ok = e2eWaitFor([=]() {
#if defined(GUI)
    return checks ? simuInitDone : (simuIsBootComplete() && mixerTaskRunning());
#else
    // no GUI loop to report "boot complete"
    return simuInitDone && (checks || mixerTaskRunning());
#endif
  }, 30000);
  if (ok) e2eWaitTicks(20);
  if (!ok) fprintf(stderr, "  firmware did not finish booting\n");
  return ok;
}

int main(int argc, char** argv)
{
  if (argc < 2 || !strcmp(argv[1], "--list")) {
    for (auto& s : scenarios()) printf("%s\n", s.name);
    return argc < 2 ? 2 : 0;
  }
  for (auto& s : scenarios()) {
    if (strcmp(s.name, argv[1])) continue;
    printf("[ RUN  ] %s\n", s.name);
    if (!boot(s.boot)) failures++;
    else s.fn();
    printf(failures ? "[ FAIL ] %s\n" : "[  OK  ] %s\n", s.name);
    fflush(stdout);
    fflush(stderr);
    // The firmware threads are still running: leave without unwinding them.
    _exit(failures ? 1 : 0);
  }
  fprintf(stderr, "unknown scenario '%s'\n", argv[1]);
  return 2;
}
