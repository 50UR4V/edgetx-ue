// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (c): telemetry sensor detail (TeSub 3-15) after a sensor's Label / Unit / Precision, and the sensor
// list ops (MSG_LIST_OP on CFG_TELEM_BASE, CAP_SENSOR_OPS).
//
// The hook contract, the ids this area owns (uecfg::areaOf, ue_cfg_route.h) and the pages whose rows it adds are in
// ue_cfg_core.h. Every setter does what EdgeTX's own B&W sensor editor does (gui/128x64/model_telemetry_sensor.cpp):
//   TE_TYPE       type; instance = 0; to Calculated also param, autoOffset, filter = 0 (:86)
//   TE_ID         id 0..0xFFFF; TE_INSTANCE the physical id 0..0x1b in the low 5 bits of instance (:100)
//   TE_FORMULA    formula; param = 0; Cell -> V / 0.01, Dist -> m / 1, Consumption -> mAh / 1 (:126)
//   TE_PARAM1..4  shaped as the menu shapes them (uesensors::param): ratio / blades, offset / multiplier, the Cells / GPS /
//                 Current / Alt sensor pickers (their unit filters), the cell index, Source 1-4 (isSensorAvailable, GVars
//                 when the model has them) (:215, :290, :320)
//   TE_PERSISTENT off -> persistentValue = 0 (:368); TE_LOGS -> logsClose() (:375)
// A write to a row the sensor doesn't show now is NACK_UNKNOWN_FIELD (the PARAM bytes are a union: a stale write would land
// in another field). TE_TYPE, TE_FORMULA and TE_UNIT are structural (writeIsStructural): the rows change with them.
// Allowed while live, as in EdgeTX (no ue3x_sec.h line). List ops (model_telemetry.cpp): ueSensorsListOp below.
#include "ue_cfg_core.h"
#include "ue_sensors.h"

using namespace ultraedge;

static_assert(UNIT_FAHRENHEIT == uesensors::U_FAHRENHEIT && UNIT_RPMS == uesensors::U_RPMS && UNIT_CELLS == uesensors::U_CELLS &&
              UNIT_FIRST_VIRTUAL == uesensors::U_FIRST_VIRTUAL && UNIT_DATETIME == uesensors::U_DATETIME && UNIT_GPS == uesensors::U_GPS,
              "ue_sensors.h units = EdgeTX's TelemetryUnit");
static_assert(UNIT_VOLTS == 1 && UNIT_DIST == 9 && UNIT_MAH == 14, "uesensors::onFormula units");
static_assert(TELEM_FORMULA_MULTIPLY == uesensors::F_MULTIPLY && TELEM_FORMULA_TOTALIZE == uesensors::F_TOTALIZE &&
              TELEM_FORMULA_CELL == uesensors::F_CELL && TELEM_FORMULA_CONSUMPTION == uesensors::F_CONSUMPTION &&
              TELEM_FORMULA_DIST == uesensors::F_DIST && TELEM_FORMULA_LAST == uesensors::F_LAST, "ue_sensors.h formulas");
static_assert(TELEM_CELL_INDEX_LAST == 10, "uesensors::paramRange cell index");
static_assert(uesensors::RATIO_MAX == MIXSRC_MAX_VALUE, "the menu's ratio / offset limit");
static_assert(uesensors::P_GPS_SENSOR == uesensors::P_CELLS_SENSOR + 1 && uesensors::P_CURRENT_SENSOR == uesensors::P_CELLS_SENSOR + 2 &&
              uesensors::P_ALT_SENSOR == uesensors::P_CELLS_SENSOR + 3 && uesensors::P_CELL_INDEX == uesensors::P_ALT_SENSOR + 1, "picker labels");

// Row order after Label / Unit / Precision: EdgeTX's order (SensorFields).
static const uint8_t UE_TE_ROWS[] = { TE_TYPE, TE_ID, TE_INSTANCE, TE_FORMULA, TE_PARAM1, TE_PARAM2, TE_PARAM3, TE_PARAM4,
                                      TE_AUTOOFFSET, TE_ONLYPOS, TE_FILTER, TE_PERSISTENT, TE_LOGS };

#if defined(GVARS)
static const uint8_t UE_TE_GVARS = MAX_GVARS;
#else
static const uint8_t UE_TE_GVARS = 0;
#endif

static uesensors::View ueTeView(const TelemetrySensor& s)
{
  return uesensors::View{ s.type == TELEM_TYPE_CALCULATED, (uint8_t)s.formula, (uint8_t)s.unit };
}

// The row for TeSub `sub` of sensor i (type, range, label, options); r.visible = EdgeTX shows it for this sensor. Get and
// Set use it, so a value always has the type and range its row was described with.
static void ueTeRowDef(uint8_t i, uint8_t sub, RowDef& r, char* buf)
{
  const TelemetrySensor& s = g_model.telemetrySensors[i];
  const uesensors::View v = ueTeView(s);
  uint8_t type = T_BOOL; int32_t mn = 0, mx = 1;
  const char* label = "Logs";
  const char* const* opts = nullptr; uint8_t nopt = 0;
  switch (sub) {
    case TE_TYPE:     type = T_ENUM; opts = STR_VSENSORTYPES; nopt = 2; label = "Type"; break;
    case TE_ID:       type = T_U16; mx = 0xFFFF; label = "ID"; break;
    case TE_INSTANCE: type = T_U16; mx = 0x1B; label = "Instance"; break;
    case TE_FORMULA:  type = T_ENUM; opts = STR_VFORMULAS; mx = TELEM_FORMULA_LAST; nopt = TELEM_FORMULA_LAST + 1; label = "Formula"; break;
    case TE_PARAM1: case TE_PARAM2: case TE_PARAM3: case TE_PARAM4: {
      uint8_t n = (uint8_t)(sub - TE_PARAM1);
      uesensors::Param p = uesensors::param(n, v);
      uesensors::paramRange(p, MAX_TELEMETRY_SENSORS, UE_TE_GVARS ? MAX_TELEMETRY_SENSORS + UE_TE_GVARS : 0, mn, mx);
      type = T_I16;
      switch (p) {
        case uesensors::P_RATIO:          type = T_U16; label = "Ratio"; break;
        case uesensors::P_BLADES:         type = T_U16; label = "Blades"; break;
        case uesensors::P_OFFSET:         label = "Offset"; break;
        case uesensors::P_MULTIPLIER:     type = T_U16; label = "Multiplier"; break;
        case uesensors::P_CELL_INDEX:     type = T_ENUM; opts = STR_VCELLINDEX; nopt = TELEM_CELL_INDEX_LAST + 1; label = "Cell index"; break;
        default: {   // "Source n", or "<Cells|GPS|Current|Alt> sensor" for the pickers (one copy of the words in flash)
          static const char* const PICK[] = { "Cells", "GPS", "Current", "Alt" };
          const char* t = p == uesensors::P_SOURCE ? "Source " : PICK[p - uesensors::P_CELLS_SENSOR];
          char* q = buf; while (*t) *q++ = *t++;
          if (p == uesensors::P_SOURCE) *q++ = (char)('1' + n);
          else { t = " sensor"; while (*t) *q++ = *t++; }
          *q = 0; label = buf; break;
        }
      }
      break;
    }
    case TE_AUTOOFFSET: label = "Auto offset"; break;
    case TE_ONLYPOS:    label = "Only positive"; break;
    case TE_FILTER:     label = "Filter"; break;
    case TE_PERSISTENT: label = "Persistent"; break;
    default: break;   // TE_LOGS
  }
  mkField(r, (uint16_t)(CFG_TELEM_BASE + i * ITEM_STRIDE + sub), type, mn, mx, 1, label, "", opts, nopt, IC_NONE);
  r.visible = uesensors::visible(sub, v);
}

static bool ueTeIds(uint16_t id, uint8_t& i, uint8_t& sub)
{
  uint16_t item = itemOf(id, CFG_TELEM_BASE); sub = subOf(id, CFG_TELEM_BASE);
  i = (uint8_t)item;
  return item < MAX_TELEMETRY_SENSORS && sub >= TE_TYPE && sub <= TE_LOGS;
}

// The stored byte behind a picker / cell-index / source PARAM (its meaning depends on the sensor, uesensors::param).
static int8_t* ueTeParamByte(TelemetrySensor& s, uesensors::Param p, uint8_t n)
{
  switch (p) {
    case uesensors::P_CELLS_SENSOR:   return (int8_t*)&s.cell.source;
    case uesensors::P_CELL_INDEX:     return (int8_t*)&s.cell.index;
    case uesensors::P_GPS_SENSOR:     return (int8_t*)&s.dist.gps;
    case uesensors::P_ALT_SENSOR:     return (int8_t*)&s.dist.alt;
    case uesensors::P_CURRENT_SENSOR: return (int8_t*)&s.consumption.source;
    case uesensors::P_SOURCE:         return &s.calc.sources[n];
    default:                          return nullptr;
  }
}

bool ueCfgSensorsGet(uint16_t id, uint8_t* out, size_t& n)
{
  uint8_t i, sub;
  if (!ueTeIds(id, i, sub)) return false;
  char buf[16]; RowDef r; ueTeRowDef(i, sub, r, buf);
  if (!r.visible) return false;   // not a field of this sensor now: NACK_UNKNOWN_FIELD
  TelemetrySensor& s = g_model.telemetrySensors[i];
  int32_t v = 0;
  switch (sub) {
    case TE_TYPE:       v = s.type; break;
    case TE_ID:         v = s.id; break;
    case TE_INSTANCE:   v = s.instance & 0x1F; break;
    case TE_FORMULA:    v = s.formula; break;
    case TE_AUTOOFFSET: v = s.autoOffset; break;
    case TE_ONLYPOS:    v = s.onlyPositive; break;
    case TE_FILTER:     v = s.filter; break;
    case TE_PERSISTENT: v = s.persistent; break;
    case TE_LOGS:       v = s.logs; break;
    default: {
      uint8_t k = (uint8_t)(sub - TE_PARAM1);
      uesensors::Param p = uesensors::param(k, ueTeView(s));
      if (p == uesensors::P_RATIO || p == uesensors::P_BLADES) v = s.custom.ratio;
      else if (p == uesensors::P_OFFSET || p == uesensors::P_MULTIPLIER) v = s.custom.offset;
      else { int8_t* b = ueTeParamByte(s, p, k); if (!b) return false; v = p == uesensors::P_CELL_INDEX ? (uint8_t)*b : *b; }
      break;
    }
  }
  switch (r.type) {
    case T_BOOL: n = vBool(id, (uint8_t)(v ? 1 : 0), out); break;
    case T_ENUM: n = vEnum(id, (uint8_t)v, out); break;
    case T_I16:  n = vI16(id, (int16_t)v, out); break;
    default:     n = vU16(id, (uint16_t)v, out); break;
  }
  return true;
}

// A source / sensor pick the menu would allow (checkIncDec's filter).
static bool ueTePickOk(uesensors::Param p, int32_t v)
{
  switch (p) {
    case uesensors::P_CELLS_SENSOR:   return isCellsSensor((int)v);
    case uesensors::P_GPS_SENSOR:     return isGPSSensor((int)v);
    case uesensors::P_CURRENT_SENSOR: return isCurrentSensor((int)v);
    case uesensors::P_ALT_SENSOR:     return isAltSensor((int)v);
    case uesensors::P_SOURCE:
      if (!uesensors::sourceShapeOk(v, MAX_TELEMETRY_SENSORS, UE_TE_GVARS)) return false;
#if defined(GVARS)
      if (calcSourceIsGVar((int8_t)v)) return modelGVEnabled();   // the menu offers GVars only then
#endif
      return isSensorAvailable((int)v);
    default: return true;
  }
}

bool ueCfgSensorsSet(uint16_t id, uint8_t type, const uint8_t* d, uint8_t len, uint8_t& nack)
{
  uint8_t i, sub;
  if (!ueTeIds(id, i, sub)) return false;
  char buf[16]; RowDef r; ueTeRowDef(i, sub, r, buf);
  if (!r.visible) return false;
  if (type != r.type || len != ((type == T_BOOL || type == T_ENUM) ? 1 : 2)) { nack = NACK_BAD_TYPE; return true; }
  int32_t v = len == 1 ? (int32_t)d[0] : type == T_I16 ? (int32_t)rdI16(d) : (int32_t)(uint16_t)(d[0] | (d[1] << 8));
  if (v < r.vmin || v > r.vmax) { nack = NACK_OUT_OF_RANGE; return true; }
  TelemetrySensor& s = g_model.telemetrySensors[i];
  nack = 0;
  switch (sub) {
    case TE_TYPE:   // :86
      if (s.type != (uint8_t)v) {
        s.type = (uint8_t)v;
        s.instance = 0;
        if (uesensors::onType(v == TELEM_TYPE_CALCULATED).clearParams) { s.param = 0; s.autoOffset = 0; s.filter = 0; }
      }
      break;
    case TE_ID:       s.id = (uint16_t)v; break;   // :100
    case TE_INSTANCE: s.instance = (uint8_t)((s.instance & ~0x1F) + v); break;   // :108
    case TE_FORMULA:  // :126
      if (s.formula != (uint8_t)v) {
        s.formula = (uint8_t)v;
        s.param = 0;
        uesensors::FormulaUnit u = uesensors::onFormula((uint8_t)v);
        if (u.set) { s.unit = u.unit; s.prec = u.prec; }
      }
      break;
    case TE_AUTOOFFSET: s.autoOffset = v ? 1 : 0; break;
    case TE_ONLYPOS:    s.onlyPositive = v ? 1 : 0; break;
    case TE_FILTER:     s.filter = v ? 1 : 0; break;
    case TE_PERSISTENT: s.persistent = v ? 1 : 0; if (!v) s.persistentValue = 0; break;   // :368
    case TE_LOGS:       if (s.logs != (v ? 1 : 0)) { s.logs = v ? 1 : 0; logsClose(); } break;   // :375
    default: {   // PARAM1..4
      uint8_t k = (uint8_t)(sub - TE_PARAM1);
      uesensors::Param p = uesensors::param(k, ueTeView(s));
      if (p == uesensors::P_RATIO || p == uesensors::P_BLADES) s.custom.ratio = (uint16_t)v;
      else if (p == uesensors::P_OFFSET || p == uesensors::P_MULTIPLIER) s.custom.offset = (int16_t)v;
      else {
        if (!ueTePickOk(p, v)) { nack = NACK_OUT_OF_RANGE; return true; }
        int8_t* b = ueTeParamByte(s, p, k);
        if (!b) return false;
        *b = (int8_t)v;
      }
      break;
    }
  }
  storageDirty(EE_MODEL);
  return true;
}

// Rows after a sensor's Label / Unit / Precision (PAGE_TELEM_BASE + sensor), always answered (hidden when EdgeTX hides
// them) so each keeps its index. A 1.8.1 app draws them by type: enums, numbers and toggles, the PARAM sources as numbers.
bool ueCfgSensorsRow(uint16_t page, uint16_t idx, RowDef& r, char* buf)
{
  if (page < PAGE_TELEM_BASE || page >= PAGE_TELEM_BASE + MAX_TELEMETRY_SENSORS || idx >= sizeof(UE_TE_ROWS)) return false;
  ueTeRowDef((uint8_t)(page - PAGE_TELEM_BASE), UE_TE_ROWS[idx], r, buf);
  return true;
}

// MSG_LIST_OP on the sensor list (model_telemetry.cpp): index = the sensor slot. Returns 0 or the NACK reason.
uint8_t ueSensorsListOp(uint16_t index, uint8_t op, uint16_t arg)
{
  int freeSlot = availableTelemetryIndex();
  uint8_t why = uesensors::opCheck(op, index, arg, MAX_TELEMETRY_SENSORS,
                                   [](uint16_t k) { return g_model.telemetrySensors[k].isAvailable(); }, freeSlot);
  if (why) {
    if (op == LIST_APPEND && freeSlot < 0) allowNewSensors = false;   // "New sensor" on a full list (:209)
    return why;
  }
  switch (op) {
    case LIST_APPEND: {   // "New sensor" (:204): the free slot, named so it is listed (uesensors::newLabel)
      delTelemetryIndex((uint8_t)freeSlot);   // a never-named slot may still hold an abandoned edit
      TelemetrySensor& s = g_model.telemetrySensors[freeSlot];
      s.init(uesensors::newLabel(arg == 1));
      s.type = arg == 1 ? TELEM_TYPE_CALCULATED : TELEM_TYPE_CUSTOM;
      break;
    }
    case LIST_COPY:   // onSensorMenu STR_COPY (:84)
      g_model.telemetrySensors[freeSlot] = g_model.telemetrySensors[index];
      telemetryItems[freeSlot] = telemetryItems[index];
      break;
    case LIST_DELETE: delTelemetryIndex((uint8_t)index); break;   // :79
    default: for (uint8_t k = 0; k < MAX_TELEMETRY_SENSORS; ++k) delTelemetryIndex(k); break;   // LIST_DELETE_ALL (:101)
  }
  storageDirty(EE_MODEL);
  return 0;
}
