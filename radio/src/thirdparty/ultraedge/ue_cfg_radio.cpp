// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (d): radio scalars (CFG_GEN_BATT_CAL .. CFG_GEN_LIGHT_OFF); rows after Radio Setup's and Hardware's own.
//
// Area file created empty by the foundation step (F, 2026-12-08); batch (d) fills it. The hook contract, the ids this
// area owns (uecfg::areaOf, ue_cfg_route.h) and the pages whose rows it adds are in ue_cfg_core.h. Every setter does what
// EdgeTX's own menu does (COMPANION-GAPS-PLAN.md §1); the pure parts are in ue_radio.h (host test ue_radio_test.cpp).
// All of these are allowed while the model is live (plan §2 registry): nothing here touches RF or the mixer.
//
//   78 CFG_GEN_BATT_CAL   T_I16 txVoltageCalibration -127..127      stdlcd radio_hardware.cpp ITEM_RADIO_HARDWARE_BATTERY_CALIB
//   79 CFG_GEN_BATT_NOW   T_U16 the measured voltage, 0.01 V;        same row: EdgeTX shows getBatteryVoltage() while the
//                         a WRITE is the pilot's voltmeter reading   pilot edits the calibration. NOT described as a row (the
//                         and the calibration follows it             app reads it when 78 is described): a 1.8.1 app puts
//                         (ueradio::calibrationFor)                  unknown Hardware fields in "Other" and never sees it
//   80 CFG_GEN_TTS_LANG   T_STR 2 ttsLanguage (EdgeTX's 22 codes)   stdlcd radio_setup.cpp ITEM_RADIO_SETUP_VOICE_LANGUAGE
//   81 CFG_GEN_TEMPLATE   T_ENUM templateSetup, EdgeTX's names       stdlcd radio_setup.cpp ITEM_RADIO_SETUP_RX_CHANNEL_ORD
//   82 CFG_GEN_LIGHT_OFF  T_U16 seconds, 0..600 step 5              stdlcd radio_setup.cpp ITEM_RADIO_SETUP_BACKLIGHT_DELAY
#include "ue_cfg_core.h"
#include "ue_radio.h"
#include "input_mapping.h"
#include "hal/adc_driver.h"

using namespace ultraedge;

// EdgeTX's channel-order names, built once from its own table (inputMappingChannelOrder): no copy of the list in flash.
static const uint8_t MAX_ORDERS = 24;
static char s_orderName[MAX_ORDERS][5];
static const char* s_orderOpts[MAX_ORDERS];
static uint8_t orderOpts()
{
  uint8_t n = inputMappingGetMaxChannelOrder();
  if (n > MAX_ORDERS) n = MAX_ORDERS;
  if (!s_orderOpts[0]) {
    for (uint8_t o = 0; o < n; o++) {
      uint8_t ch[4];
      for (uint8_t i = 0; i < 4; i++) ch[i] = inputMappingChannelOrder(o, i);
      ueradio::channelOrderName(ch, s_orderName[o]);
      s_orderOpts[o] = s_orderName[o];
    }
  }
  return n;
}

bool ueCfgRadioGet(uint16_t id, uint8_t* out, size_t& n)
{
  switch (id) {
    case CFG_GEN_BATT_CAL:  n = vI16(id, g_eeGeneral.txVoltageCalibration, out); return true;
    case CFG_GEN_BATT_NOW:  n = vU16(id, getBatteryVoltage(), out); return true;
    case CFG_GEN_TTS_LANG:  n = vStr(id, g_eeGeneral.ttsLanguage, sizeof(g_eeGeneral.ttsLanguage), out); return true;
    case CFG_GEN_TEMPLATE:  n = vEnum(id, g_eeGeneral.templateSetup, out); return true;
    case CFG_GEN_LIGHT_OFF: n = vU16(id, (uint16_t)(g_eeGeneral.lightAutoOff * ueradio::LIGHT_OFF_STEP_S), out); return true;
  }
  return false;
}

bool ueCfgRadioSet(uint16_t id, uint8_t type, const uint8_t* d, uint8_t len, uint8_t& nack)
{
  switch (id) {
    case CFG_GEN_BATT_CAL: {
      if (type != T_I16 || len != 2) { nack = NACK_BAD_TYPE; return true; }
      int16_t v = rdI16(d);
      if (v < -127 || v > 127) { nack = NACK_OUT_OF_RANGE; return true; }
      g_eeGeneral.txVoltageCalibration = (int8_t)v;
      break;
    }
    case CFG_GEN_BATT_NOW: {   // the pilot's voltmeter reading (0.01 V): the calibration that makes the radio read it
      if (type != T_U16 || len != 2) { nack = NACK_BAD_TYPE; return true; }
      const uint16_t target = (uint16_t)rdI16(d);
      const int8_t was = g_eeGeneral.txVoltageCalibration;
      g_eeGeneral.txVoltageCalibration = -127; const uint16_t lo = getBatteryVoltage();
      g_eeGeneral.txVoltageCalibration = 127;  const uint16_t hi = getBatteryVoltage();
      int8_t c;
      if (!ueradio::calibrationFor(lo, hi, target, c)) { g_eeGeneral.txVoltageCalibration = was; nack = NACK_OUT_OF_RANGE; return true; }
      g_eeGeneral.txVoltageCalibration = c;
      break;
    }
    case CFG_GEN_TTS_LANG: {
      if (type != T_STR) { nack = NACK_BAD_TYPE; return true; }
      char t[2];
      if (!ueradio::ttsFromWrite(d, len, t)) { nack = NACK_OUT_OF_RANGE; return true; }
      memcpy(g_eeGeneral.ttsLanguage, t, 2);
      // as the menu does: the pack the radio speaks with (the companion image has English only, so it stays English;
      // getLanguageId answers 0 there for any other code, translations.cpp)
      currentLanguagePackIdx = getLanguageId(g_eeGeneral.ttsLanguage);
      currentLanguagePack = languagePacks[currentLanguagePackIdx];
      break;
    }
    case CFG_GEN_TEMPLATE: {
      if (type != T_ENUM || len != 1) { nack = NACK_BAD_TYPE; return true; }
      if (d[0] >= inputMappingGetMaxChannelOrder()) { nack = NACK_OUT_OF_RANGE; return true; }
      g_eeGeneral.templateSetup = d[0];
      break;
    }
    case CFG_GEN_LIGHT_OFF: {
      if (type != T_U16 || len != 2) { nack = NACK_BAD_TYPE; return true; }
      uint8_t v;
      if (!ueradio::lightOffFromSeconds((uint16_t)rdI16(d), v)) { nack = NACK_OUT_OF_RANGE; return true; }
      g_eeGeneral.lightAutoOff = v;
      break;
    }
    default: return false;
  }
  storageDirty(EE_GENERAL);
  nack = 0;
  return true;
}

// Rows after the page's own (idx 0 = the first after them). How a 1.8.1 app draws them (F rule ii): it puts unknown Radio
// Setup / Hardware fields in "Other" as plain rows by type (a number, a choice with these options, a 2-letter text box),
// and each writes the same value this app does. CFG_GEN_BATT_NOW is not a row (see the top).
bool ueCfgRadioRow(uint16_t page, uint16_t idx, RowDef& r, char* buf)
{
  (void)buf;
  if (page == PAGE_RADIO_SETUP) {
    switch (idx) {
      case 0: mkField(r, CFG_GEN_LIGHT_OFF, T_U16, 0, ueradio::LIGHT_OFF_MAX_S, ueradio::LIGHT_OFF_STEP_S, "Backlight off", "s", nullptr, 0, IC_NONE); return true;
      case 1: mkField(r, CFG_GEN_TTS_LANG, T_STR, 0, 2, 1, "Voice language", "", nullptr, 0, IC_NONE); return true;
      case 2: { uint8_t n = orderOpts(); mkField(r, CFG_GEN_TEMPLATE, T_ENUM, 0, n - 1, 1, "Channel order", "", s_orderOpts, n, IC_NONE); return true; }
    }
    return false;
  }
  if (page == PAGE_RADIO_HW && idx == 0) {
    mkField(r, CFG_GEN_BATT_CAL, T_I16, -127, 127, 1, "Battery calib.", "", nullptr, 0, IC_NONE);
    return true;
  }
  return false;
}
