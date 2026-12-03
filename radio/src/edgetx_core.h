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

// edgetx.h without the GUI layer.
//
// For the files of the firmware core: the mixer and everything it runs
// (switches, functions, timers, curves, GVARs), the pulses and the mixer
// task. Including this instead of edgetx.h means the file cannot call a
// menu, a popup or the LCD even by accident, so it builds the same with any
// GUI and with none. tools/check_includes.py keeps the list of files that
// have made the move from going backwards.

#define EDGETX_CORE_ONLY
#include "edgetx.h"
