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

#include "os/task.h"

// needed by the mixer scheduler
extern task_handle_t mixerTaskId;

// function running the mixer task
void mixerTask();

// init, create and start the OS task itself
void mixerTaskInit();

// return true if the mixer has
// already started at least once since boot
bool mixerTaskStarted();

// start the main computations
// and pushing channels out
//
// Please note: there is no guarantee as to when the next computation
//              will be running. This is merely settings a flag allowing
//              the main loop to run.
//
void mixerTaskStart();

// The start belongs to the pre-flight checks (warning_checks.h) while they
// hold the RF off: mixerTaskStart() and pulsesStart() then return without
// starting anything, whoever calls them (a model reload when USB mass storage
// is left, a module restart, the stop/start pair around a model edit), and
// the checks start the mixer themselves once they have passed. Only the
// checks call this.
void mixerTaskHoldStart(bool hold);
bool mixerTaskStartHeld();

// stop the mixer (without exiting). It can be restarted at
// any moment with `mixerTaskStart()`.
//
// Please note: the mixer computation and channel pushing is guaranteed
//              to be stoppped as we lock the main mutex when setting
//              the running flag. This means that mixer data and modules
//              can be handled safely without interferences.
//
void mixerTaskStop();

// hint at whether or not the mixer task should be running
//
// Please note: there is no guarantee on anything, this is just returning
//              a combination of running and exit flags.
//
bool mixerTaskRunning();

//
// Lock / unlock functions: use with care!
//
// The mixer holds this lock for a whole cycle, so whoever holds it knows the
// mixer is between cycles. The task that holds it may take it again (it
// counts), and before the mixer task exists the functions do nothing.
//
void mixerTaskLock();
void mixerTaskUnlock();

// returns true if the lock could be acquired
bool mixerTaskTryLock();

// Keeps the mixer out for the length of a scope. Anything that moves model
// data the mixer reads (the model arena does, on every insert, delete, grow
// and trim) holds one.
struct MixerExclusion {
  MixerExclusion() { mixerTaskLock(); }
  ~MixerExclusion() { mixerTaskUnlock(); }
  MixerExclusion(const MixerExclusion&) = delete;
  MixerExclusion& operator=(const MixerExclusion&) = delete;
};

