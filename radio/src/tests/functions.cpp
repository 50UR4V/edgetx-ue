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

#include "gtests.h"
#include "mixes.h"
#include "expos.h"
#include "curves.h"
#include "customfn.h"

class SpecialFunctionsTest : public EdgeTxTest {};

TEST_F(SpecialFunctionsTest, SwitchFiledSize)
{
  // test that SwitchRef can round-trip through the swtch field
  auto trainerRef = SwitchRef_(SWITCH_TYPE_TRAINER, 0);
  (*customFnAllocAt(0)).swtch = trainerRef;
  EXPECT_EQ((*customFnAddress(0)).swtch, trainerRef)
      << "CustomFunctionData.swtch member cannot hold SWITCH_TYPE_TRAINER";

  auto trainerInv = SwitchRef_(SWITCH_TYPE_TRAINER, 0, SWITCH_FLAG_INVERTED);
  (*customFnAddress(0)).swtch = trainerInv;
  EXPECT_EQ((*customFnAddress(0)).swtch, trainerInv)
      << "CustomFunctionData.swtch member cannot hold inverted SWITCH_TYPE_TRAINER";
}

TEST_F(SpecialFunctionsTest, FlightReset)
{
  // Moved from mixer to UI task

  // int sw;
  // for (sw = 0; sw < switchGetMaxAllSwitches(); sw += 1)
  //   if (g_model.getSwitchType(sw) == SWITCH_3POS)
  //     break;
  // int swPos = (sw * 3) + SWSRC_FIRST_SWITCH;

  // g_model.customFn[0].swtch = swPos;
  // g_model.customFn[0].func = FUNC_RESET;
  // g_model.customFn[0].all.val = FUNC_RESET_FLIGHT;
  // g_model.customFn[0].active = true;

  // mainRequestFlags = 0;
  // simuSetSwitch(sw, 0);
  // EXPECT_FALSE(getSwitch(swPos));

  // evalFunctions(g_model.customFn, modelFunctionsContext);
  // EXPECT_FALSE((bool)(mainRequestFlags & (1 << REQUEST_FLIGHT_RESET)));

  // // now trigger SA0
  // simuSetSwitch(sw, -1);
  // EXPECT_TRUE(getSwitch(swPos));

  // // flightReset() should be called
  // evalFunctions(g_model.customFn, modelFunctionsContext);
  // EXPECT_TRUE((bool)(mainRequestFlags & (1 << REQUEST_FLIGHT_RESET)));

  // // now reset mainRequestFlags, and it should stay reset (flightReset() should not be called again)
  // mainRequestFlags = 0;
  // evalFunctions(g_model.customFn, modelFunctionsContext);
  // EXPECT_FALSE((bool)(mainRequestFlags & (1 << REQUEST_FLIGHT_RESET)));
}

// A special function whose channel, timer or GVar number is past the end of
// its list (a damaged model file, a remote editor) must do nothing at all.
TEST_F(SpecialFunctionsTest, NumberPastTheEndOfTheListIsIgnored)
{
  auto on = SwitchRef_(SWITCH_TYPE_ON, 0);
  CustomFunctionData* fn = customFnAllocAt(0);
  fn->swtch = on;
  fn->active = true;

#if defined(OVERRIDE_CHANNEL_FUNCTION)
  fn->func = FUNC_OVERRIDE_CHANNEL;
  fn->all.val.value = 55;
  fn->all.param = MAX_OUTPUT_CHANNELS - 1;
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(safetyCh[MAX_OUTPUT_CHANNELS - 1], 55) << "the last channel can be overridden";

  for (int past : {MAX_OUTPUT_CHANNELS, 200, 255}) {
    fn->all.param = past;
    evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
    for (int ch = 0; ch < MAX_OUTPUT_CHANNELS; ch++)
      EXPECT_EQ(safetyCh[ch], OVERRIDE_CHANNEL_UNDEFINED) << "channel " << ch << ", number " << past;
  }
#endif

  fn->func = FUNC_SET_TIMER;
  fn->all.val.value = 77;
  for (int t = 0; t < TIMERS; t++) timersStates[t].val = 5;
  for (int past : {TIMERS, 200, 255}) {
    fn->all.param = past;
    evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
    for (int t = 0; t < TIMERS; t++) EXPECT_EQ(timersStates[t].val, 5);
  }
  fn->all.param = TIMERS - 1;
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(timersStates[TIMERS - 1].val, 77) << "the last timer can be set";

#if defined(GVARS)
  // every stored value, all flight modes: none may change
  uint16_t values = g_modelArena.sectionCount(ARENA_GVAR_VALUES);
  ASSERT_GT(values, MAX_GVARS);
  gvar_t* stored = (gvar_t*)g_modelArena.sectionBase(ARENA_GVAR_VALUES);
  for (uint16_t i = 0; i < values; i++) stored[i] = 3;
  fn->func = FUNC_ADJUST_GVAR;
  fn->all.mode = FUNC_ADJUST_GVAR_CONSTANT;
  fn->all.val.value = 42;
  for (int past : {MAX_GVARS, 200, 255}) {
    fn->all.param = past;
    evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
    for (uint16_t i = 0; i < values; i++) EXPECT_EQ(stored[i], 3) << "value " << i << ", number " << past;
  }
  // "copy from another GVar" with a source number past the end
  fn->all.param = 0;
  fn->all.mode = FUNC_ADJUST_GVAR_GVAR;
  fn->all.val.value = MAX_GVARS;
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  for (uint16_t i = 0; i < values; i++) EXPECT_EQ(stored[i], 3);
#endif
}

#if defined(GVARS)
TEST_F(SpecialFunctionsTest, GvarsInc)
{
  int sw = findHwSwitch(SWITCH_3POS);
  if (sw < 0) return;
  auto swRef = SwitchRef_(SWITCH_TYPE_SWITCH, (uint16_t)(sw * 3));

  simuSetSwitch(sw, 0);    // SA-

  (*customFnAllocAt(0)).swtch = swRef;
  (*customFnAddress(0)).func = FUNC_ADJUST_GVAR;
  (*customFnAddress(0)).all.mode = FUNC_ADJUST_GVAR_INCDEC;
  (*customFnAddress(0)).all.param = 0; // GV1
  (*customFnAddress(0)).all.val = -1;   // inc/dec value
  (*customFnAddress(0)).active = true;

  GVAR_VALUE(0, 0) = 10;  // GV1 = 10;
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 10);

  // now trigger SA0
  simuSetSwitch(sw, -1);  // SAdown
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 9);
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 9);

  simuSetSwitch(sw, 0);    // SA-
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 9);

  simuSetSwitch(sw, -1);  // SAdown
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 8);
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 8);

  simuSetSwitch(sw, 0);    // SA-
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 8);

  (*customFnAddress(0)).all.val = 10;   // inc/dec value

  simuSetSwitch(sw, -1);  // SAdown
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 18);
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 18);

  simuSetSwitch(sw, 0);    // SA-
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 18);

  simuSetSwitch(sw, -1);  // SAdown
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 28);
  evalFunctions(customFnAddress(0), g_modelArena.sectionCount(ARENA_CUSTOM_FN), modelFunctionsContext);
  EXPECT_EQ(GVAR_VALUE(0, 0), 28);
}
#endif // #if defined(GVARS)
