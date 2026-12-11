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

#include "hal/abnormal_reboot.h"

// The simulator has no reset; a test sets what the firmware finds when it
// boots (simuSetRebootState)
static uint32_t _reboot_cause = ARC_None;
static bool _checks_hold = false;

void simuSetRebootState(uint32_t cause, bool checksHold)
{
  _reboot_cause = cause;
  _checks_hold = checksHold;
}

uint32_t abnormalRebootGetCause()
{
  return _reboot_cause;
}

void abnormalRebootSetChecksHold(bool held)
{
  _checks_hold = held;
}

bool abnormalRebootTakeChecksHold()
{
  bool held = _checks_hold;
  _checks_hold = false;
  return held;
}

// The lifecycle record: survives a simulated restart like the RTC register
static uint32_t _stage_record = 0;

uint32_t abnormalRebootReadStage() { return _stage_record; }
void abnormalRebootWriteStage(uint32_t record) { _stage_record = record; }

void simuSetLifecycleRecord(uint32_t record) { _stage_record = record; }
uint32_t simuLifecycleRecord() { return _stage_record; }

bool simuChecksHoldRecorded()
{
  return _checks_hold;
}
