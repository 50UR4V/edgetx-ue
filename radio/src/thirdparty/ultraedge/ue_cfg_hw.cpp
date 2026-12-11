// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (e): hardware config (CFG_FLEX_BASE, CFG_STICKNAME_BASE, CFG_SWTYPE_BASE); page PAGE_RADIO_ANALOGS.
//
// Area file created empty by the foundation step (F, 2026-12-08); batch (e) fills it. The hook contract, the ids this
// area owns (uecfg::areaOf, ue_cfg_route.h) and the pages whose rows it adds are in ue_cfg_core.h. Every setter does what
// EdgeTX's own Hardware menu does (COMPANION-GAPS-PLAN.md §1); the pure parts are in ue_hw.h (host test ue_hw_test.cpp).
//
//   0xB800 + stick          T_STR 3  the stick's name            stdlcd draw_functions.cpp editStickHardwareSettings
//   0xB400 + flex<<4 + 0    T_ENUM   pot / slider / 6-pos type   colour hw_inputs.cpp HWPots (setPotType, then
//                                                                switchFixFlexConfig; a 6-pos loses its invert)
//   0xB400 + flex<<4 + 1    T_BOOL   invert (not on a 6-pos)     same (setPotInversion)
//   0xB400 + flex<<4 + 2    T_STR 3  its name                    same (analogSetCustomLabel)
//   0xB900 + switch         T_ENUM   switch type None..max       stdlcd radio_hardware.cpp switch row (switchSetType)
// Type and invert are refused while the model is live (ue3xsec::cfgRefusedWhileLive, before these hooks); names are not.
// Names live outside g_eeGeneral (analogs.cpp) and reach radio.yml through its writer (yaml_datastructs_funcs.cpp
// w_stick_name / sl_name); the gtest Ue3xCompanion.hardwareNamesAndTypesSurviveASaveAndReload proves it.
// The page is not in MSG_GET_PAGES; the radio says it has it with CAP_RADIO_PAGES (companion_emit.cpp UE_LOCAL_CAPS).
// Not here (no id reserved): stick invert, a flex switch's source input (no QX7/X9D+ has one).
#include "ue_cfg_core.h"
#include "ue_hw.h"
#include "analogs.h"
#include "switches.h"
#include "hal/adc_driver.h"
#include "hal/switch_driver.h"

using namespace ultraedge;

// ue_hw.h is EdgeTX-free, so it spells EdgeTX's FlexAnalogConfig values (edgetx_constants.h) itself: a renumbered enum
// must stop the build here, not quietly offer the wrong types. Switch is the last type (the "not offered" = one fewer rule).
static_assert(uehw::FLEX_NONE == FLEX_NONE, "ue_hw.h FLEX_NONE != EdgeTX FlexAnalogConfig");
static_assert(uehw::FLEX_MULTIPOS == FLEX_MULTIPOS, "ue_hw.h FLEX_MULTIPOS != EdgeTX FlexAnalogConfig");
static_assert(uehw::FLEX_SWITCH == FLEX_SWITCH, "ue_hw.h FLEX_SWITCH != EdgeTX FlexAnalogConfig");
static_assert(uehw::FLEX_TYPE_COUNT == FLEX_SWITCH + 1, "ue_hw.h FLEX_TYPE_COUNT: Switch must be EdgeTX's last flex type");
static_assert(uehw::FLEX_TYPE == FX_TYPE && uehw::FLEX_INVERT == FX_INVERT && uehw::FLEX_NAME == FX_NAME,
              "ue_hw.h FlexField != protocol FlexSub");

static uint8_t nSticks() { uint8_t n = adcGetMaxInputs(ADC_INPUT_MAIN); return n > MAX_STICKS ? MAX_STICKS : n; }
static uint8_t nFlex()   { uint8_t n = adcGetMaxInputs(ADC_INPUT_FLEX); return n > MAX_POTS ? MAX_POTS : n; }
static uint8_t nSwitch() { uint8_t n = switchGetMaxSwitches(); return n > MAX_SWITCHES ? MAX_SWITCHES : n; }
// a switch whose type is set here: a physical one (a customisable function switch has its own menu, radio_cfs)
static bool swHere(uint8_t i) { return i < nSwitch() && !switchIsCustomSwitch(i); }

// The flex types EdgeTX offers this input: None..Axis Y, and Switch while a flex switch is free (isPotTypeAvailable).
// Switch is the last type, so "not offered" = one option fewer.
static uint8_t flexTypedSwitch() { uint8_t c = 0; for (uint8_t i = 0; i < nFlex(); i++) if (getPotType(i) == FLEX_SWITCH) c++; return c; }
static bool typeOffered(uint8_t i, uint8_t t) { return uehw::potTypeOffered(t, getPotType(i), MAX_FLEX_SWITCHES, flexTypedSwitch()); }

// true = answered with a NACK (nack set); false = stored
static bool setName(uint8_t adcType, uint8_t i, uint8_t type, const uint8_t* d, uint8_t len, uint8_t& nack)
{
  if (type != T_STR) { nack = NACK_BAD_TYPE; return true; }
  char name[LEN_ANA_NAME + 1];
  if (!uehw::nameFromWrite(d, len, LEN_ANA_NAME, name)) { nack = NACK_OUT_OF_RANGE; return true; }
  analogSetCustomLabel(adcType, i, name, LEN_ANA_NAME);   // zero-filled: a shorter name replaces a longer one whole
  return false;
}

bool ueCfgHwGet(uint16_t id, uint8_t* out, size_t& n)
{
  if (id >= CFG_STICKNAME_BASE && id < CFG_STICKNAME_BASE + nSticks()) {
    n = vStr(id, analogGetCustomLabel(ADC_INPUT_MAIN, (uint8_t)(id - CFG_STICKNAME_BASE)), LEN_ANA_NAME, out); return true;
  }
  if (id >= CFG_SWTYPE_BASE && id < CFG_SWTYPE_BASE + MAX_SWITCHES && swHere((uint8_t)(id - CFG_SWTYPE_BASE))) {
    n = vEnum(id, (uint8_t)g_eeGeneral.switchType((uint8_t)(id - CFG_SWTYPE_BASE)), out); return true;
  }
  if (id >= CFG_FLEX_BASE && id < CFG_FLEX_BASE + (nFlex() << 4)) {
    const uint8_t i = (uint8_t)((id - CFG_FLEX_BASE) >> 4);
    switch (id & 0x0F) {
      case FX_TYPE:   n = vEnum(id, getPotType(i), out); return true;
      case FX_INVERT: n = vBool(id, getPotInversion(i) ? 1 : 0, out); return true;
      case FX_NAME:   n = vStr(id, analogGetCustomLabel(ADC_INPUT_FLEX, i), LEN_ANA_NAME, out); return true;
    }
  }
  return false;
}

bool ueCfgHwSet(uint16_t id, uint8_t type, const uint8_t* d, uint8_t len, uint8_t& nack)
{
  if (id >= CFG_STICKNAME_BASE && id < CFG_STICKNAME_BASE + nSticks()) {
    if (setName(ADC_INPUT_MAIN, (uint8_t)(id - CFG_STICKNAME_BASE), type, d, len, nack)) return true;
  }
  else if (id >= CFG_SWTYPE_BASE && id < CFG_SWTYPE_BASE + MAX_SWITCHES && swHere((uint8_t)(id - CFG_SWTYPE_BASE))) {
    const uint8_t i = (uint8_t)(id - CFG_SWTYPE_BASE);
    if (type != T_ENUM || len != 1) { nack = NACK_BAD_TYPE; return true; }
    if (d[0] > switchGetMaxType(i)) { nack = NACK_OUT_OF_RANGE; return true; }
    g_eeGeneral.switchSetType(i, (SwitchConfig)d[0]);
  }
  else if (id >= CFG_FLEX_BASE && id < CFG_FLEX_BASE + (nFlex() << 4)) {
    const uint8_t i = (uint8_t)((id - CFG_FLEX_BASE) >> 4);
    switch (id & 0x0F) {
      case FX_TYPE:
        if (type != T_ENUM || len != 1) { nack = NACK_BAD_TYPE; return true; }
        if (!typeOffered(i, d[0])) { nack = NACK_OUT_OF_RANGE; return true; }
        setPotType(i, d[0]);
        switchFixFlexConfig();                               // a flex switch on an input that is no longer a Switch goes
        if (d[0] == FLEX_MULTIPOS) setPotInversion(i, 0);    // a 6-pos has no invert
        break;
      case FX_INVERT:
        if (type != T_BOOL || len != 1) { nack = NACK_BAD_TYPE; return true; }
        if (d[0] > 1 || (d[0] && IS_POT_MULTIPOS(i))) { nack = NACK_OUT_OF_RANGE; return true; }
        setPotInversion(i, d[0]);
        break;
      case FX_NAME:
        if (setName(ADC_INPUT_FLEX, i, type, d, len, nack)) return true;
        break;
      default: return false;
    }
  }
  else return false;
  storageDirty(EE_GENERAL);
  nack = 0;
  return true;
}

// The whole of PAGE_RADIO_ANALOGS, in the menu's order (uehw::rowAt). Every row is described whatever its value (the app
// hides a 6-pos's invert itself), so a write never changes which rows exist. Labels are the inputs' hardware names
// (Rud.., S1.., SA..), never the custom ones: the app keys its list on them.
bool ueCfgHwRow(uint16_t page, uint16_t idx, RowDef& r, char* buf)
{
  (void)buf;
  if (page != PAGE_RADIO_ANALOGS) return false;
  uehw::Row w;
  if (!uehw::rowAt(idx, nSticks(), nFlex(), nSwitch(), w)) return false;
  switch (w.kind) {
    case uehw::ROW_STICK_NAME:
      mkField(r, (uint16_t)(CFG_STICKNAME_BASE + w.input), T_STR, 0, LEN_ANA_NAME, 1,
              analogGetCanonicalName(ADC_INPUT_MAIN, w.input), "", nullptr, 0, IC_NONE);
      return true;
    case uehw::ROW_FLEX: {
      const uint16_t id = (uint16_t)(CFG_FLEX_BASE + (w.input << 4) + w.field);
      const char* label = adcGetInputLabel(ADC_INPUT_FLEX, w.input);
      if (w.field == FX_TYPE) {
        const uint8_t nopt = typeOffered(w.input, FLEX_SWITCH) ? uehw::FLEX_TYPE_COUNT : uehw::FLEX_SWITCH;
        mkField(r, id, T_ENUM, 0, nopt - 1, 1, label, "", STR_POTTYPES, nopt, IC_NONE);
      }
      else if (w.field == FX_INVERT) mkField(r, id, T_BOOL, 0, 1, 1, label, "", nullptr, 0, IC_NONE);
      else mkField(r, id, T_STR, 0, LEN_ANA_NAME, 1, label, "", nullptr, 0, IC_NONE);
      return true;
    }
    default: {
      const uint8_t mx = (uint8_t)switchGetMaxType(w.input);
      mkField(r, (uint16_t)(CFG_SWTYPE_BASE + w.input), T_ENUM, 0, mx, 1, switchGetDefaultName(w.input), "",
              STR_SWTYPES, (uint8_t)(mx + 1), IC_NONE);
      r.visible = !switchIsCustomSwitch(w.input);
      return true;
    }
  }
}
