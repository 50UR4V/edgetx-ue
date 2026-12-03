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

#include <math.h>
#include <gtest/gtest.h>

#include "edgetx.h"
#include "simulib.h"
#include "model_init.h"
#include "switches.h"
#include "hal/switch_driver.h"

#define CHANNEL_MAX (1024*256)

extern int32_t lastAct;

// from hal/adc_driver.cpp
extern void anaResetFiltered();
extern void anaSetFiltered(uint8_t chan, uint16_t val);

void doMixerCalculations();

extern const char * zchar2string(const char * zstring, int size);
extern const char * nchar2string(const char * string, int size);
#define EXPECT_ZSTREQ(c_string, z_string)   EXPECT_STREQ(c_string, zchar2string(z_string, sizeof(z_string)))
#define EXPECT_STRNEQ(c_string, n_string)   EXPECT_STREQ(c_string, nchar2string(n_string, sizeof(n_string)))

#if defined(RADIO_GX12)
#define RADIO_RESET() \
  g_eeGeneral.switchSetType(0, SWITCH_2POS); \
  g_eeGeneral.switchSetType(1, SWITCH_3POS); \
  g_eeGeneral.switchSetType(2, SWITCH_3POS); \
  g_eeGeneral.switchSetType(3, SWITCH_2POS); \
  g_eeGeneral.switchSetType(4, SWITCH_3POS); \
  g_eeGeneral.switchSetType(5, SWITCH_2POS); \
  g_eeGeneral.switchSetType(6, SWITCH_TOGGLE); \
  g_eeGeneral.switchSetType(7, SWITCH_TOGGLE)
#else
#define RADIO_RESET() \
  g_eeGeneral.switchSetType(0, SWITCH_3POS); \
  g_eeGeneral.switchSetType(1, SWITCH_3POS); \
  g_eeGeneral.switchSetType(2, SWITCH_3POS); \
  g_eeGeneral.switchSetType(3, SWITCH_3POS); \
  g_eeGeneral.switchSetType(4, SWITCH_3POS); \
  g_eeGeneral.switchSetType(5, SWITCH_2POS); \
  g_eeGeneral.switchSetType(6, SWITCH_3POS); \
  g_eeGeneral.switchSetType(7, SWITCH_TOGGLE)
#endif

// ---------------------------------------------------------------------------
// Helpers for tests written against the linear source and switch numbering
// (MIXSRC_xxx / SWSRC_xxx, negative = inverted): they build the structured
// references the model data holds now.
// ---------------------------------------------------------------------------

inline SourceRef testSrc(int src)
{
  uint8_t flags = 0;
  if (src < 0) {
    flags = SOURCE_FLAG_INVERTED;
    src = -src;
  }
  auto ref = [&](uint8_t type, int first) {
    return SourceRef_(type, (uint16_t)(src - first), flags);
  };
  if (src == MIXSRC_NONE) return {};
  if (src <= MIXSRC_LAST_INPUT) return ref(SOURCE_TYPE_INPUT, MIXSRC_FIRST_INPUT);
#if defined(LUA_INPUTS)
  if (src <= MIXSRC_LAST_LUA) return ref(SOURCE_TYPE_LUA, MIXSRC_FIRST_LUA);
#endif
  if (src <= MIXSRC_LAST_STICK) return ref(SOURCE_TYPE_STICK, MIXSRC_FIRST_STICK);
  if (src <= MIXSRC_LAST_POT) return ref(SOURCE_TYPE_POT, MIXSRC_FIRST_POT);
#if defined(IMU)
  if (src <= MIXSRC_G_FORCE) return ref(SOURCE_TYPE_IMU, MIXSRC_TILT_X);
#endif
#if defined(PCBHORUS)
  if (src <= MIXSRC_LAST_SPACEMOUSE) return ref(SOURCE_TYPE_SPACEMOUSE, MIXSRC_FIRST_SPACEMOUSE);
#endif
  if (src == MIXSRC_MIN) return SourceRef_(SOURCE_TYPE_MIN, 0, flags);
  if (src == MIXSRC_MAX) return SourceRef_(SOURCE_TYPE_MAX, 0, flags);
#if defined(LUMINOSITY_SENSOR)
  if (src == MIXSRC_LIGHT) return SourceRef_(SOURCE_TYPE_LIGHT, 0, flags);
#endif
#if defined(VOICE_CONTROL_SENSOR)
  if (src >= MIXSRC_VGR && src <= MIXSRC_LAST_VOICE) return ref(SOURCE_TYPE_VOICE, MIXSRC_VGR);
#endif
  if (src <= MIXSRC_LAST_HELI) return ref(SOURCE_TYPE_HELI, MIXSRC_FIRST_HELI);
  if (src <= MIXSRC_LAST_TRIM) return ref(SOURCE_TYPE_TRIM, MIXSRC_FIRST_TRIM);
  if (src <= MIXSRC_LAST_SWITCH) return ref(SOURCE_TYPE_SWITCH, MIXSRC_FIRST_SWITCH);
#if defined(FUNCTION_SWITCHES)
  if (src <= MIXSRC_LAST_CUSTOMSWITCH_GROUP) return ref(SOURCE_TYPE_CUSTOM_SWITCH_GROUP, MIXSRC_FIRST_CUSTOMSWITCH_GROUP);
#endif
  if (src <= MIXSRC_LAST_LOGICAL_SWITCH) return ref(SOURCE_TYPE_LOGICAL_SWITCH, MIXSRC_FIRST_LOGICAL_SWITCH);
  if (src <= MIXSRC_LAST_TRAINER) return ref(SOURCE_TYPE_TRAINER, MIXSRC_FIRST_TRAINER);
  if (src <= MIXSRC_LAST_CH) return ref(SOURCE_TYPE_CHANNEL, MIXSRC_FIRST_CH);
  if (src <= MIXSRC_LAST_GVAR) return ref(SOURCE_TYPE_GVAR, MIXSRC_FIRST_GVAR);
  if (src == MIXSRC_TX_VOLTAGE) return SourceRef_(SOURCE_TYPE_TX_VOLTAGE, 0, flags);
#if defined(MODULE_BATTERY_SENSOR)
  if (src <= MIXSRC_TX_BAT_POWER) return ref(SOURCE_TYPE_TX_BATTERY, MIXSRC_TX_BAT_CURRENT);
#endif
  if (src == MIXSRC_TX_TIME) return SourceRef_(SOURCE_TYPE_TX_TIME, 0, flags);
  if (src == MIXSRC_TX_GPS) return SourceRef_(SOURCE_TYPE_TX_GPS, 0, flags);
  if (src <= MIXSRC_LAST_TIMER) return ref(SOURCE_TYPE_TIMER, MIXSRC_FIRST_TIMER);
  if (src <= MIXSRC_LAST_TELEM) return ref(SOURCE_TYPE_TELEMETRY, MIXSRC_FIRST_TELEM);
  return {};
}

inline SwitchRef testSw(int sw)
{
  uint8_t flags = 0;
  if (sw < 0) {
    flags = SWITCH_FLAG_INVERTED;
    sw = -sw;
  }
  auto ref = [&](uint8_t type, int first) {
    return SwitchRef_(type, (uint16_t)(sw - first), flags);
  };
  if (sw == SWSRC_NONE) return {};
  if (sw <= SWSRC_LAST_SWITCH) return ref(SWITCH_TYPE_SWITCH, SWSRC_FIRST_SWITCH);
  if (sw <= SWSRC_LAST_MULTIPOS_SWITCH) return ref(SWITCH_TYPE_MULTIPOS, SWSRC_FIRST_MULTIPOS_SWITCH);
  if (sw <= SWSRC_LAST_TRIM) return ref(SWITCH_TYPE_TRIM, SWSRC_FIRST_TRIM);
  if (sw <= SWSRC_LAST_LOGICAL_SWITCH) return ref(SWITCH_TYPE_LOGICAL, SWSRC_FIRST_LOGICAL_SWITCH);
  if (sw == SWSRC_ON) return SwitchRef_(SWITCH_TYPE_ON, 0, flags);
  if (sw == SWSRC_ONE) return SwitchRef_(SWITCH_TYPE_ONE, 0, flags);
  if (sw <= SWSRC_LAST_FLIGHT_MODE) return ref(SWITCH_TYPE_FLIGHT_MODE, SWSRC_FIRST_FLIGHT_MODE);
  if (sw == SWSRC_TELEMETRY_STREAMING) return SwitchRef_(SWITCH_TYPE_TELEMETRY, 0, flags);
  if (sw <= SWSRC_LAST_SENSOR) return ref(SWITCH_TYPE_SENSOR, SWSRC_FIRST_SENSOR);
  if (sw == SWSRC_RADIO_ACTIVITY) return SwitchRef_(SWITCH_TYPE_RADIO_ACTIVITY, 0, flags);
  if (sw == SWSRC_TRAINER_CONNECTED) return SwitchRef_(SWITCH_TYPE_TRAINER, 0, flags);
  return {};
}

// A number or a source for the weight / offset / curve value / limit fields
inline ValueOrSource testVal(int val, bool isSource = false)
{
  ValueOrSource v = {};
  if (isSource)
    v.setSource(testSrc(val));
  else
    v.setNumeric((int16_t)val);
  return v;
}

inline bool operator==(const ValueOrSource& a, const ValueOrSource& b)
{
  return a.value == b.value && a.isSource == b.isSource &&
         (!a.isSource || a.srcType == b.srcType);
}

inline std::ostream& operator<<(std::ostream& os, const ValueOrSource& v)
{
  if (v.isSource)
    return os << "source(type " << (int)v.srcType << ", " << v.value << ")";
  return os << v.value;
}

inline void SYSTEM_RESET()
{
#if !defined(STORAGE_MODELSLIST)
  memset(modelHeaders, 0, sizeof(modelHeaders));
#endif
  radioArenaInit();
  generalDefault();
  g_eeGeneral.templateSetup = 0;
  for (int i=0; i<switchGetMaxAllSwitches(); i++) {
    simuSetSwitch(i, -1);
  }
}

inline void MODEL_RESET()
{
  memset(&g_model, 0, sizeof(g_model));
  g_model.clearUserData();
  inputNameIndexReset();
  modelArenaInit();  // empty arena — sections grow on demand
  anaResetFiltered();
  extern uint8_t s_mixer_first_run_done;
  s_mixer_first_run_done = false;
  evalMixes(1);  // this is needed to reset fp_act
  lastFlightMode = 255;
}

inline void MIXER_RESET()
{
  memset(channelOutputs, 0, sizeof(channelOutputs));
  memset(chans, 0, sizeof(chans));
  memset(ex_chans, 0, sizeof(ex_chans));
  memset(act, 0, sizeof(act));
  memset(mixState, 0, sizeof(mixState));
  mixerCurrentFlightMode = lastFlightMode = 0;
  lastAct = 0;
  logicalSwitchesReset();
}

// Find a hardware switch matching the given type (SWITCH_3POS, SWITCH_2POS,
// etc.), skipping function switches. Pass SWITCH_NONE to match any type.
// Pass startAfter to find a second (or further) distinct switch, continuing
// the scan after that index. Returns the switch index, or -1 if none found.
inline int findHwSwitch(int type = SWITCH_NONE, int startAfter = -1)
{
  for (int sw = startAfter + 1; sw < switchGetMaxAllSwitches(); sw++) {
    auto swType = g_model.getSwitchType(sw);
    if (swType == SWITCH_NONE) continue;
#if defined(FUNCTION_SWITCHES)
    if (switchIsCustomSwitch(sw)) continue;
#endif
    if (type == SWITCH_NONE || swType == type) return sw;
  }
  return -1;
}

inline void TELEMETRY_RESET()
{
  telemetryData.clear();
  telemetryData.rssi.set(100);
  for (int i=0; i<MAX_TELEMETRY_SENSORS; i++) {
    telemetryItems[i].clear();
  }
  memclear(g_model.telemetrySensors, sizeof(g_model.telemetrySensors));
}

class EdgeTxTest : public testing::Test 
{
  protected:  // You should make the members protected s.t. they can be
              // accessed from sub-classes.

    // virtual void SetUp() will be called before each test is run.  You
    // should define it if you need to initialize the varaibles.
    // Otherwise, this can be skipped.
    virtual void SetUp() 
    {
      SYSTEM_RESET();
      MODEL_RESET();
      MIXER_RESET();
      setModelDefaults();
      RADIO_RESET();
    }
};
