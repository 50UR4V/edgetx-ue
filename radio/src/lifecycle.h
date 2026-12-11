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
#include "lifecycle_record.h"

// The radio's lifecycle under the watchdog: boot to shutdown.
//
// Boot: the watchdog is armed as soon as the radio keeps itself powered (after
// the power-on hold, or at once after a reset) and every boot step gets a time
// budget (lifecycleStage): a step that stalls restarts the radio instead of
// leaving it on and frozen. The steps are recorded where a reset does not
// erase them, so the next boot can say where it stopped and, after repeated
// stops in boot, start in safe mode.
//
// Run: the mixer feeds the watchdog only while the menus task keeps going
// round its loop (lifecycleMenusBeat / lifecycleMenusAlive), except while the
// RF is on: a stuck screen task never resets a radio that is transmitting.
//
// All of these are called from the menus task, except lifecycleMenusAlive()
// (mixer task).

// Start of edgeTxInit(): read what the last boot left, before anything writes
void lifecycleBootBegin();
// Arm the watchdog (once; later calls do nothing)
void lifecycleArmBootWatchdog();
// Enter a stage: record it and give it its time budget (budget10ms 0: the
// stage's own, lifecycle::stageBudget)
void lifecycleStage(lifecycle::Stage stage, uint16_t budget10ms = 0);
// End of edgeTxInit(): the watchdog is armed, the pilot is told about a
// restart, and the mixer takes over feeding
void lifecycleBootEnd();
// First pass of the main loop: boot is over
void lifecycleRun();
// The main loop has ended: power off in progress
void lifecycleShutdown();

// The menus task went round its loop (each pass)
void lifecycleMenusBeat();
// Mixer task, before each feed: may the watchdog be fed?
bool lifecycleMenusAlive();

// This boot follows a watchdog reset in a boot stage (the RF was never on)
bool lifecycleStoppedInBoot();
// Repeated stops in boot: start without the optional link layer
bool lifecycleSafeMode();

// The stage the radio stopped in, if this boot follows a watchdog reset;
// lifecycle::STAGE_NONE otherwise. For a companion's diagnostics.
uint8_t ueLastResetStage();
// Consecutive watchdog resets in boot, this one included (0: none)
uint8_t ueBootResetCount();

// Called once, early in a safe-mode boot (before the serial ports open). The
// link layer implements it to stay off; nothing by default.
void ueSafeModeBoot();
