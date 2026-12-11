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

#include "lifecycle.h"
#include "tasks.h"
#include "mixer_task.h"
#include "mixer_scheduler.h"

#include "os/task.h"

#include "edgetx_core.h"
#include "switches.h"
#include "hal/usb_driver.h"

#include "hal/watchdog_driver.h"

#include <atomic>

#if defined(HALL_SYNC) && !defined(SIMU)
#include "stm32_gpio.h"
#include "hal/gpio.h"
#endif

#if defined(FLYSKY_GIMBAL)
  #include "flysky_gimbal_driver.h"
#endif

task_handle_t mixerTaskId;
TASK_DEFINE_STACK(mixerStack, MIXER_STACK_SIZE);

// mixer hold this mutex while computing
// channels and sending them out
static mutex_handle_t mixerMutex;

// The lock can be taken again by the task that holds it: the model arena
// takes it for every operation that moves model data, and is called by code
// that already holds it (and by the mixer itself). The RTOS mutex is not
// recursive, so the owner and the depth are kept here. Reading the owner
// without the lock is safe: it equals the caller only if the caller wrote it.
// Before mixerTaskInit() there is no mixer to keep out (and no mutex): the
// boot model load runs then, and the lock functions do nothing.
static bool mixerMutexCreated = false;
static std::atomic<void*> mixerLockOwner{nullptr};
static uint8_t mixerLockDepth = 0;

// The mixer will start in 'paused' mode
// and start working properly once
// mixerTaskStart() has been called.
static bool _mixer_started = false;
static bool _mixer_running = false;

// Set while the pre-flight checks hold the RF off and owe the start: until
// they release it, nothing else starts the mixer (mixerTaskHoldStart()).
static bool _start_held = false;

static bool mixerLockEnter(bool wait)
{
  if (!mixerMutexCreated) return true;
  void* me = task_current();
  if (mixerLockOwner != me) {
    if (wait) mutex_lock(&mixerMutex);
    else if (!mutex_trylock(&mixerMutex)) return false;
    mixerLockOwner = me;
  }
  // 0 whenever nobody holds the lock
  mixerLockDepth++;
  return true;
}

void mixerTaskLock()
{
  mixerLockEnter(true);
}

// returns true if the lock could be acquired
bool mixerTaskTryLock()
{
  return mixerLockEnter(false);
}

void mixerTaskUnlock()
{
  if (!mixerMutexCreated) return;
  if (--mixerLockDepth == 0) {
    mixerLockOwner = nullptr;
    mutex_unlock(&mixerMutex);
  }
}

void mixerTaskInit()
{
  mixerSchedulerInit();
  mutex_create(&mixerMutex);
  mixerMutexCreated = true;
  task_create(&mixerTaskId, mixerTask, "mixer", mixerStack, MIXER_STACK_SIZE,
              MIXER_TASK_PRIO);
  mixerSchedulerStart();
}

bool mixerTaskStarted()
{
  return _mixer_started;
}

void mixerTaskHoldStart(bool hold)
{
  _start_held = hold;
}

bool mixerTaskStartHeld()
{
  return _start_held;
}

void mixerTaskStart()
{
  if (_start_held) return;
  _mixer_started = true;
  _mixer_running = true;
}

void mixerTaskStop()
{
  mixerTaskLock();
  _mixer_running = false;
  mixerTaskUnlock();
}

bool mixerTaskRunning()
{
  return _mixer_running;
}

volatile uint16_t timeForcePowerOffPressed = 0;

bool isForcePowerOffRequested()
{
  if (pwrOffPressed()) {
    if (timeForcePowerOffPressed == 0) {
      timeForcePowerOffPressed = get_tmr10ms();
    }
    else {
      uint16_t delay = (uint16_t)get_tmr10ms() - timeForcePowerOffPressed;
      if (delay > 1000/*10s*/) {
        return true;
      }
    }
  }
  else {
    resetForcePowerOffRequest();
  }
  return false;
}

constexpr uint8_t MIXER_FREQUENT_ACTIONS_PERIOD = 5 /*ms*/;
constexpr uint8_t MIXER_MAX_PERIOD = MAX_REFRESH_RATE / 1000 /*ms*/;

void execMixerFrequentActions()
{
#if defined(IMU)
  gyroWakeup();
#endif

#if defined(BLUETOOTH)
  bluetooth.wakeup();
#endif
}

__attribute__((weak)) void customMixerActions() {}

void mixerTask()
{
  while (task_running()) {

    int timeout = 0;
    for (; timeout < MIXER_MAX_PERIOD; timeout += MIXER_FREQUENT_ACTIONS_PERIOD) {

      // run periodicals before waiting for the trigger
      // to keep the delay short
      execMixerFrequentActions();

      // mixer flag triggered?
      if (!mixerSchedulerWaitForTrigger(MIXER_FREQUENT_ACTIONS_PERIOD)) {
        break;
      }
    }

#if defined(DEBUG_MIXER_SCHEDULER)
    gpio_set(EXTMODULE_TX_GPIO);
    gpio_clear(EXTMODULE_TX_GPIO);
#endif

    // re-enable trigger
    mixerSchedulerEnableTrigger();

#if defined(SIMU)
    if (pwrCheck() == e_power_off) {
      return;
    }
#else
    // Emergency power OFF: in case the UI is not functional anymore
    // or maybe locked, this will effectively shutdown and cut power.
    if (isForcePowerOffRequested()) {
      boardOff();
    }
#endif

    if (_mixer_running) {

      uint32_t t0 = timersGetUsTick();

      DEBUG_TIMER_START(debugTimerMixer);
      mixerTaskLock();

      doMixerCalculations();

      // Radio specific mixer actions
      customMixerActions();

      pulsesSendChannels();
      doMixerPeriodicUpdates();

      // TODO: what are these for???
      DEBUG_TIMER_START(debugTimerMixerCalcToUsage);
      DEBUG_TIMER_SAMPLE(debugTimerMixerIterval);

      mixerTaskUnlock();
      DEBUG_TIMER_STOP(debugTimerMixer);

#if defined(STM32) && !defined(SIMU)
      if (getSelectedUsbMode() == USB_JOYSTICK_MODE) {
        usbJoystickUpdate();
      }
#endif

      t0 = timersGetUsTick() - t0;
      if (t0 > maxMixerDuration)
        maxMixerDuration = t0;
    }

    // This task is the one that feeds the watchdog, once per pass, whether
    // or not the mixer is running: the loop above wakes at least every
    // MIXER_MAX_PERIOD. A mixer held off (pre-flight checks, a model load, a
    // stick mode change) is not a hung radio and must not be reset; a pass
    // that hangs in the calculations above, or on the mixer lock, never gets
    // here and still is.
    // The menus task must be alive too (lifecycle.h): a stalled screen task
    // with the RF off restarts the radio; with the RF on it never does.
    if (lifecycleMenusAlive()) WDG_RESET();
  }
}

void doMixerCalculations()
{
  static tmr10ms_t lastTMR = 0;

  tmr10ms_t tmr10ms = get_tmr10ms();

#if defined(HALL_SYNC) && !defined(SIMU)
  gpio_set(HALL_SYNC);
#endif

#if defined(DEBUG_LATENCY_MIXER_RF) || defined(DEBUG_LATENCY_RF_ONLY)
  static tmr10ms_t lastLatencyToggle = 0;
  if (tmr10ms - lastLatencyToggle >= 10) {
    lastLatencyToggle = tmr10ms;
    toggleLatencySwitch();
  }
#endif

  uint8_t tick10ms = (tmr10ms >= lastTMR ? tmr10ms - lastTMR : 1);
  // handle tick10ms overrun
  // correct overflow handling costs a lot of code; happens only each 11 min;
  // therefore forget the exact calculation and use only 1 instead; good compromise
  lastTMR = tmr10ms;

  DEBUG_TIMER_START(debugTimerGetAdc);
  getADC();
  DEBUG_TIMER_STOP(debugTimerGetAdc);

  DEBUG_TIMER_START(debugTimerGetSwitches);
  getSwitchesPosition(!s_mixer_first_run_done);
  DEBUG_TIMER_STOP(debugTimerGetSwitches);

  DEBUG_TIMER_START(debugTimerEvalMixes);
  evalMixes(tick10ms);
  DEBUG_TIMER_STOP(debugTimerEvalMixes);

#if defined(HALL_SYNC) && !defined(SIMU)
  gpio_clear(HALL_SYNC);
#endif
}
