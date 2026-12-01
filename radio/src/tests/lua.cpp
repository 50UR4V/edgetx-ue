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

#include <math.h>
#include "gtests.h"
#include "mixes.h"
#include "expos.h"
#include "curves.h"

#if defined(LUA)

#include "edgetx.h"
#include "lua/lua_states.h"

#include <filesystem>

#define MIXSRC_THR     (MIXSRC_FIRST_STICK + inputMappingGetThrottle())
#define MIXSRC_TRIMTHR (MIXSRC_FIRST_TRIM + inputMappingGetThrottle())

::testing::AssertionResult __luaExecStr(const char * str)
{
  extern lua_State * lsScripts;
  if (!lsScripts) { luaInitMainState(); luaInit(); }
  if (!lsScripts) return ::testing::AssertionFailure() << "No Lua state!";
  if (luaL_dostring(lsScripts, str)) {
    return ::testing::AssertionFailure() << "lua error: " << lua_tostring(lsScripts, -1);
  }
  return ::testing::AssertionSuccess();
}

#define luaExecStr(test)  EXPECT_TRUE(__luaExecStr(test))

TEST(Lua, testSetModelInfo)
{
  luaExecStr("info = model.getInfo()");
  // luaExecStr("print('model name: '..info.name..' id: '..info.id)");
  luaExecStr("info.name = 'modelA'");
  luaExecStr("model.setInfo(info)");
  // luaExecStr("print('model name: '..info.name..' id: '..info.id)");
  EXPECT_STRNEQ("modelA", g_model.header.name);

  luaExecStr("info.name = 'Model 1'");
  luaExecStr("model.setInfo(info)");
  // luaExecStr("print('model name: '..info.name..' id: '..info.id)");
  EXPECT_STRNEQ("Model 1", g_model.header.name);
}

TEST(Lua, testPanicProtection)
{
  bool passed = false;
  PROTECT_LUA() {
    PROTECT_LUA() {
      // simulate panic
      longjmp(global_lj->b, 1);
    }
    else {
      // we should come here
      passed = true;
    }
    UNPROTECT_LUA();
  }
  else {
    // and not here
    // TRACE("testLuaProtection: test 1 FAILED");
    FAIL() << "Failed test 1";
  }
  UNPROTECT_LUA()

  EXPECT_EQ(passed, true);

  passed = false;

  PROTECT_LUA() {
    PROTECT_LUA() {
      int a = 5;
      UNUSED(a);
    }
    else {
      // we should not come here
      // TRACE("testLuaProtection: test 2 FAILED");
      FAIL() << "Failed test 2";
    }
    UNPROTECT_LUA()
    // simulate panic
    longjmp(global_lj->b, 1);
  }
  else {
    // we should come here
    passed = true;
  }
  UNPROTECT_LUA()

  EXPECT_EQ(passed, true);
}

TEST(Lua, testModelInputs)
{
  MODEL_RESET();
  luaExecStr("noInputs = model.getInputsCount(0)");
  luaExecStr("if noInputs > 0 then error('getInputsCount()') end");

  // add one line on Input4
  // switch value is packed SwitchRef: SWITCH_TYPE_SWITCH=1, index=1 → (1<<24)|1 = 0x01000001
#if defined(SURFACE_RADIO)
  luaExecStr("model.insertInput(3, 0, {name='test1', source=MIXSRC_TH, weight=56, offset=3, switch=0x01000001})");
#else
  luaExecStr("model.insertInput(3, 0, {name='test1', source=MIXSRC_Thr, weight=56, offset=3, switch=0x01000001})");
#endif
  EXPECT_EQ(3u, (*expoAddress(0)).chn);
  EXPECT_STRNEQ("test1", (*expoAddress(0)).name);
  EXPECT_EQ((*expoAddress(0)).srcRaw.type, SOURCE_TYPE_STICK);
  EXPECT_EQ((*expoAddress(0)).srcRaw.index, (uint16_t)inputMappingGetThrottle());
  EXPECT_EQ(56, (*expoAddress(0)).weight.numericValue());
  EXPECT_EQ(3, (*expoAddress(0)).offset.numericValue());
  // switch=2 is legacy SWSRC value 2 = SWSRC_FIRST_SWITCH + 1 → SWITCH_TYPE_SWITCH index 1
  EXPECT_EQ((*expoAddress(0)).swtch.type, SWITCH_TYPE_SWITCH);
  EXPECT_EQ((*expoAddress(0)).swtch.index, 1);

  // add another one before existing line on Input4
#if defined(SURFACE_RADIO)
  luaExecStr("model.insertInput(3, 0, {name='test2', source=MIXSRC_ST, weight=-56})");
#else
  luaExecStr("model.insertInput(3, 0, {name='test2', source=MIXSRC_Rud, weight=-56})");
#endif
  EXPECT_EQ(3u, (*expoAddress(0)).chn);
  EXPECT_STRNEQ("test2", (*expoAddress(0)).name);
  EXPECT_EQ((*expoAddress(0)).srcRaw.type, SOURCE_TYPE_STICK);
  EXPECT_EQ((*expoAddress(0)).srcRaw.index, 0);
  EXPECT_EQ(-56, (*expoAddress(0)).weight.numericValue());
  EXPECT_EQ(0, (*expoAddress(0)).offset.numericValue());
  EXPECT_TRUE((*expoAddress(0)).swtch.isNone());

  EXPECT_EQ(3u, (*expoAddress(1)).chn);
  EXPECT_STRNEQ("test1", (*expoAddress(1)).name);
  EXPECT_EQ((*expoAddress(1)).srcRaw.type, SOURCE_TYPE_STICK);
  EXPECT_EQ((*expoAddress(1)).srcRaw.index, (uint16_t)inputMappingGetThrottle());
  EXPECT_EQ(56, (*expoAddress(1)).weight.numericValue());
  EXPECT_EQ(3, (*expoAddress(1)).offset.numericValue());
  EXPECT_EQ((*expoAddress(1)).swtch.type, SWITCH_TYPE_SWITCH);
  EXPECT_EQ((*expoAddress(1)).swtch.index, 1);


  // add another line after existing lines on Input4
#if defined(SURFACE_RADIO)
  luaExecStr("model.insertInput(3, model.getInputsCount(3), {name='test3', source=MIXSRC_TH, weight=100})");
#else
  luaExecStr("model.insertInput(3, model.getInputsCount(3), {name='test3', source=MIXSRC_Ail, weight=100})");
#endif
  EXPECT_EQ(3u, (*expoAddress(0)).chn);
  EXPECT_STRNEQ("test2", (*expoAddress(0)).name);
  EXPECT_EQ((*expoAddress(0)).srcRaw.type, SOURCE_TYPE_STICK);
  EXPECT_EQ((*expoAddress(0)).srcRaw.index, 0);
  EXPECT_EQ(-56, (*expoAddress(0)).weight.numericValue());
  EXPECT_EQ(0, (*expoAddress(0)).offset.numericValue());
  EXPECT_TRUE((*expoAddress(0)).swtch.isNone());

  EXPECT_EQ(3u, (*expoAddress(1)).chn);
  EXPECT_STRNEQ("test1", (*expoAddress(1)).name);
  EXPECT_EQ((*expoAddress(1)).srcRaw.type, SOURCE_TYPE_STICK);
  EXPECT_EQ((*expoAddress(1)).srcRaw.index, (uint16_t)inputMappingGetThrottle());
  EXPECT_EQ(56, (*expoAddress(1)).weight.numericValue());
  EXPECT_EQ(3, (*expoAddress(1)).offset.numericValue());
  EXPECT_EQ((*expoAddress(1)).swtch.type, SWITCH_TYPE_SWITCH);
  EXPECT_EQ((*expoAddress(1)).swtch.index, 1);

  EXPECT_EQ(3u, (*expoAddress(2)).chn);
  EXPECT_STRNEQ("test3", (*expoAddress(2)).name);
#if defined(SURFACE_RADIO)
  EXPECT_EQ((*expoAddress(2)).srcRaw.type, SOURCE_TYPE_STICK);
  EXPECT_EQ((*expoAddress(2)).srcRaw.index, (uint16_t)inputMappingGetThrottle());
#else
  EXPECT_EQ((*expoAddress(2)).srcRaw.type, SOURCE_TYPE_STICK);
  EXPECT_EQ((*expoAddress(2)).srcRaw.index, 3);  // MIXSRC_Ail = MIXSRC_LAST_STICK = stick index 3
#endif
  EXPECT_EQ(100, (*expoAddress(2)).weight.numericValue());
  EXPECT_EQ(0, (*expoAddress(2)).offset.numericValue());
  EXPECT_TRUE((*expoAddress(2)).swtch.isNone());

  // verify number of lines for Input4
  luaExecStr("noInputs = model.getInputsCount(3)");
  luaExecStr("if noInputs ~= 3 then error('getInputsCount()') end");
}

// The model's lists are as long as the model needs, not MAX_* long: the Lua
// functions that walk or clear a whole list must stay inside it.
TEST(Lua, modelListsAreOnlyAsLongAsTheModel)
{
  MODEL_RESET();
  // a logical switch right behind the mixes' list (it used to be wiped by
  // model.deleteMixes(), which cleared MAX_MIXERS lines whatever the length)
  LogicalSwitchData* ls = lswAllocAt(0);
  ASSERT_NE(ls, nullptr);
  ls->func = LS_FUNC_VPOS;
  ls->v2.value = 77;
  ExpoData* e = expoAllocAt(0);
  ASSERT_NE(e, nullptr);
  e->srcRaw = SourceRef_(SOURCE_TYPE_MAX, 0);
  e->chn = 0;
  e->mode = 3;
  for (int i = 0; i < 2; i++) {
    MixData* m = mixAllocAt(i);
    ASSERT_NE(m, nullptr);
    m->srcRaw = SourceRef_(SOURCE_TYPE_MAX, 0);
    m->destCh = i;
    m->weight.setNumeric(100);
  }
  updateMixCount();
  ASSERT_EQ(getMixCount(), 2);
  uint32_t used = g_modelArena.usedBytes();

  luaExecStr("model.deleteMixes()");
  EXPECT_EQ(g_modelArena.usedBytes(), used);
  EXPECT_EQ(getMixCount(), 0);
  EXPECT_EQ(lswAddress(0)->func, LS_FUNC_VPOS);
  EXPECT_EQ(lswAddress(0)->v2.value, 77);
  EXPECT_EQ(expoAddress(0)->mode, 3);

  // counting the lines of the last channel does not read past the list
  luaExecStr("if model.getMixesCount(31) ~= 0 then error('mixes') end");
  luaExecStr("if model.getInputsCount(31) ~= 0 then error('inputs') end");

  // a logical switch and a special function past those the model has are
  // added (the settings used to go to a stand-in and be lost)
  uint16_t lsCount = g_modelArena.sectionCount(ARENA_LOGICAL_SW);
  luaExecStr("model.setLogicalSwitch(5, {func=LS_FUNC_VPOS, v2=33})");
  EXPECT_GT(g_modelArena.sectionCount(ARENA_LOGICAL_SW), lsCount);
  EXPECT_EQ(lswAddress(5)->v2.value, 33);
  luaExecStr("model.setCustomFunction(3, {func=FUNC_PLAY_SOUND, value=2})");
  ASSERT_GE(g_modelArena.sectionCount(ARENA_CUSTOM_FN), 4);
  EXPECT_EQ(customFnAddress(3)->func, FUNC_PLAY_SOUND);
  MODEL_RESET();
}

TEST(Lua, Switches)
{
  luaExecStr("if MIXSRC_SA == nil then error('failed') end");
  luaExecStr("if MIXSRC_SB == nil then error('failed') end");
#if defined(SURFACE_RADIO)
  luaExecStr("if getSwitchIndex('St-') == nil then error('failed') end");
#else
  luaExecStr("if getSwitchIndex('Rud-') == nil then error('failed') end");
#endif
}

// Defines rtMix() / rtInput(): insert a line on channel / input 0 with the
// given fields, read it back, delete it, and check the stored values.
static void luaDefineRoundTrip()
{
  luaExecStr(
      "local function check(l, expect)\n"
      "  if l == nil then error('line not inserted') end\n"
      "  for k, v in pairs(expect) do\n"
      "    if l[k] ~= v then\n"
      "      error(k .. ': expected ' .. tostring(v) .. ' got ' .. tostring(l[k]))\n"
      "    end\n"
      "  end\n"
      "end\n"
      "function rtMix(fields, expect)\n"
      "  model.insertMix(0, 0, fields)\n"
      "  local l = model.getMix(0, 0)\n"
      "  model.deleteMix(0, 0)\n"
      "  check(l, expect or fields)\n"
      "end\n"
      "function rtInput(fields, expect)\n"
      "  model.insertInput(0, 0, fields)\n"
      "  local l = model.getInput(0, 0)\n"
      "  model.deleteInput(0, 0)\n"
      "  check(l, expect or fields)\n"
      "end\n");
}

// Lua ids of sources and switches are packed SourceRef / SwitchRef
static std::string luaSrc(int legacyMixSrc)
{
  return std::to_string(testSrc(legacyMixSrc).toUint32());
}

static std::string luaSw(int legacySwSrc)
{
  return std::to_string(testSw(legacySwSrc).toUint32());
}

static std::string luaCurveRoundTrips(const char* rt)
{
  std::string fn(rt);
  std::string s;
  // DIFF and EXPO: -100..100, or a source (packed source id, plain / inverted)
  s += "for t = 0, 1 do\n"
       "  for v = -100, 100 do " + fn + "({curveType = t, curveValue = v}) end\n"
       "  " + fn + "({curveType = t, curveValue = " + luaSrc(1) + "})\n"
       "  " + fn + "({curveType = t, curveValue = " + luaSrc(-1) + "})\n"
       "end\n";
  // FUNC: 0..CURVE_BASE-1
  s += "for v = 0, " + std::to_string(CURVE_BASE - 1) + " do " + fn +
       "({curveType = 2, curveValue = v}) end\n";
  // CUSTOM: -MAX_CURVES..MAX_CURVES
  s += "for v = -" + std::to_string(MAX_CURVES) + ", " +
       std::to_string(MAX_CURVES) + " do " + fn +
       "({curveType = 3, curveValue = v}) end\n";
  return s;
}

static std::string luaSwitchRoundTrips(const char* rt)
{
  // every switch position, plain and inverted
  std::string s;
  for (int v = SWSRC_FIRST; v <= SWSRC_LAST; v++) {
    s += std::string(rt) + "({switch = " + luaSw(v) + "})\n";
  }
  return s;
}

static std::string luaInvalidRoundTrips(const char* rt)
{
  std::string fn(rt);
  std::string last = std::to_string(SWSRC_LAST);
  std::string s;
  // out of range switches are stored as no switch
  for (auto sw : {last + " + 1", "-(" + last + " + 1)", std::string("100000"),
                  std::string("-100000")}) {
    s += fn + "({switch = " + sw + "}, {switch = 0})\n";
  }
  // ... as packed ids: an index past the end of its type, or an unknown type
  for (auto ref : {SwitchRef_(SWITCH_TYPE_SWITCH, MAX_SWITCHES * 3),
                   SwitchRef_(SWITCH_TYPE_LOGICAL, MAX_LOGICAL_SWITCHES),
                   SwitchRef_(SWITCH_TYPE_FLIGHT_MODE, MAX_FLIGHT_MODES),
                   SwitchRef_(SWITCH_TYPE_SENSOR, MAX_TELEMETRY_SENSORS),
                   SwitchRef_(SWITCH_TYPE_ON, 1),
                   SwitchRef_(SWITCH_TYPE_LAST, 0)}) {
    s += fn + "({switch = " + std::to_string(ref.toUint32()) +
         "}, {switch = 0})\n";
    ref.flags = SWITCH_FLAG_INVERTED;
    s += fn + "({switch = " + std::to_string(ref.toUint32()) +
         "}, {switch = 0})\n";
  }
  // invalid curve function values are reset to none
  for (auto v : {std::to_string(CURVE_BASE), std::string("-1"),
                 std::string("511"), std::string("1025"), luaSrc(1),
                 luaSrc(-1)}) {
    s += fn + "({curveType = 2, curveValue = " + v +
         "}, {curveType = 2, curveValue = 0})\n";
  }
  // invalid custom curve values are reset to none
  for (auto v : {std::to_string(MAX_CURVES + 1),
                 "-" + std::to_string(MAX_CURVES + 1), std::string("100"),
                 std::string("1025"), luaSrc(1), luaSrc(-1)}) {
    s += fn + "({curveType = 3, curveValue = " + v +
         "}, {curveType = 3, curveValue = 0})\n";
  }
  // unknown curve types reset the curve
  for (auto t : {"4", "31"}) {
    s += fn + "({curveType = " + std::string(t) +
         ", curveValue = 5}, {curveType = 0, curveValue = 0})\n";
  }
  return s;
}

TEST(Lua, insertMixValidValues)
{
  MODEL_RESET();
  luaDefineRoundTrip();

  luaExecStr("for v = 0, 2 do rtMix({multiplex = v}) end");
  luaExecStr(luaSwitchRoundTrips("rtMix").c_str());
  luaExecStr(luaCurveRoundTrips("rtMix").c_str());
  luaExecStr("if model.getMixesCount(0) ~= 0 then error('lines left') end");
}

TEST(Lua, insertMixInvalidValues)
{
  MODEL_RESET();
  luaDefineRoundTrip();

  // out of range multiplex values are stored as ADD
  for (auto v : {"3", "-1", "5", "100"}) {
    luaExecStr((std::string("rtMix({multiplex = ") + v +
                "}, {multiplex = 0})").c_str());
  }
  luaExecStr(luaInvalidRoundTrips("rtMix").c_str());
  luaExecStr("if model.getMixesCount(0) ~= 0 then error('lines left') end");
}

TEST(Lua, insertInputValidValues)
{
  MODEL_RESET();
  luaDefineRoundTrip();

  luaExecStr(luaSwitchRoundTrips("rtInput").c_str());
  luaExecStr(luaCurveRoundTrips("rtInput").c_str());
  luaExecStr("if model.getInputsCount(0) ~= 0 then error('lines left') end");
}

TEST(Lua, insertInputInvalidValues)
{
  MODEL_RESET();
  luaDefineRoundTrip();

  luaExecStr(luaInvalidRoundTrips("rtInput").c_str());
  luaExecStr("if model.getInputsCount(0) ~= 0 then error('lines left') end");
}

TEST(Lua, getSwitchInfo)
{
  RADIO_RESET();
  MODEL_RESET();
  char name[32];
  char lua[256];

  // Unconfigured switches still return a table, with type SWITCH_NONE
  int unconfigured = -1;
  for (int i = 0; i < switchGetMaxAllSwitches(); i++) {
    if (!switchIsCustomSwitch(i)) {
      g_eeGeneral.switchSetType(i, SWITCH_NONE);
      unconfigured = i;
      break;
    }
  }

  for (int i = 0; i < switchGetMaxAllSwitches(); i++) {
    getSwitchName(name, i);
    snprintf(lua, sizeof(lua),
             "local info = getSwitchInfo(%u)\n"
             "if info == nil then error('nil') end\n"
             "if info.name ~= '%s' then error('name ' .. info.name) end\n"
             "if info.type ~= %d then error('type ' .. info.type) end\n"
             "if info.isCustomisableSwitch ~= %s then error('custom') end",
             testSrc(MIXSRC_FIRST_SWITCH + i).toUint32(), name,
             g_model.getSwitchType(i),
             switchIsCustomSwitch(i) ? "true" : "false");
    EXPECT_TRUE(__luaExecStr(lua)) << "switch " << i << " (" << name << ")";
  }

  if (unconfigured >= 0) {
    EXPECT_EQ(SWITCH_NONE, g_model.getSwitchType(unconfigured));
  }

  RADIO_RESET();
}

TEST(Lua, getFieldInfoSwitches)
{
  RADIO_RESET();
  MODEL_RESET();
  char lower[8];
  char lua[512];

  for (int i = 0; i < switchGetMaxAllSwitches(); i++) {
    const char* name = switchGetDefaultName(i);
    size_t len = strlen(name);
    for (size_t n = 0; n <= len && n < sizeof(lower); n++)
      lower[n] = tolower(name[n]);

    // The lower case name can belong to another field first, e.g. the 'sl'
    // slider on T22, but must never find a different switch
    snprintf(lua, sizeof(lua),
             "local id = %u\n"
             "local first, last = %u, %u\n"
             "local info = getFieldInfo('%s')\n"
             "if info == nil or info.id ~= id then error('upper') end\n"
             "info = getFieldInfo('%s')\n"
             "if info == nil then error('lower') end\n"
             "if info.id ~= id and info.id >= first and info.id <= last then\n"
             "  error('lower finds switch ' .. info.id)\n"
             "end\n"
             "info = getFieldInfo(id)\n"
             "if info == nil or info.name ~= '%s' then error('by id') end",
             testSrc(MIXSRC_FIRST_SWITCH + i).toUint32(),
             testSrc(MIXSRC_FIRST_SWITCH).toUint32(),
             testSrc(MIXSRC_FIRST_SWITCH + switchGetMaxAllSwitches() - 1)
                 .toUint32(),
             name, lower, name);
    EXPECT_TRUE(__luaExecStr(lua)) << "switch " << i << " (" << name << ")";
  }
}

TEST(Lua, getFieldInfoSensorBeforeSwitch)
{
  RADIO_RESET();
  MODEL_RESET();
  char lower[TELEM_LABEL_LEN + 1] = {};
  char lua[256];

  // A switch only found by its lower case default name, e.g. 'sw1'
  for (int i = 0; i < switchGetMaxAllSwitches(); i++) {
    const char* name = switchGetDefaultName(i);
    size_t len = strlen(name);
    if (len > 2 && len <= TELEM_LABEL_LEN) {
      for (size_t n = 0; n < len; n++) lower[n] = tolower(name[n]);
      break;
    }
  }
  if (!lower[0]) return;  // no such switch on this target

  // A sensor with the same name is still found first
  strncpy(g_model.telemetrySensors[0].label, lower, TELEM_LABEL_LEN);
  snprintf(lua, sizeof(lua),
           "local info = getFieldInfo('%s')\n"
           "if info == nil or info.id ~= %u then error('not sensor') end",
           lower, testSrc(MIXSRC_FIRST_TELEM).toUint32());
  EXPECT_TRUE(__luaExecStr(lua)) << lower;
  MODEL_RESET();
}

#if defined(MODULE_BATTERY_SENSOR)
// Fixed names, so scripts work whatever language the source names are in
TEST(Lua, batterySensorFields)
{
  char lua[256];
  for (auto f : {std::make_pair("tx-current", (int)MIXSRC_TX_BAT_CURRENT),
                 std::make_pair("tx-power", (int)MIXSRC_TX_BAT_POWER)}) {
    snprintf(lua, sizeof(lua),
             "local info = getFieldInfo('%s')\n"
             "if info == nil or info.id ~= %u then error('id') end\n"
             "if math.type(getValue('%s')) ~= 'float' then error('float') end",
             f.first, testSrc(f.second).toUint32(), f.first);
    EXPECT_TRUE(__luaExecStr(lua)) << f.first;
  }
}
#endif

#if defined(VOICE_CONTROL_SENSOR)
TEST(Lua, voiceControlFields)
{
  char lua[128];
  for (auto f : {std::make_pair("vgr", (int)MIXSRC_VGR),
                 std::make_pair("vfl", (int)MIXSRC_VFL)}) {
    snprintf(lua, sizeof(lua),
             "local info = getFieldInfo('%s')\n"
             "if info == nil or info.id ~= %u then error('id') end",
             f.first, testSrc(f.second).toUint32());
    EXPECT_TRUE(__luaExecStr(lua)) << f.first;
  }
}
#endif

TEST(Lua, getSwitchInfoOutOfRange)
{
  RADIO_RESET();
  MODEL_RESET();
  char lua[128];

  for (int src : {MIXSRC_FIRST_SWITCH - 1, MIXSRC_FIRST_SWITCH - 1000,
                  MIXSRC_FIRST_SWITCH + MAX_SWITCHES,
                  MIXSRC_FIRST_SWITCH + SWSRC_COUNT - 1, -100000, 100000}) {
    snprintf(lua, sizeof(lua),
             "if getSwitchInfo(%d) ~= nil then error('not nil') end", src);
    EXPECT_TRUE(__luaExecStr(lua)) << "source " << src;
  }

  // ... as packed source ids: a switch past the last one, the sources next to
  // the switches, and a type that does not exist
  for (auto ref : {SourceRef_(SOURCE_TYPE_SWITCH, switchGetMaxAllSwitches()),
                   SourceRef_(SOURCE_TYPE_SWITCH, MAX_SWITCHES),
                   SourceRef_(SOURCE_TYPE_SWITCH, SWSRC_COUNT - 1),
                   SourceRef_(SOURCE_TYPE_SWITCH, 65535),
                   testSrc(MIXSRC_FIRST_SWITCH - 1),
                   testSrc(MIXSRC_LAST_SWITCH + 1),
                   SourceRef_(SOURCE_TYPE_SWITCH + 100, 0)}) {
    snprintf(lua, sizeof(lua),
             "if getSwitchInfo(%u) ~= nil then error('not nil') end",
             (unsigned)ref.toUint32());
    EXPECT_TRUE(__luaExecStr(lua))
        << "type " << (int)ref.type << " index " << ref.index;
  }
}

TEST(Lua, testFloatIntegerEquality)
{
  // 0.5 is not an integer, so it must not equal 0 (regression #7587)
  // both directions asserted explicitly so the intent is obvious at a glance
  luaExecStr("if 0.5 == 0 then error('0.5 == 0') end");
  luaExecStr("if not (0.5 ~= 0) then error('0.5 ~= 0') end");
  luaExecStr("if 0.50 == 0 then error('0.50 == 0') end");
  luaExecStr("if not (0.50 ~= 0) then error('0.50 ~= 0') end");
  luaExecStr("if 0.50 == 0.0 then error('0.50 == 0.0') end");
  // ... even when the value comes from a variable, as in the reported issue
  luaExecStr("local v = 0.50; if v == 0 then error('v == 0') end");
  luaExecStr("local v = 0.50; if not (v ~= 0) then error('v ~= 0') end");
  // negative non-integral floats must not equal integers either
  luaExecStr("if -0.5 == 0 then error('-0.5 == 0') end");
  luaExecStr("if not (-0.5 ~= 0) then error('-0.5 ~= 0') end");
  luaExecStr("if not (-0.5 < 0) then error('-0.5 < 0') end");
  luaExecStr("if -0.5 > 0 then error('-0.5 > 0') end");
  // integral floats still compare equal to their integer counterpart
  luaExecStr("if 1.0 ~= 1 then error('1.0 ~= 1') end");
  luaExecStr("if 0.0 ~= 0 then error('0.0 ~= 0') end");
  luaExecStr("if -1.0 ~= -1 then error('-1.0 ~= -1') end");
  // order comparisons on the same values must remain consistent
  luaExecStr("if not (0.5 >= 0) then error('0.5 >= 0') end");
  luaExecStr("if 0.5 <= 0 then error('0.5 <= 0') end");
  luaExecStr("if not (0.5 > 0) then error('0.5 > 0') end");
  luaExecStr("if 0.5 < 0 then error('0.5 < 0') end");
  luaExecStr("if not (0.50 >= 0) then error('0.50 >= 0') end");
  luaExecStr("if 0.50 <= 0 then error('0.50 <= 0') end");
  luaExecStr("if not (1.0 >= 1) then error('1.0 >= 1') end");
  luaExecStr("if not (1.0 <= 1) then error('1.0 <= 1') end");
  luaExecStr("if not (0.0 >= 0) then error('0.0 >= 0') end");
  luaExecStr("if not (0.0 <= 0) then error('0.0 <= 0') end");
  // mixed arithmetic must still yield floats; the fix only affects equality
  luaExecStr("if math.type(0.5 + 0) ~= 'float' then error('0.5 + 0') end");
  luaExecStr("if math.type(1.0 + 1) ~= 'float' then error('1.0 + 1') end");
  luaExecStr("if math.type(1 / 2) ~= 'float' then error('1 / 2') end");
  luaExecStr("if math.type(7.5 % 2) ~= 'float' then error('7.5 % 2') end");
  luaExecStr("if math.type(0.5 * 2) ~= 'float' then error('0.5 * 2') end");
}

TEST(Lua, TouchEnabled)
{
#if defined(HARDWARE_TOUCH)
  const bool savedBacklight = boardBacklightOn;
  const CustomFunctionsContext savedGlobal = globalFunctionsContext;
  const CustomFunctionsContext savedModel = modelFunctionsContext;
  const MASK_FUNC_TYPE disableTouch = (MASK_FUNC_TYPE)1 << FUNCTION_DISABLE_TOUCH;

  globalFunctionsContext.reset();
  modelFunctionsContext.reset();
  boardBacklightOn = true;
  luaExecStr("assert(getTouchEnabled() == true)");

  modelFunctionsContext.activeFunctions = disableTouch;
  luaExecStr("assert(getTouchEnabled() == false)");
  modelFunctionsContext.reset();

  modelFunctionsContext.activeUIFunctions = disableTouch;
  luaExecStr("assert(getTouchEnabled() == false)");
  modelFunctionsContext.reset();

  globalFunctionsContext.activeFunctions = disableTouch;
  luaExecStr("assert(getTouchEnabled() == false)");
  globalFunctionsContext.reset();

  globalFunctionsContext.activeUIFunctions = disableTouch;
  luaExecStr("assert(getTouchEnabled() == false)");
  globalFunctionsContext.reset();

  boardBacklightOn = false;
  luaExecStr("assert(getTouchEnabled() == false)");

  boardBacklightOn = savedBacklight;
  globalFunctionsContext = savedGlobal;
  modelFunctionsContext = savedModel;
#else
  luaExecStr("assert(getTouchEnabled() == nil)");
#endif
}

TEST(Lua, testLegacyNames)
{
  MODEL_RESET();
#if defined(SURFACE_RADIO)
  for (uint8_t i = 0; i < 2; i ++)
    anaSetFiltered(i, -1024);
  luaExecStr("value = getValue('thr')");
  luaExecStr("if value ~= -1024 then error('th not defined in Legacy') end");
  luaExecStr("value = getValue('ste')");
  luaExecStr("if value ~= -1024 then error('st not defined in Legacy') end");
#else
  for (uint8_t i = 0; i < 4; i ++)
    anaSetFiltered(i, -1024);
  luaExecStr("value = getValue('thr')");
  luaExecStr("if value ~= -1024 then error('thr not defined in Legacy') end");
  luaExecStr("value = getValue('ail')");
  luaExecStr("if value ~= -1024 then error('ail not defined in Legacy') end");
  luaExecStr("value = getValue('rud')");
  luaExecStr("if value ~= -1024 then error('rud not defined in Legacy') end");
  luaExecStr("value = getValue('ele')");
  luaExecStr("if value ~= -1024 then error('ele not defined in Legacy') end");
#endif
}

TEST(Lua, ioSeek)
{
  const char io_seek_tst[] =
      "local file_name = \"seek-test.txt\"\n"
      "local file = io.open(file_name, \"w\")\n"
      "io.write(file, \"abcd\")\n"
      "io.close(file)\n"
      "file = io.open(file_name, \"r\")\n"
      // the file should have 4 characters
      "assert(#io.read(file, 32) == 4)\n"
      // io.seek() should return 0 if it is successful
      "assert(io.seek(file, 2) == 0)\n"
      "local r = io.read(file, 32)\n"
      // if reading from position 2,
      // we should read 2 characters,
      "assert(#r == 2)\n";

  luaExecStr(io_seek_tst);
  std::filesystem::remove(simuFatfsGetRealPath("seek-test.txt"));
}

// Adapted from the sample script in PR #7562 (minus the LVGL UI part):
// populates the same app/key/value set and exercises the full Lua API
// through the real binding layer, not just the underlying C++ store.
TEST(Lua, testUserData)
{
  MODEL_RESET();

  const char userdata_tst[] =
      "model.setUserData('App', 'K1', 'String')\n"
      "model.setUserData('App', 'K2', 12345)\n"
      "model.setUserData('App', 'K3', 12.345)\n"

      "assert(model.getUserData('App', 'K1') == 'String')\n"
      "assert(model.getUserData('App', 'K2') == 12345)\n"
      "assert(math.abs(model.getUserData('App', 'K3') - 12.345) < 0.001)\n"
      "assert(model.getUserData('Other', 'K1') == nil)\n"

      "local ud = model.getAllUserData('App')\n"
      "local n = 0\n"
      "for k in pairs(ud) do n = n + 1 end\n"
      "assert(n == 3)\n"
      "assert(ud.K1 == 'String')\n"

      "local all = model.getAllUserData()\n"
      "assert(all['App|K1'] == 'String')\n"

      "model.deleteUserData('App', 'K1')\n"
      "assert(model.getUserData('App', 'K1') == nil)\n"
      "assert(model.getUserData('App', 'K2') == 12345)\n";

  luaExecStr(userdata_tst);
}

// string.char() builds the value at runtime, sidestepping the fact that
// luaL_loadstring() (used to load this test's own Lua source) is itself
// strlen()-based and couldn't carry a literal embedded NUL through.
TEST(Lua, testUserDataEmbeddedNul)
{
  MODEL_RESET();

  const char userdata_nul_tst[] =
      "local v = string.char(65, 0, 66)\n"
      "assert(#v == 3)\n"
      "model.setUserData('App', 'NulKey', v)\n"

      "local got = model.getUserData('App', 'NulKey')\n"
      "assert(#got == 3)\n"
      "assert(got == v)\n"
      "assert(string.byte(got, 2) == 0)\n"

      "local all = model.getAllUserData('App')\n"
      "assert(#all.NulKey == 3)\n"
      "assert(all.NulKey == v)\n";

  luaExecStr(userdata_nul_tst);
}

#if defined(LED_STRIP_LENGTH)
#include "boards/generic_stm32/rgb_leds.h"

#if !defined(BLING_LED_STRIP_LENGTH)
  #define BLING_LED_STRIP_START 0
  #define BLING_LED_STRIP_LENGTH 0
#endif
#if !defined(CFS_LED_STRIP_LENGTH)
  #define CFS_LED_STRIP_LENGTH 0
#endif

TEST(Lua, RGBLedIndexes)
{
  MODEL_RESET();

#if BLING_LED_STRIP_LENGTH > 0
  luaExecStr("if not setRGBLedColor(0, 4, 5, 6) then error('bling') end");
  EXPECT_EQ(0x040506u, rgbGetLedColor(BLING_LED_STRIP_START));
#endif

#if CFS_LED_STRIP_LENGTH > 0
  // Lua index of the first LED of the first custom switch
  const std::string cfs = std::to_string(BLING_LED_STRIP_LENGTH);
  uint8_t sw = switchGetSwitchFromCustomIdx(0);
  ASSERT_LT(sw, switchGetMaxSwitches());

  g_model.setSwitchType(sw, SWITCH_NONE);
  luaExecStr(("if not setRGBLedColor(" + cfs + ", 1, 2, 3) then error('unused cfs') end").c_str());
  EXPECT_EQ(0x010203u, fsGetLedRGB(0));

  g_model.setSwitchType(sw, SWITCH_TOGGLE);
  luaExecStr(("if setRGBLedColor(" + cfs + ", 7, 8, 9) then error('used cfs') end").c_str());
  EXPECT_EQ(0x010203u, fsGetLedRGB(0));
#endif

  luaExecStr("if setRGBLedColor(LED_STRIP_LENGTH, 1, 2, 3) then error('out of range') end");
}

TEST(Lua, RGBLedInfo)
{
  luaExecStr("if FUNC_RGB_LED == nil then error('FUNC_RGB_LED') end");
  luaExecStr("info = getRGBLedInfo()");
  luaExecStr("if info.length ~= LED_STRIP_LENGTH then error('length') end");
  luaExecStr("if info.bling ~= BLING_LED_STRIP_LENGTH then error('bling') end");
  luaExecStr(
      "for name, g in pairs(info.groups) do\n"
      "  if g.first < 0 or g.count <= 0 or g.first + g.count > info.bling then\n"
      "    error(name)\n"
      "  end\n"
      "end");
#if CFS_LED_STRIP_LENGTH > 0
  luaExecStr(
      "if info.cfs.first ~= info.bling or\n"
      "   info.cfs.first + info.cfs.count ~= info.length or\n"
      "   info.cfs.perSwitch < 1 then error('cfs') end");
#else
  luaExecStr("if info.cfs ~= nil then error('cfs') end");
#endif
}
#endif

TEST(Lua, setTelemetryValueUnits)
{
  MODEL_RESET();
  allowNewSensors = true;

  luaExecStr("assert(setTelemetryValue(0x5000, 0, 1, 42, UNIT_SECONDS, 0, 'Tim'))");
  EXPECT_EQ(g_model.telemetrySensors[0].unit, UNIT_SECONDS);
  EXPECT_STREQ(STR_VTELEMUNIT[UNIT_SECONDS], "s");
  EXPECT_STREQ(STR_VTELEMUNIT[UNIT_MINUTES], "min");
  EXPECT_STREQ(STR_VTELEMUNIT[UNIT_HOURS], "h");

  // units that cannot be stored in a sensor fall back to raw
  luaExecStr("assert(setTelemetryValue(0x5100, 0, 1, 7, 60, 0, 'Bad'))");
  EXPECT_EQ(g_model.telemetrySensors[1].unit, UNIT_RAW);

  allowNewSensors = false;
}

TEST(Lua, testOutputLimitsAsSources)
{
  // plain numbers
  luaExecStr("model.setOutput(0, {min=-800, max=1200, offset=-35})");
  LimitData* ld = limitAddress(0);
  EXPECT_EQ(ld->min, testVal(200));  // stored relative to -1000
  EXPECT_EQ(ld->max, testVal(200));  // stored relative to +1000
  EXPECT_EQ(ld->offset, testVal(-35));
  luaExecStr(
      "o = model.getOutput(0)"
      "if o.min ~= -800 or o.max ~= 1200 or o.offset ~= -35 then error('numbers') end");

  // sources: gvar, inverted gvar and a channel, as packed source ids
  const unsigned minId = testSrc(MIXSRC_FIRST_GVAR + 2).toUint32();
  const unsigned maxId = testSrc(-(MIXSRC_FIRST_GVAR + 1)).toUint32();
  const unsigned ofsId = testSrc(MIXSRC_FIRST_CH + 3).toUint32();
  char cmd[256];
  snprintf(cmd, sizeof(cmd), "model.setOutput(0, {min=%u, max=%u, offset=%u})",
           minId, maxId, ofsId);
  luaExecStr(cmd);
  ld = limitAddress(0);
  EXPECT_TRUE(ld->min.isSource);
  EXPECT_EQ(ld->min, testVal(MIXSRC_FIRST_GVAR + 2, true));
  EXPECT_TRUE(ld->max.isSource);
  EXPECT_EQ(ld->max, testVal(-(MIXSRC_FIRST_GVAR + 1), true));
  EXPECT_TRUE(ld->offset.isSource);
  EXPECT_EQ(ld->offset, testVal(MIXSRC_FIRST_CH + 3, true));

  snprintf(cmd, sizeof(cmd),
           "o = model.getOutput(0)"
           "if o.min ~= %u or o.max ~= %u or o.offset ~= %u then error('sources') end",
           minId, maxId, ofsId);
  luaExecStr(cmd);

  // extended range numbers must not be read as sources
  luaExecStr("model.setOutput(0, {min=-1500, max=1500, offset=1000})");
  luaExecStr(
      "o = model.getOutput(0)"
      "if o.min ~= -1500 or o.max ~= 1500 or o.offset ~= 1000 then error('extended') end");
  EXPECT_FALSE(limitAddress(0)->min.isSource);
  EXPECT_FALSE(limitAddress(0)->max.isSource);
  EXPECT_FALSE(limitAddress(0)->offset.isSource);
}

// Numbers and sources share the weight / offset fields, the Lua conversion
// must keep them apart (sources are packed source ids, inversion included)
TEST(Lua, mixValueOrSourceConversion)
{
  MODEL_RESET();
  char cmd[256];

  for (int n : {-1023, -500, -1, 0, 1, 500, 1023}) {
    snprintf(cmd, sizeof(cmd),
             "model.insertMix(0, 0, {weight=%d, offset=%d})"
             "local m = model.getMix(0, 0)"
             "if m.weight ~= %d or m.offset ~= %d then error('number %d') end",
             n, -n, n, -n, n);
    luaExecStr(cmd);
    EXPECT_EQ(mixAddress(0)->weight, testVal(n));
    EXPECT_EQ(mixAddress(0)->offset, testVal(-n));
    luaExecStr("model.deleteMix(0, 0)");
  }

  for (int s : {1, (int)MIXSRC_LAST_TELEM}) {
    const unsigned id = testSrc(s).toUint32();
    const unsigned invId = testSrc(-s).toUint32();
    EXPECT_NE(id, invId);
    snprintf(cmd, sizeof(cmd),
             "model.insertMix(0, 0, {weight=%u, offset=%u})"
             "local m = model.getMix(0, 0)"
             "if m.weight ~= %u or m.offset ~= %u then error('source %d') end",
             id, invId, id, invId, s);
    luaExecStr(cmd);
    EXPECT_EQ(mixAddress(0)->weight, testVal(s, true));
    EXPECT_EQ(mixAddress(0)->offset, testVal(-s, true));
    EXPECT_EQ(mixAddress(0)->weight.toSourceRef(), testSrc(s));
    EXPECT_EQ(mixAddress(0)->offset.toSourceRef(), testSrc(-s));
    luaExecStr("model.deleteMix(0, 0)");
  }
}

#endif   // #if defined(LUA)
