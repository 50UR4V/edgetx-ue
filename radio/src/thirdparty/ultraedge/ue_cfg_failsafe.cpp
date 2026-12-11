// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (a): custom failsafe values (CFG_FS_BASE + channel, CFG_FS_SET_ALL); page PAGE_FAILSAFE.
//
// The hook contract, the ids this area owns (uecfg::areaOf, ue_cfg_route.h) and the pages whose rows it adds are in
// ue_cfg_core.h. Every setter calls what EdgeTX's own menu calls (COMPANION-GAPS-PLAN.md §1): the per-channel editor of
// 128x64/model_failsafe.cpp (CHECK_INCDEC_MODELVAR in -lim..+lim, or Hold / None from its long-press menu) and its
// "Channels => failsafe", setCustomFailsafe(module) (pulses.cpp:604). Every write here is refused while the model may be
// live (ue3xsec::cfgRefusedWhileLive, before this hook).
//
// failsafeChannels[] is per model; the module only decides which channels "set all" fills (its range) and zeroes (the
// rest). So the page is one page for the model: channels 0 .. the end of the furthest Custom-failsafe module's range.
// The RF page links to it (ue_cfg_module.cpp, row id CFG_FS_LINK_BASE + module) while that module's failsafe is Custom.
#include "ue_cfg_core.h"
#include "ue_checklist.h"

using namespace ultraedge;

static uint8_t ueFsChannels()
{
  uint8_t ends[NUM_MODULES];
  for (uint8_t m = 0; m < NUM_MODULES; ++m) {
    const ModuleData& md = g_model.moduleData[m];
    ends[m] = md.failsafeMode == FAILSAFE_CUSTOM ? (uint8_t)(md.channelsStart + sentModuleChannels(m)) : 0;
  }
  return uefailsafe::pageChannels(ends, NUM_MODULES, MAX_OUTPUT_CHANNELS);
}

bool ueCfgFailsafeGet(uint16_t id, uint8_t* out, size_t& n)
{
  if (id >= CFG_FS_BASE && id < CFG_FS_BASE + MAX_OUTPUT_CHANNELS) {
    n = vI16(id, g_model.failsafeChannels[id - CFG_FS_BASE], out);
    return true;
  }
  return false;   // CFG_FS_SET_ALL (a trigger) and the link rows have no value
}

bool ueCfgFailsafeSet(uint16_t id, uint8_t type, const uint8_t* d, uint8_t len, uint8_t& nack)
{
  if (id == CFG_FS_SET_ALL) {   // payload: the module whose range is filled (EdgeTX's menu runs it for g_moduleIdx)
    if ((type != T_U8 && type != T_ENUM) || len != 1) { nack = NACK_BAD_TYPE; return true; }
    if (d[0] >= NUM_MODULES || g_model.moduleData[d[0]].failsafeMode != FAILSAFE_CUSTOM) { nack = NACK_OUT_OF_RANGE; return true; }
    setCustomFailsafe(d[0]);   // marks the model dirty
    nack = 0;
    return true;
  }
  if (id >= CFG_FS_BASE && id < CFG_FS_BASE + MAX_OUTPUT_CHANNELS) {
    if (type != T_I16 || len != 2) { nack = NACK_BAD_TYPE; return true; }
    int16_t v = rdI16(d);
    if (!uefailsafe::valid(v, g_model.extendedLimits)) { nack = NACK_OUT_OF_RANGE; return true; }
    g_model.failsafeChannels[id - CFG_FS_BASE] = v;
    storageDirty(EE_MODEL);
    nack = 0;
    return true;
  }
  return false;
}

// PAGE_FAILSAFE: one T_I16 row per channel, -lim..+lim; the two special values (HOLD 2000, NO PULSES 2001) are outside
// the row's range on purpose: the app offers them as choices (Protocol.FS_HOLD / FS_NOPULSE).
bool ueCfgFailsafeRow(uint16_t page, uint16_t idx, RowDef& r, char* buf)
{
  if (page != PAGE_FAILSAFE || idx >= ueFsChannels()) return false;
  uint8_t ch = (uint8_t)(idx + 1), i = 0;
  buf[i++] = 'C'; buf[i++] = 'H';
  if (ch >= 10) buf[i++] = (char)('0' + ch / 10);
  buf[i++] = (char)('0' + ch % 10); buf[i] = 0;
  int16_t lim = uefailsafe::limit(g_model.extendedLimits);
  mkField(r, (uint16_t)(CFG_FS_BASE + idx), T_I16, -lim, lim, 1, buf, "", nullptr, 0, IC_CHANNEL);
  return true;
}
