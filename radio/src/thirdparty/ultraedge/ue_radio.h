// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (d): the pure parts of the radio scalars (ue_cfg_radio.cpp), host-tested in ue_radio_test.cpp.
// No EdgeTX headers: the firmware passes in what it reads from the radio.
#pragma once

#include <stdint.h>
#include <string.h>

namespace ueradio {

// ---- Battery calibration (CFG_GEN_BATT_NOW write) ------------------------------------------------------------------------
// EdgeTX's measured voltage is linear in txVoltageCalibration c: V(c) = k * (CAL + c) + offset (battery_voltage.cpp), with
// CAL (128 on the Taranis family, 1000 elsewhere) and offset private to that file. The firmware reads V at c = -127 and
// c = +127 (vLo, vHi, 0.01 V) and asks for the c that reads `target`: no target constants needed. Returns false (nothing to
// change) when the battery isn't measured (vHi <= vLo) or the target needs a calibration outside EdgeTX's -127..127.
inline bool calibrationFor(uint16_t vLo, uint16_t vHi, uint16_t target, int8_t& out)
{
  if (vHi <= vLo) return false;
  const int32_t span = (int32_t)vHi - (int32_t)vLo;                        // the voltage change over 254 steps
  const int32_t num = ((int32_t)target - (int32_t)vLo) * 254;              // steps above -127, scaled by span
  int32_t c = -127 + (num >= 0 ? (num + span / 2) / span : -((-num + span / 2) / span));   // nearest step
  if (c < -127 || c > 127) return false;
  out = (int8_t)c;
  return true;
}

// ---- Voice language (CFG_GEN_TTS_LANG) -----------------------------------------------------------------------------------
// EdgeTX's voice languages (radio/src/CMakeLists.txt TTS_LANGUAGES, translations/tts/tts.h), as stored in ttsLanguage[2]:
// two lowercase letters. The companion image carries only the English pack (ui_companion_stubs.cpp), so the radio can't
// list them itself; the code is stored as EdgeTX stores it and the phone's call-outs follow it.
constexpr const char TTS_CODES[] = "arcnczdadeenesfifrhehuitjpkonlplptrusesktwua";
constexpr uint8_t TTS_COUNT = (sizeof(TTS_CODES) - 1) / 2;

inline bool ttsKnown(const char* two)
{
  for (uint8_t i = 0; i < TTS_COUNT; i++)
    if (two[0] == TTS_CODES[2 * i] && two[1] == TTS_CODES[2 * i + 1]) return true;
  return false;
}

// A CONFIG_WRITE T_STR payload → the two stored chars (exactly two letters, any case; trailing NULs/spaces allowed).
inline bool ttsFromWrite(const uint8_t* d, uint8_t len, char out[2])
{
  if (len < 2) return false;
  for (uint8_t i = 2; i < len; i++) if (d[i] != 0 && d[i] != ' ') return false;
  char c[2];
  for (uint8_t i = 0; i < 2; i++) {
    char ch = (char)d[i];
    if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    c[i] = ch;
  }
  if (!ttsKnown(c)) return false;
  out[0] = c[0]; out[1] = c[1];
  return true;
}

// ---- Default channel order (CFG_GEN_TEMPLATE) ----------------------------------------------------------------------------
// One order's name from its four channel codes (EdgeTX inputMappingChannelOrder(order, 0..3): RUD 0, ELE 1, THR 2, AIL 3),
// in EdgeTX's letters: R E T A (stdlcd putsChnLetter / STR_RETA123). 0 → "RETA", 17 → "TAER", 21 → "AETR".
inline void channelOrderName(const uint8_t ch[4], char out[5])
{
  static const char L[] = "RETA";
  for (uint8_t i = 0; i < 4; i++) out[i] = L[ch[i] & 3];
  out[4] = 0;
}

// ---- Backlight off delay (CFG_GEN_LIGHT_OFF) -----------------------------------------------------------------------------
// EdgeTX stores lightAutoOff in 5 s steps, 0..600 s (stdlcd radio_setup.cpp "Duration", lightAutoOff*5). The field is in
// seconds; a value that isn't a multiple of 5 or is over 600 is refused.
constexpr uint16_t LIGHT_OFF_MAX_S = 600, LIGHT_OFF_STEP_S = 5;
inline bool lightOffFromSeconds(uint16_t s, uint8_t& out)
{
  if (s > LIGHT_OFF_MAX_S || s % LIGHT_OFF_STEP_S) return false;
  out = (uint8_t)(s / LIGHT_OFF_STEP_S);
  return true;
}

}  // namespace ueradio
