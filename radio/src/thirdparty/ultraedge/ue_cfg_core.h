// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS foundation (F, 2026-12-08): what the per-area config files share with companion_emit.cpp.
//
// The typed-field value helpers and the describe-row model of companion_emit.cpp (declared here, so the area files build
// rows and values the same way) and the hooks each area file provides. Firmware only (EdgeTX headers);
// the routing itself is pure and host-tested in ue_cfg_route.h.
//
// ---- The hook contract (every area file, ue_cfg_<area>.cpp) ------------------------------------------------------------
//   bool ueCfg<Area>Get(id, out, n)          the id is this area's (uecfg::areaOf): fill `out` with a CONFIG_VALUE
//                                            payload (cfgValuePayload / v*; at most 4 + 64 bytes), set n, return true.
//                                            false = not answered: the radio NACKs the read with NACK_UNKNOWN_FIELD.
//   bool ueCfg<Area>Set(id, type, d, len, nack)
//                                            validate and write; nack = 0 on success or a NackReason; return true.
//                                            false = not answered: NACK_UNKNOWN_FIELD. The live refusal
//                                            (ue3xsec::cfgRefusedWhileLive) runs BEFORE this hook; never re-decide it.
//   bool ueCfg<Area>Row(page, idx, r, buf)   row `idx` of what this area adds to `page` (see below); false = no more.
//                                            buf: 16 bytes for a built label. Set r.visible = false to keep a slot hidden.
// An id areaOf() gives to an area never falls through to another handler (the trainer, teGet), answered or not.
//
// ---- Which pages call which Row hook (call order) -----------------------------------------------------------------------
//   New pages, owned whole by their area (idx from 0):
//     PAGE_FAILSAFE -> Failsafe (a) · PAGE_RADIO_ANALOGS -> Hw (e) · PAGE_RADIO_PORTS -> Ports (f)
//   Existing pages, the area's rows come AFTER the companion's own (idx from 0 = the first row after them; the core
//   row count is build-dependent, e.g. Radio Setup has the clock only with RTCLOCK, so the dispatcher subtracts it):
//     PAGE_MODEL_SETUP -> Checklist (a) · PAGE_MOD_BASE + module -> Module (b) · PAGE_TELEM_BASE + sensor -> Sensors (c)
//     PAGE_RADIO_SETUP, PAGE_RADIO_HW -> Radio (d). PAGE_RADIO_SWITCHES has NO tail: a 1.8.1 app draws every row there as
//     a switch-name box, so switch types go on PAGE_RADIO_ANALOGS (plan §8).
//   Before adding rows after an existing page's own, check how a 1.8.1 app draws them (Radio Setup / Hardware: unknown
//   fields go to an "Other" group; read-only T_STR and write-triggers have no special look there).
//   A batch that must reorder an existing page's own rows edits that page's case in companion_emit.cpp (reviewed).
//   None of these pages is in MSG_GET_PAGES: an older app would append an unknown page as a tab.
//
// ---- Live refusal and restructure ---------------------------------------------------------------------------------------
//   ue3xsec::cfgRefusedWhileLive (see the UltraEdge 3.x notes) already refuses every reserved family and id the plan marks
//   "refused"; a batch adds a line there only for a NEW refused id, with its Ue3xSec test. A write that changes which
//   rows are visible adds its id to writeIsStructural (companion_emit.cpp).
#pragma once

#include <stdint.h>
#include <stddef.h>
#include "edgetx.h"
#include "protocol.h"
#include "ue_cfg_route.h"

// ---- Values (CONFIG_VALUE payloads) -------------------------------------------------------------------------------------
// Defined in companion_emit.cpp (moved there unchanged, no longer static), declared here for the area files. Not
// `inline`: inlined at every call site they cost ~600 B of flash on QX7.
size_t cfgValuePayload(uint16_t id, uint8_t type, const uint8_t* data, uint8_t len, uint8_t* out);   // [id(2), type, len, bytes]
void putI16(uint8_t* b, int16_t v);
size_t strTrim(const char* src, uint8_t cap, char* tmp);
void putI16v(uint8_t* b, int16_t v);
size_t vI16(uint16_t id, int16_t v, uint8_t* out);
size_t vU16(uint16_t id, uint16_t v, uint8_t* out);
size_t vBool(uint16_t id, uint8_t v, uint8_t* out);
size_t vEnum(uint16_t id, uint8_t v, uint8_t* out);
size_t vStr(uint16_t id, const char* s, uint8_t cap, uint8_t* out);
uint8_t setStrField(char* dst, uint8_t cap, uint8_t type, const uint8_t* d, uint8_t len);   // NUL-padded, marks the model dirty
int16_t rdI16(const uint8_t* d);

// Per-item id layout (docs/11): id = <BASE> + item*ITEM_STRIDE + sub.
inline uint16_t itemOf(uint16_t id, uint16_t base){ return (uint16_t)((id-base)/ultraedge::ITEM_STRIDE); }
inline uint8_t  subOf (uint16_t id, uint16_t base){ return (uint8_t)((id-base)%ultraedge::ITEM_STRIDE); }

// ---- Row model (docs/10) ------------------------------------------------------------------------------------------------
// A page is a list of rows; each row is a FIELD (editable) or a LINK (opens a
// target page). The radio emits only currently-visible rows (server-side
// isVisible, mirroring EdgeTX colorlcd). buildRowDesc serializes one row;
// pageRow(page, idx) yields the idx-th row with its visibility.
struct RowDef {
  uint16_t id; uint8_t kind; uint8_t type; uint8_t icon;
  int32_t vmin, vmax, vstep;
  const char* label; const char* unit;
  const char* const* opts; uint8_t optCount;
  uint16_t target; bool visible; uint8_t refDomain;
};

void mkField(RowDef& r, uint16_t id, uint8_t type, int32_t mn, int32_t mx, int32_t st, const char* label, const char* unit,
             const char* const* opts, uint8_t nopt, uint8_t icon);
void mkRef(RowDef& r, uint16_t id, uint8_t domain, int32_t mn, int32_t mx, const char* label, uint8_t icon);
void mkLink(RowDef& r, uint16_t id, uint16_t target, const char* label, uint8_t icon);

// ---- The area hooks (empty in F; each batch fills its own file) ---------------------------------------------------------
#define UE_CFG_AREA_HOOKS(Area)                                                                   \
  bool ueCfg##Area##Get(uint16_t id, uint8_t* out, size_t& n);                                    \
  bool ueCfg##Area##Set(uint16_t id, uint8_t type, const uint8_t* d, uint8_t len, uint8_t& nack); \
  bool ueCfg##Area##Row(uint16_t page, uint16_t idx, RowDef& r, char* buf);
UE_CFG_AREA_HOOKS(Checklist)   // (a) ue_cfg_checklist.cpp
UE_CFG_AREA_HOOKS(Failsafe)    // (a) ue_cfg_failsafe.cpp
UE_CFG_AREA_HOOKS(Module)      // (b) ue_cfg_module.cpp
UE_CFG_AREA_HOOKS(Sensors)     // (c) ue_cfg_sensors.cpp
UE_CFG_AREA_HOOKS(Radio)       // (d) ue_cfg_radio.cpp
UE_CFG_AREA_HOOKS(Hw)          // (e) ue_cfg_hw.cpp
UE_CFG_AREA_HOOKS(Ports)       // (f) ue_cfg_ports.cpp
#undef UE_CFG_AREA_HOOKS
// (c) MSG_LIST_OP on the sensor list (CFG_TELEM_BASE): 0 or the NACK reason. companion_emit.cpp's doListOp calls it.
uint8_t ueSensorsListOp(uint16_t index, uint8_t op, uint16_t arg);

// One row per uecfg::Area (index = the Area value; AREA_CORE and AREA_RESERVED have none). companion_emit.cpp dispatches
// through it.
struct UeCfgAreaHooks {
  bool (*get)(uint16_t id, uint8_t* out, size_t& n);
  bool (*set)(uint16_t id, uint8_t type, const uint8_t* d, uint8_t len, uint8_t& nack);
  bool (*row)(uint16_t page, uint16_t idx, RowDef& r, char* buf);
};
