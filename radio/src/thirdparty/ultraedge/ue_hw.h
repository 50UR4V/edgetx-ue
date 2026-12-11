// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (e): the pure parts of the hardware config page (ue_cfg_hw.cpp), host-tested in ue_hw_test.cpp.
// No EdgeTX headers: the firmware passes in what it reads from the radio.
#pragma once

#include <stdint.h>

namespace uehw {

// ---- PAGE_RADIO_ANALOGS row layout ---------------------------------------------------------------------------------------
// EdgeTX's Hardware menu order (stdlcd radio_hardware.cpp, colour hw_inputs.cpp): the sticks (name), then each pot / slider /
// 6-pos (type, invert, name), then each switch (type). Row idx → which input and which field. Rows never move when a value
// changes (a hidden one keeps its slot), so the app's list stays put after a write.
enum RowKind : uint8_t { ROW_STICK_NAME, ROW_FLEX, ROW_SWITCH_TYPE };
enum FlexField : uint8_t { FLEX_TYPE = 0, FLEX_INVERT = 1, FLEX_NAME = 2, FLEX_FIELDS = 3 };   // = protocol FlexSub
struct Row { uint8_t kind, input, field; };

inline bool rowAt(uint16_t idx, uint8_t nStick, uint8_t nFlex, uint8_t nSwitch, Row& r)
{
  if (idx < nStick) { r = {ROW_STICK_NAME, (uint8_t)idx, 0}; return true; }
  idx = (uint16_t)(idx - nStick);
  if (idx < (uint16_t)nFlex * FLEX_FIELDS) { r = {ROW_FLEX, (uint8_t)(idx / FLEX_FIELDS), (uint8_t)(idx % FLEX_FIELDS)}; return true; }
  idx = (uint16_t)(idx - nFlex * FLEX_FIELDS);
  if (idx < nSwitch) { r = {ROW_SWITCH_TYPE, (uint8_t)idx, 0}; return true; }
  return false;
}

// ---- Names (stick and flex input names, CFG_STICKNAME_BASE / FX_NAME) ---------------------------------------------------
// EdgeTX keeps LEN_ANA_NAME (3) characters, NUL-terminated (analogs.cpp _custom_names). A CONFIG_WRITE T_STR → the name to
// store, zero-filled to `cap`+1 so a shorter name replaces a longer one whole (analogSetCustomLabel strncpy's at most `len`
// characters and pads nothing). Trailing spaces/NULs are dropped; an empty write clears the name (EdgeTX shows the default).
// Refused: longer than `cap`, or a character EdgeTX's name editor can't show (outside printable ASCII).
inline bool nameFromWrite(const uint8_t* d, uint8_t len, uint8_t cap, char* out /* cap + 1 */)
{
  while (len && (d[len - 1] == 0 || d[len - 1] == ' ')) len--;
  if (len > cap) return false;
  for (uint8_t i = 0; i <= cap; i++) out[i] = 0;
  for (uint8_t i = 0; i < len; i++) {
    if (d[i] < 0x20 || d[i] > 0x7E) return false;
    out[i] = (char)d[i];
  }
  return true;
}

// ---- potsConfig (myeeprom.h POT_CFG_*): 4 bits per flex input, type in the low 3, invert above --------------------------
// The firmware edits it only through EdgeTX's setPotType / setPotInversion; these mirror that layout so a test can check the
// word EdgeTX stored, bit for bit.
constexpr uint8_t POT_TYPE_BITS = 3, POT_INV_BITS = 1, POT_BITS = POT_TYPE_BITS + POT_INV_BITS;
inline uint8_t potType(uint64_t cfg, uint8_t i) { return (uint8_t)((cfg >> (POT_BITS * i)) & ((1u << POT_TYPE_BITS) - 1)); }
inline bool potInverted(uint64_t cfg, uint8_t i) { return (cfg >> (POT_BITS * i + POT_TYPE_BITS)) & 1u; }
inline uint64_t potPack(uint64_t cfg, uint8_t i, uint8_t type, bool inv)
{
  const uint64_t mask = (uint64_t)((1u << POT_BITS) - 1) << (POT_BITS * i);
  const uint64_t v = (uint64_t)((type & ((1u << POT_TYPE_BITS) - 1)) | ((inv ? 1u : 0u) << POT_TYPE_BITS)) << (POT_BITS * i);
  return (cfg & ~mask) | v;
}

// ---- Flex input types (FlexAnalogConfig, edgetx_constants.h) -------------------------------------------------------------
// EdgeTX offers None .. Switch on every board (stdlcd and colour menus); "Switch" only while a flex switch is free
// (gui_common.cpp isPotTypeAvailable: MAX_FLEX_SWITCHES > 0 and fewer pots than that already typed Switch). An input that is
// already a Switch keeps it. A 6-pos (multipos) has no invert: EdgeTX hides the toggle and clears the bit.
constexpr uint8_t FLEX_NONE = 0, FLEX_MULTIPOS = 4, FLEX_SWITCH = 7, FLEX_TYPE_COUNT = 8;
inline bool potTypeOffered(uint8_t type, uint8_t current, uint8_t maxFlexSwitches, uint8_t flexTypedSwitch)
{
  if (type >= FLEX_TYPE_COUNT) return false;
  if (type != FLEX_SWITCH || current == FLEX_SWITCH) return true;
  return maxFlexSwitches > 0 && flexTypedSwitch < maxFlexSwitches;
}

}  // namespace uehw
