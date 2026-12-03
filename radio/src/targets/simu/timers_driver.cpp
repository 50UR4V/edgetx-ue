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

#include "timers_driver.h"
#include "simulib.h"

#include <atomic>
#include <chrono>
#include <thread>

using namespace std::chrono;

// A stand-in for the independent watchdog. It cannot reset the simulator;
// it counts, in 10 ms ticks, the longest time the firmware went without a
// feed once the watchdog was enabled, so that a test can tell whether a real
// radio would have been reset. As on the radio, watchdogSuspend() makes the
// timer interrupt (here: the ticker thread) feed for that many ticks.
static std::atomic<bool> _wdg_enabled{false};
static std::atomic<uint32_t> _wdg_suspend{0};
static std::atomic<uint32_t> _wdg_since_feed{0};
static std::atomic<uint32_t> _wdg_worst{0};
static std::atomic<uint32_t> _wdg_feeds{0};

void watchdogSuspend(unsigned int timeout) { _wdg_suspend = timeout; }

void watchdogInit(unsigned int)
{
  _wdg_since_feed = 0;
  _wdg_enabled = true;
}

void watchdogReset()
{
  _wdg_since_feed = 0;
  _wdg_feeds++;
}

static void watchdogTick()
{
  uint32_t suspend = _wdg_suspend;
  if (suspend) {
    _wdg_suspend.compare_exchange_strong(suspend, suspend - 1);
    watchdogReset();
  }
  if (!_wdg_enabled) return;
  uint32_t gap = ++_wdg_since_feed;
  uint32_t worst = _wdg_worst;
  while (gap > worst && !_wdg_worst.compare_exchange_weak(worst, gap)) {}
}

uint32_t simuWatchdogFeeds() { return _wdg_feeds; }

uint32_t simuWatchdogWorstGap(bool restart)
{
  return restart ? _wdg_worst.exchange(0) : _wdg_worst.load();
}

static const steady_clock::time_point _start = steady_clock::now();

uint32_t timersGetMsTick()
{
  return duration_cast<milliseconds>(steady_clock::now() - _start).count();
}

uint32_t timersGetUsTick()
{
  return duration_cast<microseconds>(steady_clock::now() - _start).count();
}

// Stands in for the radio's 1 kHz hardware timer: a thread of its own that
// advances the firmware time base every 10 ms, whatever the timer task (which
// runs per10ms() and every software timer) is doing.
static std::thread _ticker;
static std::atomic<bool> _ticker_running{false};

void simuTimeBaseStart()
{
  if (_ticker_running.exchange(true)) return;
  _ticker = std::thread([]() {
    auto next = steady_clock::now();
    while (_ticker_running) {
      next += milliseconds(10);
      std::this_thread::sleep_until(next);
      per10msIsr();
      watchdogTick();
    }
  });
}

void simuTimeBaseStop()
{
  if (!_ticker_running.exchange(false)) return;
  if (_ticker.joinable()) _ticker.join();
}

