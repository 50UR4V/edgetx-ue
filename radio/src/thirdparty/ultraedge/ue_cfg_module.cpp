// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (b): RF module detail (ModSub 4-13 on CFG_MOD_BASE); rows after the RF page's own (incl. the failsafe link).
//
// The hook contract, the ids this area owns (uecfg::areaOf, ue_cfg_route.h) and the pages whose rows it adds are in
// ue_cfg_core.h. Every setter does what EdgeTX's own B&W menu does (gui/128x64/model_setup.cpp; COMPANION-GAPS-PLAN.md §1):
//   MOD_PROTO     MULTI protocol (multi.rfProtocol): subtype 0 + resetMultiProtocolsOptions (:1695). Config / Scanner are
//                 refused (isMultiProtocolSelectable). The app names the values (the list does not fit one describe).
//   MOD_SUBTYPE   subType: XJT D16/D8/LR12 (isRfProtocolAvailable), R9M region, DSM2, SBUS / PPM telemetry -> channels from
//                 1 with the default count, R9M power 0, pulsesModuleSettingsUpdate (:1520-1575); MULTI subtype ->
//                 resetMultiProtocolsOptions (:1725).
//   MOD_RXNUM     g_model.header.modelId[m] 0..getMaxRxNum, mirrored into modelHeaders; CRSF re-sends its model id (:2040).
//   MOD_POWER     R9M (non-ACCESS) pxx.power; FCC / EU-LBT / Lite tables; the channel range clamped as the menu (:2305).
//   MOD_OPTION    MULTI option value, shaped per protocol (:2222); MOD_LOWPOWER multi.lowPowerMode (:2350);
//   MOD_AUTOBIND  multi.autoBindMode, or for DSM2 the servo rate (optionValue bit 1) (:2363).
//   MOD_PPM_*     ppm.frameLength / delay / pulsePol (:1994), in microseconds like the model trainer page.
// Every write here is refused while the model may be live (ue3xsec::cfgRefusedWhileLive covers every ModSub, before this
// hook). MOD_PROTO, MOD_SUBTYPE and MOD_POWER are structural (writeIsStructural): rows or other values change with them.
// Not here: ACCESS (R-ACCESS-APP), CRSF/ELRS options (the ELRS Lua tool), SBUS refresh rate / inversion, MULTI disable
// telemetry / channel map and DSM clone (no ids yet; ModSub 14-15 are spare).
#include "ue_cfg_core.h"
#include "ue_module.h"

using namespace ultraedge;

static_assert(R9M_FCC_POWER_MAX == 3 && R9M_LBT_POWER_MAX == 3 && R9M_LITE_LBT_POWER_MAX == 2, "uemodule::power() maxima");
static_assert(PPM_PROTO_TLM_SPORT == 2 && SBUS_PROTO_TLM_SPORT == 1 && DSM2_PROTO_DSMX == 2, "subtype option counts");

static const char* const OPTS_MOD_PPMPOL[] = { "Negative", "Positive" };   // as the model trainer page
#if defined(MULTIMODULE)
static const char* const OPTS_MOD_SERVO[] = { "22ms", "11ms" };           // DSM2_OPTION_SERVOFREQ_NAMES
#endif

// Row order after the failsafe link (idx 0, batch a): EdgeTX's order within the module's section.
static const uint8_t UE_MOD_ROWS[] = { MOD_PROTO, MOD_SUBTYPE, MOD_RXNUM, MOD_PPM_FRAME, MOD_PPM_DELAY, MOD_PPM_POL,
                                       MOD_POWER, MOD_LOWPOWER, MOD_OPTION, MOD_AUTOBIND };

static uemodule::ModView ueModView(uint8_t m)
{
  uemodule::ModView v{};
  v.xjt = isModuleXJT(m);
  v.r9m = isModuleR9MNonAccess(m);
  v.dsm2 = isModuleDSM2(m);
  v.sbus = isModuleSBUS(m);
  v.ppm = isModulePPM(m);
  v.rxNum = isModuleRxNumAvailable(m);
#if defined(MULTIMODULE)
  v.multi = isModuleMultimodule(m);
  v.multiKnown = MULTIMODULE_PROTOCOL_KNOWN(m);
  v.multiHasSubtype = v.multi && MULTIMODULE_HAS_SUBTYPE(m);
  v.rxMulti = v.multi && IS_RX_MULTI(m);
  v.optionTitle = v.multi && MULTIMODULE_HASOPTIONS(m) && getMultiOptionTitle(m) != nullptr;
#endif
  return v;
}

#if defined(MULTIMODULE)
static uemodule::OptShape ueMultiOpt(uint8_t m)
{
  const char* t = getMultiOptionTitle(m);
  uemodule::OptTitle title = !t ? uemodule::TITLE_NONE
                           : t == STR_MULTI_RFPOWER   ? uemodule::TITLE_RFPOWER
                           : t == STR_MULTI_TELEMETRY ? uemodule::TITLE_TELEMETRY
                           : t == STR_MULTI_WBUS      ? uemodule::TITLE_WBUS : uemodule::TITLE_OTHER;
  uint8_t proto = g_model.moduleData[m].multi.rfProtocol;
  int8_t mn, mx;
  getMultiOptionValues(proto, mn, mx);
  return uemodule::optShape(title, proto == MODULE_SUBTYPE_MULTI_FS_AFHDS2A, proto == MODULE_SUBTYPE_MULTI_DSM2, mn, mx);
}
#endif

// The row for ModSub `sub` of module m (type, range, options, label); r.visible = EdgeTX shows it for this module.
// Get and Set use the same definition, so a value always has the type and range its row was described with.
// (One mkField call at the end: each case only sets what differs, which keeps this small in flash.)
static void ueModRowDef(uint8_t m, uint8_t sub, RowDef& r)
{
  const ModuleData& md = g_model.moduleData[m];
  const uemodule::ModView v = ueModView(m);
  uint8_t type = T_ENUM; int32_t mn = 0, mx = 1, st = 1;
  const char* label = "Protocol"; const char* unit = "";
  const char* const* opts = nullptr; uint8_t nopt = 0;
  bool shown = uemodule::visible(sub, v);
  switch (sub) {
    case MOD_PROTO:
      type = T_U16;
#if defined(MULTIMODULE)
      mx = MODULE_SUBTYPE_MULTI_LAST;
#endif
      break;
    case MOD_SUBTYPE:
      mx = 2;
      if (v.xjt)       { opts = STR_XJT_ACCST_RF_PROTOCOLS; }
      else if (v.r9m)  { opts = STR_R9M_REGION; mx = MODULE_SUBTYPE_R9M_LAST; label = "Region"; }
      else if (v.dsm2) { opts = STR_DSM_PROTOCOLS; }
      else if (v.sbus) { opts = STR_SBUS_PROTOCOLS; mx = 1; label = "Telemetry"; }
      else if (v.ppm)  { opts = STR_PPM_PROTOCOLS; label = "Telemetry"; }
#if defined(MULTIMODULE)
      else if (v.multi) {
        const mm_protocol_definition* pd = getMultiProtocolDefinition(md.multi.rfProtocol);
        mx = getMaxMultiSubtype(m);
        if (mx > 15) mx = 15;   // subType is 4 bits
        label = "Subtype";
        if (pd && pd->subTypeString && mx <= pd->maxSubtype) opts = pd->subTypeString;
        else type = T_U16;
      }
#endif
      if (opts) nopt = (uint8_t)(mx + 1);
      break;
    case MOD_RXNUM:     type = T_U16; mx = getMaxRxNum(m); label = "Receiver No."; break;
    case MOD_PPM_FRAME: type = T_U16; mn = uemodule::PPM_FRAME_MIN; mx = uemodule::PPM_FRAME_MAX; st = uemodule::PPM_FRAME_STEP; label = "PPM frame"; unit = "us"; break;
    case MOD_PPM_DELAY: type = T_U16; mn = uemodule::PPM_DELAY_MIN; mx = uemodule::PPM_DELAY_MAX; st = uemodule::PPM_DELAY_STEP; label = "PPM delay"; unit = "us"; break;
    case MOD_PPM_POL:   opts = OPTS_MOD_PPMPOL; nopt = 2; label = "Polarity"; break;
    case MOD_POWER: {
      uemodule::Power p = uemodule::power(isModuleR9M_FCC_VARIANT(m), isModuleR9MLiteNonPro(m));
      opts = p.table == uemodule::PWR_FCC ? STR_R9M_FCC_POWER_VALUES
           : p.table == uemodule::PWR_LBT ? STR_R9M_LBT_POWER_VALUES
           : p.table == uemodule::PWR_LITE_LBT ? STR_R9M_LITE_LBT_POWER_VALUES : STR_R9M_LITE_FCC_POWER_VALUES;
      mx = p.max; nopt = (uint8_t)(p.max + 1); label = "RF power";
      shown = shown && p.max > 0;   // R9M Lite FCC has one fixed power: EdgeTX shows it read-only, the app hides it
      break;
    }
    case MOD_LOWPOWER:  type = T_BOOL; label = v.rxMulti ? "LNA disable" : "Low power"; break;
    case MOD_OPTION:
      type = T_I16; mx = 0; label = "Option";
#if defined(MULTIMODULE)
      if (v.optionTitle) {
        uemodule::OptShape s = ueMultiOpt(m);
        label = getMultiOptionTitle(m); mn = s.vmin; mx = s.vmax;
        switch (s.kind) {
          case uemodule::OPT_POWER:    type = T_ENUM; opts = STR_MULTI_POWER; break;
          case uemodule::OPT_BAYANG:   type = T_ENUM; mn = 0; opts = STR_MULTI_BAYANG_OPTIONS; break;
          case uemodule::OPT_WBUS:     type = T_ENUM; opts = STR_MULTI_WBUS_MODE; break;
          case uemodule::OPT_AFHDS_HZ: st = 5; unit = "Hz"; break;
          case uemodule::OPT_DSM_BIT0:
          case uemodule::OPT_BOOL:     type = T_BOOL; break;
          default: break;
        }
        if (opts) nopt = (uint8_t)(mx + 1);
      }
#endif
      break;
    case MOD_AUTOBIND:
      type = T_BOOL; label = "Autobind";
#if defined(MULTIMODULE)
      if (md.multi.rfProtocol == MODULE_SUBTYPE_MULTI_DSM2) { type = T_ENUM; opts = OPTS_MOD_SERVO; nopt = 2; label = "Servo rate"; }
#endif
      break;
    default: shown = false; break;
  }
  (void)md;
  mkField(r, (uint16_t)(CFG_MOD_BASE | (m << 4) | sub), type, mn, mx, st, label, unit, opts, nopt, IC_NONE);
  r.visible = shown;
}

static bool ueModIds(uint16_t id, uint8_t& m, uint8_t& sub)
{
  m = (uint8_t)((id - CFG_MOD_BASE) >> 4); sub = (uint8_t)(id & 0x0F);
  return m < NUM_MODULES && sub >= MOD_PROTO && sub <= MOD_PPM_POL;
}

bool ueCfgModuleGet(uint16_t id, uint8_t* out, size_t& n)
{
  uint8_t m, sub;
  if (!ueModIds(id, m, sub)) return false;
  RowDef r; ueModRowDef(m, sub, r);
  if (!r.visible) return false;   // not a field of this module now: NACK_UNKNOWN_FIELD
  const ModuleData& md = g_model.moduleData[m];
  int32_t v = 0;
  switch (sub) {
#if defined(MULTIMODULE)
    case MOD_PROTO:     v = md.multi.rfProtocol; break;
    case MOD_OPTION:    v = uemodule::optShow(ueMultiOpt(m), md.multi.optionValue); break;
    case MOD_LOWPOWER:  v = md.multi.lowPowerMode; break;
    case MOD_AUTOBIND:  v = md.multi.rfProtocol == MODULE_SUBTYPE_MULTI_DSM2 ? uemodule::servoRateShow(md.multi.optionValue)
                                                                             : md.multi.autoBindMode; break;
#endif
    case MOD_SUBTYPE:   v = md.subType; break;
    case MOD_RXNUM:     v = g_model.header.modelId[m]; break;
    case MOD_PPM_FRAME: v = uemodule::ppmFrameUs(md.ppm.frameLength); break;
    case MOD_PPM_DELAY: v = uemodule::ppmDelayUs(md.ppm.delay); break;
    case MOD_PPM_POL:   v = md.ppm.pulsePol; break;
    case MOD_POWER:     v = md.pxx.power; break;
    default: return false;
  }
  switch (r.type) {
    case T_BOOL: n = vBool(id, (uint8_t)(v ? 1 : 0), out); break;
    case T_ENUM: n = vEnum(id, (uint8_t)v, out); break;
    case T_I16:  n = vI16(id, (int16_t)v, out); break;
    default:     n = vU16(id, (uint16_t)v, out); break;
  }
  return true;
}

// The value of a write of the row's own type, or false (NACK_BAD_TYPE).
static bool ueModValue(const RowDef& r, uint8_t type, const uint8_t* d, uint8_t len, int32_t& v)
{
  if (type != r.type) return false;
  if (type == T_BOOL || type == T_ENUM) { if (len != 1) return false; v = d[0]; return true; }
  if (len != 2) return false;
  v = type == T_I16 ? (int32_t)rdI16(d) : (int32_t)(uint16_t)(d[0] | (d[1] << 8));
  return true;
}

bool ueCfgModuleSet(uint16_t id, uint8_t type, const uint8_t* d, uint8_t len, uint8_t& nack)
{
  uint8_t m, sub;
  if (!ueModIds(id, m, sub)) return false;
  RowDef r; ueModRowDef(m, sub, r);
  if (!r.visible) return false;
  int32_t v;
  if (!ueModValue(r, type, d, len, v)) { nack = NACK_BAD_TYPE; return true; }
  if (v < r.vmin || v > r.vmax || (r.vstep > 1 && (v - r.vmin) % r.vstep)) { nack = NACK_OUT_OF_RANGE; return true; }
  ModuleData& md = g_model.moduleData[m];
  nack = 0;
  switch (sub) {
#if defined(MULTIMODULE)
    case MOD_PROTO:   // model_setup.cpp:1695
      if (!isMultiProtocolSelectable(v)) { nack = NACK_OUT_OF_RANGE; return true; }
      if (md.multi.rfProtocol != (uint8_t)v) {
        md.multi.rfProtocol = (uint8_t)v;
        md.subType = 0;
        resetMultiProtocolsOptions(m);
      }
      break;
    case MOD_OPTION: {   // :2222
      int8_t o;
      if (!uemodule::optStore(ueMultiOpt(m), (int16_t)v, md.multi.optionValue, o)) { nack = NACK_OUT_OF_RANGE; return true; }
      md.multi.optionValue = o;
      break;
    }
    case MOD_LOWPOWER: md.multi.lowPowerMode = v ? 1 : 0; break;   // :2350
    case MOD_AUTOBIND:   // :2363
      if (md.multi.rfProtocol == MODULE_SUBTYPE_MULTI_DSM2) md.multi.optionValue = uemodule::servoRateStore(md.multi.optionValue, (uint8_t)v);
      else md.multi.autoBindMode = v ? 1 : 0;
      break;
#endif
    case MOD_SUBTYPE:
#if defined(MULTIMODULE)
      if (isModuleMultimodule(m)) {   // :1725
        if (md.subType != (uint8_t)v) { md.subType = (uint8_t)v; resetMultiProtocolsOptions(m); }
        break;
      }
#endif
      if (isModuleXJT(m) && !isRfProtocolAvailable((int)v)) { nack = NACK_OUT_OF_RANGE; return true; }   // :1521
      if (md.subType == (uint8_t)v) break;
      md.subType = (uint8_t)v;   // :1520-1575, the common tail of a subtype change
      if (isModuleR9MNonAccess(m)) md.pxx.power = 0;
      md.channelsStart = 0;
      md.channelsCount = defaultModuleChannels_M8(m);
      pulsesModuleSettingsUpdate(m);
      break;
    case MOD_RXNUM:   // :2040
      g_model.header.modelId[m] = (uint8_t)v;
#if !defined(STORAGE_MODELSLIST)
      modelHeaders[g_eeGeneral.currModel].modelId[m] = (uint8_t)v;
#endif
#if defined(CROSSFIRE)
      if (isModuleCrossfire(m)) moduleState[m].counter = CRSF_FRAME_MODELID;
#endif
      break;
    case MOD_PPM_FRAME: { int8_t f = 0; uemodule::ppmFrameOf((uint16_t)v, f); md.ppm.frameLength = f; break; }   // :2007
    case MOD_PPM_DELAY: { int8_t f = 0; uemodule::ppmDelayOf((uint16_t)v, f); md.ppm.delay = f; break; }
    case MOD_PPM_POL:   md.ppm.pulsePol = v ? 1 : 0; break;
    case MOD_POWER:   // :2305
      if (md.pxx.power != (uint8_t)v) {
        md.pxx.power = (uint8_t)v;
        uint8_t start = md.channelsStart; int8_t count = md.channelsCount;
        uemodule::powerChannels(isModuleR9M_FCC_VARIANT(m), maxModuleChannels_M8(m), start, count);
        md.channelsStart = start; md.channelsCount = count;
      }
      break;
    default: return false;
  }
  storageDirty(EE_MODEL);
  return true;
}

// Rows after the RF page's own (PAGE_MOD_BASE + module). Row 0 is batch (a)'s: the link to the failsafe values
// (PAGE_FAILSAFE), shown while this module's failsafe is Custom (EdgeTX's "Set" next to the mode, model_setup.cpp). It
// is always answered (hidden otherwise) so the rows after it keep their index. MOD_FAILSAFE is structural, so the app
// re-describes the page when the mode changes. A 1.8.1 app drops LINK rows inside a section (ModelSetupPages.row()).
// Rows 1-10 (batch b): UE_MOD_ROWS, always answered, visible as EdgeTX shows them for the module's type and protocol.
bool ueCfgModuleRow(uint16_t page, uint16_t idx, RowDef& r, char* buf)
{
  (void)buf;
  uint8_t m = (uint8_t)(page - PAGE_MOD_BASE);
  if (m >= NUM_MODULES) return false;
  if (idx == 0) {   // (a)
    mkLink(r, (uint16_t)(CFG_FS_LINK_BASE + m), PAGE_FAILSAFE, "Failsafe values", IC_NONE);
    r.visible = g_model.moduleData[m].failsafeMode == FAILSAFE_CUSTOM;
    return true;
  }
  if (idx > sizeof(UE_MOD_ROWS)) return false;
  ueModRowDef(m, UE_MOD_ROWS[idx - 1], r);
  return true;
}
