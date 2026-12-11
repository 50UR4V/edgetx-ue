// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (b): RF module detail — which rows the RF page shows for a module, and the value encodings.
//
// The rows mirror EdgeTX's B&W model setup for one module (gui/128x64/model_setup.cpp, the *_MODULE_ROWS lists at :528
// and :559 and the cases at :1440 type/subtype, :1675 MULTI protocol, :1712 MULTI subtype, :1990 receiver number / PPM
// frame, :2222 options, :2305 power, :2363 autobind). Visibility is decided from what EdgeTX's own predicates say about
// the module (ModView, filled by ue_cfg_module.cpp); the encodings below are the menu's own (PPM frame 22.5 ms + 0.5 ms
// steps, delay 300 us + 50 us steps, MULTI option per protocol). ACCESS (PXX2) is not here (R-ACCESS-APP), nor CRSF/ELRS
// detail beyond the receiver number (the ELRS Lua tool covers it), nor SBUS refresh rate (no id reserved).
//
// Pure functions, host-tested (ue_module_test.cpp).
#pragma once
#include <stdint.h>
#include "protocol.h"

namespace uemodule {

// What EdgeTX's predicates say about one module (isModuleXJT, isModuleR9MNonAccess, MULTIMODULE_PROTOCOL_KNOWN, ...).
struct ModView {
  bool xjt, r9m, dsm2, sbus, ppm, multi;   // the module type (R9M = non-ACCESS R9M, the menu's isModuleR9MNonAccess)
  bool multiKnown;                          // MULTIMODULE_PROTOCOL_KNOWN
  bool multiHasSubtype;                     // MULTIMODULE_HAS_SUBTYPE
  bool rxMulti;                             // IS_RX_MULTI: a receiver protocol (no autobind; "LNA disable" for low power)
  bool rxNum;                               // isModuleRxNumAvailable
  bool optionTitle;                         // getMultiOptionTitle() != nullptr
};

// Is ModSub `sub` (MOD_PROTO .. MOD_PPM_POL) a row of this module, as EdgeTX's menu shows it?
inline bool visible(uint8_t sub, const ModView& v)
{
  using namespace ultraedge;
  switch (sub) {
    case MOD_PROTO:     return v.multi;
    case MOD_SUBTYPE:   return v.xjt || v.r9m || v.dsm2 || v.sbus || v.ppm || (v.multi && v.multiHasSubtype);
    case MOD_RXNUM:     return v.rxNum && !v.ppm && !v.sbus;   // that menu line shows the PPM / SBUS settings instead
    case MOD_PPM_FRAME:
    case MOD_PPM_DELAY:
    case MOD_PPM_POL:   return v.ppm;
    case MOD_POWER:     return v.r9m;
    case MOD_LOWPOWER:  return v.multiKnown;
    case MOD_OPTION:    return v.multiKnown && v.optionTitle;
    case MOD_AUTOBIND:  return v.multiKnown && !v.rxMulti;
    default:            return false;
  }
}

// ---- PPM (moduleData.ppm): frame = 22.5 ms + frameLength * 0.5 ms (-20..35), delay = 300 us + delay * 50 us (-4..10).
// The app sees microseconds, as on the model trainer page (CFG_MTRN_FRAME / CFG_MTRN_DELAY).
static constexpr uint16_t PPM_FRAME_MIN = 12500, PPM_FRAME_MAX = 40000, PPM_FRAME_STEP = 500;
static constexpr uint16_t PPM_DELAY_MIN = 100, PPM_DELAY_MAX = 800, PPM_DELAY_STEP = 50;
inline uint16_t ppmFrameUs(int8_t frameLength) { return (uint16_t)(22500 + 500 * frameLength); }
inline uint16_t ppmDelayUs(int8_t delay) { return (uint16_t)(300 + 50 * delay); }
inline bool ppmFrameOf(uint16_t us, int8_t& out)
{
  if (us < PPM_FRAME_MIN || us > PPM_FRAME_MAX || (us - PPM_FRAME_MIN) % PPM_FRAME_STEP) return false;
  out = (int8_t)(((int)us - 22500) / 500);
  return true;
}
inline bool ppmDelayOf(uint16_t us, int8_t& out)
{
  if (us < PPM_DELAY_MIN || us > PPM_DELAY_MAX || (us - PPM_DELAY_MIN) % PPM_DELAY_STEP) return false;
  out = (int8_t)(((int)us - 300) / 50);
  return true;
}

// ---- R9M (non-ACCESS) power (moduleData.pxx.power): the list depends on the region (FCC variants vs EU-LBT) and on
// R9M Lite (non-Pro). R9M Lite FCC has one value, shown for information (a read-only row: max 0).
enum PowerTable : uint8_t { PWR_FCC, PWR_LBT, PWR_LITE_FCC, PWR_LITE_LBT };
struct Power { PowerTable table; uint8_t max; };
// maxima: R9M_FCC_POWER_MAX 3, R9M_LBT_POWER_MAX 3, R9M_LITE_LBT_POWER_MAX 2 (modules_constants.h; asserted in the firmware)
inline Power power(bool fccVariant, bool liteNonPro)
{
  if (fccVariant) return liteNonPro ? Power{PWR_LITE_FCC, 0} : Power{PWR_FCC, 3};
  return liteNonPro ? Power{PWR_LITE_LBT, 2} : Power{PWR_LBT, 3};
}
// A new power value changes the channels as the menu does: FCC only clamps a count above the new maximum (and then
// starts at 1); EU-LBT always starts at channel 1 and clamps the count. count and maxCount are EdgeTX's "_M8" (count - 8).
inline void powerChannels(bool fccVariant, int8_t maxCountM8, uint8_t& start, int8_t& countM8)
{
  if (fccVariant) {
    if (countM8 > maxCountM8) { start = 0; countM8 = maxCountM8; }
  } else {
    start = 0;
    if (countM8 > maxCountM8) countM8 = maxCountM8;
  }
}

// ---- MULTI option (moduleData.multi.optionValue), shaped per protocol as model_setup.cpp:2222 draws it.
enum OptTitle : uint8_t { TITLE_NONE, TITLE_RFPOWER, TITLE_TELEMETRY, TITLE_WBUS, TITLE_OTHER };
enum OptKind : uint8_t {
  OPT_NONE,
  OPT_POWER,      // enum STR_MULTI_POWER, 0..15
  OPT_BAYANG,     // enum STR_MULTI_BAYANG_OPTIONS, min..max of the protocol
  OPT_AFHDS_HZ,   // number 50 + 5 * value (servo rate, Hz)
  OPT_WBUS,       // enum STR_MULTI_WBUS_MODE, 0..1
  OPT_DSM_BIT0,   // check box: bit 0 of the value (the rest keeps the DSM clone and servo-rate bits)
  OPT_BOOL,       // check box: the protocol's range is 0..1
  OPT_NUMBER,     // number min..max
};
struct OptShape { OptKind kind; int16_t vmin, vmax; };
// isAfhds2a / isDsm2: the module's rfProtocol is MODULE_SUBTYPE_MULTI_FS_AFHDS2A / _DSM2. min, max: getMultiOptionValues.
inline OptShape optShape(OptTitle title, bool isAfhds2a, bool isDsm2, int8_t min, int8_t max)
{
  if (title == TITLE_NONE)      return {OPT_NONE, 0, 0};
  if (title == TITLE_RFPOWER)   return {OPT_POWER, 0, 15};
  if (title == TITLE_TELEMETRY) return {OPT_BAYANG, min, max};
  if (isAfhds2a)                return {OPT_AFHDS_HZ, (int16_t)(50 + 5 * min), (int16_t)(50 + 5 * max)};
  if (title == TITLE_WBUS)      return {OPT_WBUS, 0, 1};
  if (isDsm2)                   return {OPT_DSM_BIT0, 0, 1};
  if (min == 0 && max == 1)     return {OPT_BOOL, 0, 1};
  return {OPT_NUMBER, min, max};
}
inline int16_t optShow(const OptShape& s, int8_t optionValue)
{
  switch (s.kind) {
    case OPT_AFHDS_HZ: return (int16_t)(50 + 5 * optionValue);
    case OPT_DSM_BIT0: return (int16_t)(optionValue & 0x01);
    default:           return optionValue;
  }
}
// The stored optionValue for a value the app sent, or false (out of range / not a step).
inline bool optStore(const OptShape& s, int16_t v, int8_t old, int8_t& out)
{
  if (s.kind == OPT_NONE || v < s.vmin || v > s.vmax) return false;
  switch (s.kind) {
    case OPT_AFHDS_HZ: if ((v - 50) % 5) return false; out = (int8_t)((v - 50) / 5); return true;
    case OPT_DSM_BIT0: out = (int8_t)((old & 0xFE) | v); return true;
    default:           out = (int8_t)v; return true;
  }
}

// ---- MULTI autobind row: for the DSM2 protocol the menu puts the servo rate there (bit 1 of optionValue: 0 = 22 ms,
// 1 = 11 ms); for every other protocol it is the autobind check box (multi.autoBindMode).
inline int8_t servoRateStore(int8_t old, uint8_t idx) { return (int8_t)((old & 0xFD) | ((idx & 1) << 1)); }
inline uint8_t servoRateShow(int8_t optionValue) { return (uint8_t)((optionValue & 0x02) >> 1); }

}  // namespace uemodule
