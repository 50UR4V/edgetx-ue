// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS foundation (F, 2026-12-08): which area file answers a config field id.
//
// Pure logic on numbers (protocol.h only), so the native tests (radio/src/tests/ue3x_model_access.cpp) and the host
// test (ue_cfg_route_test.cpp) run it. companion_emit.cpp's cfgGet/cfgSet ask areaOf() first: an id that belongs to an
// area goes to that area's hook (ue_cfg_core.h) and never falls through to the trainer (>= CFG_TRN_BASE) or the
// telemetry (teGet) branches below it. An area id its hook does not answer is NACK_UNKNOWN_FIELD. AREA_CORE is every
// id the companion handled before F; it takes the old path unchanged.
//
// Spans (the registry is protocol.h; COMPANION-GAPS-PLAN.md §2 is its source):
//   74-76 checklist (a) · 77 failsafe trigger (a) · 78-82 radio scalars (d) · 83-86 ports (f) · 87-95 spare
//   0xB000 | module<<4 | 4..15   module detail (b)    (ModSub 0-3 stay core)
//   0xB100-0xB1FF failsafe values (a) · 0xB300-0xB3FF serial ports (f) · 0xB400-0xB7FF flex inputs (e)
//   0xB800-0xB8FF stick names (e) · 0xB900-0xB9FF switch types (e)
//   CFG_TELEM_BASE + sensor * ITEM_STRIDE + 3..20   sensor detail (c)   (TeSub 0-2 and SUB_SUMMARY stay core)
//   Reserved and unowned (always NACK_UNKNOWN_FIELD): the rest of 0xB000-0xBFFF, and the ids between the last sensor
//   and CFG_SWNAME_BASE (0x8500 / 0x8780 / 0x8C60 .. 0x9FFF; they used to reach teGet with an out-of-range sensor).
//
// Command line (host test): see ue_cfg_route_test.cpp.
#pragma once

#include <stdint.h>
#include "protocol.h"

namespace uecfg {

enum Area : uint8_t {
  AREA_CORE = 0,     // not an R-COMPANION-GAPS id: the companion's own handlers, as before F
  AREA_CHECKLIST,    // (a) ue_cfg_checklist.cpp
  AREA_FAILSAFE,     // (a) ue_cfg_failsafe.cpp
  AREA_MODULE,       // (b) ue_cfg_module.cpp
  AREA_SENSORS,      // (c) ue_cfg_sensors.cpp
  AREA_RADIO,        // (d) ue_cfg_radio.cpp
  AREA_HW,           // (e) ue_cfg_hw.cpp
  AREA_PORTS,        // (f) ue_cfg_ports.cpp
  AREA_RESERVED,     // reserved, no owner yet: NACK_UNKNOWN_FIELD
};

static const uint16_t GAPS_SPARE_FIRST = 87, GAPS_SPARE_LAST = 95;
static const uint16_t FS_SPAN = 0x100, SER_SPAN = 0x100, FLEX_SPAN = 0x400, STICKNAME_SPAN = 0x100, SWTYPE_SPAN = 0x100;
static const uint16_t BLOCK_B_FIRST = 0xB000, BLOCK_B_END = 0xC000;   // == CFG_MOD_BASE .. CFG_TRN_BASE
static const uint8_t  TE_GAPS_FIRST = 3, TE_GAPS_LAST = 20;            // TeSub reserved for (c)

inline bool inSpan(uint16_t id, uint16_t base, uint16_t span) { return id >= base && (uint32_t)id < (uint32_t)base + span; }

// numModules: NUM_MODULES of the build; maxSensors: MAX_TELEMETRY_SENSORS of the build.
inline Area areaOf(uint16_t id, uint8_t numModules, uint16_t maxSensors)
{
  using namespace ultraedge;
  switch (id) {
    case CFG_CHECKLIST_SHOW: case CFG_CHECKLIST_INTERACTIVE: case CFG_CHECKLIST_FILE: return AREA_CHECKLIST;
    case CFG_FS_SET_ALL: return AREA_FAILSAFE;
    case CFG_GEN_BATT_CAL: case CFG_GEN_BATT_NOW: case CFG_GEN_TTS_LANG: case CFG_GEN_TEMPLATE: case CFG_GEN_LIGHT_OFF:
      return AREA_RADIO;
    case CFG_GEN_INT_MODULE: case CFG_GEN_INT_BAUD: case CFG_GEN_BT_NAME: case CFG_GEN_ANTENNA: return AREA_PORTS;
    default: break;
  }
  if (id >= GAPS_SPARE_FIRST && id <= GAPS_SPARE_LAST) return AREA_RESERVED;
  if (id >= BLOCK_B_FIRST && id < BLOCK_B_END) {
    const uint32_t modEnd = (uint32_t)CFG_MOD_BASE + ((uint32_t)numModules << 4);
    if (id < modEnd) return (id & 0x0F) >= MOD_PROTO ? AREA_MODULE : AREA_CORE;
    if (inSpan(id, CFG_FS_BASE, FS_SPAN)) return AREA_FAILSAFE;
    if (inSpan(id, CFG_SER_BASE, SER_SPAN)) return AREA_PORTS;
    if (inSpan(id, CFG_FLEX_BASE, FLEX_SPAN)) return AREA_HW;
    if (inSpan(id, CFG_STICKNAME_BASE, STICKNAME_SPAN)) return AREA_HW;
    if (inSpan(id, CFG_SWTYPE_BASE, SWTYPE_SPAN)) return AREA_HW;
    return AREA_RESERVED;
  }
  if (id >= CFG_TELEM_BASE && id < CFG_SWNAME_BASE) {
    const uint32_t teEnd = (uint32_t)CFG_TELEM_BASE + (uint32_t)maxSensors * ITEM_STRIDE;
    if (id >= teEnd) return AREA_RESERVED;
    uint8_t sub = (uint8_t)((id - CFG_TELEM_BASE) % ITEM_STRIDE);
    return (sub >= TE_GAPS_FIRST && sub <= TE_GAPS_LAST) ? AREA_SENSORS : AREA_CORE;
  }
  return AREA_CORE;
}

}  // namespace uecfg
