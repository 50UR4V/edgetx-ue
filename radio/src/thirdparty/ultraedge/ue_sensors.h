// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (c): telemetry sensor detail — which rows a sensor shows, what its PARAM rows are, and the list-op
// rules.
//
// The rows mirror EdgeTX's B&W sensor editor (gui/128x64/model_telemetry_sensor.cpp: the SUBMENU visibility list at :54
// and the cases at :82 type, :95 id / formula, :215 param1, :290 param2, :320 sources, :360 checkboxes) and its list menu
// (gui/128x64/model_telemetry.cpp: onSensorMenu :75 copy / delete, onDeleteAllSensorsConfirm :101, "New sensor" :204).
// The unit and formula numbers are EdgeTX's TelemetryUnit / TelemetrySensorFormula (ue_cfg_sensors.cpp pins them with
// static_asserts). The app has the same rules (SensorDetail.kt) to name the PARAM values.
//
// Pure functions, host-tested (ue_sensors_test.cpp).
#pragma once
#include <stdint.h>
#include "protocol.h"

namespace uesensors {

// EdgeTX's TelemetryUnit / TelemetrySensorFormula values this file needs (dataconstants.h, myeeprom.h).
enum : uint8_t { U_FAHRENHEIT = 12, U_RPMS = 18, U_FIRST_VIRTUAL = 38, U_CELLS = 38, U_DATETIME = 39, U_GPS = 40 };
enum : uint8_t { F_ADD = 0, F_MULTIPLY = 4, F_TOTALIZE = 5, F_CELL = 6, F_CONSUMPTION = 7, F_DIST = 8, F_LAST = 8 };

// One sensor as the editor sees it.
struct View {
  bool calc;        // type == TELEM_TYPE_CALCULATED
  uint8_t formula;  // calculated only
  uint8_t unit;
};

// TelemetrySensor::isConfigurable / isPrecConfigurable (telemetry_sensors.cpp:817, :832)
inline bool configurable(const View& v) { return v.calc ? v.formula < F_CELL : v.unit < U_FIRST_VIRTUAL; }
inline bool precConfigurable(const View& v)
{
  if (v.unit == U_FAHRENHEIT) return false;
  return configurable(v) || v.unit == U_CELLS;
}

// Is TeSub `sub` a row of this sensor, as the menu shows it (SUBMENU, :54)?
inline bool visible(uint8_t sub, const View& v)
{
  using namespace ultraedge;
  switch (sub) {
    case TE_LABEL: case TE_TYPE: case TE_LOGS: return true;
    case TE_UNIT:      return (v.calc && v.formula == F_DIST) || configurable(v);
    case TE_PREC:      return precConfigurable(v);
    case TE_ID: case TE_INSTANCE: return !v.calc;
    case TE_FORMULA:   return v.calc;
    case TE_PARAM1:    return v.unit < U_FIRST_VIRTUAL;
    case TE_PARAM2:    return !(v.unit == U_GPS || v.unit == U_DATETIME || v.unit == U_CELLS ||
                                (v.calc && (v.formula == F_CONSUMPTION || v.formula == F_TOTALIZE)));
    case TE_PARAM3:
    case TE_PARAM4:    return v.calc && v.formula < F_MULTIPLY;
    case TE_AUTOOFFSET:return v.unit != U_RPMS && configurable(v);
    case TE_ONLYPOS:
    case TE_FILTER:    return configurable(v);
    case TE_PERSISTENT:return v.calc;
    default:           return false;
  }
}

// What a PARAM row is (the menu's case at :215 / :290 / :320, which fall through for the plain sources).
enum Param : uint8_t {
  P_NONE,
  P_RATIO,          // custom.ratio, 0..30000 in 0.1 (0 = "-")
  P_BLADES,         // custom.ratio for an rpm sensor, 1..30000
  P_OFFSET,         // custom.offset, -30000..30000 in the sensor's precision
  P_MULTIPLIER,     // custom.offset for an rpm sensor, 1..30000
  P_CELLS_SENSOR,   // cell.source: 0 none or a sensor + 1 with unit Cells
  P_GPS_SENSOR,     // dist.gps: unit GPS
  P_CURRENT_SENSOR, // consumption.source: unit A
  P_ALT_SENSOR,     // dist.alt: unit m or ft
  P_CELL_INDEX,     // cell.index (STR_VCELLINDEX)
  P_SOURCE,         // calc.sources[n]: 0, +-sensor + 1, +-(GV1 + gvar)
};
// PARAM n (0..3) of this sensor, or P_NONE when the row is hidden.
inline Param param(uint8_t n, const View& v)
{
  if (n > 3 || !visible((uint8_t)(ultraedge::TE_PARAM1 + n), v)) return P_NONE;
  if (n >= 2) return P_SOURCE;
  if (!v.calc) {
    if (v.unit == U_RPMS) return n == 0 ? P_BLADES : P_MULTIPLIER;
    return n == 0 ? P_RATIO : P_OFFSET;
  }
  switch (v.formula) {
    case F_CELL:        return n == 0 ? P_CELLS_SENSOR : P_CELL_INDEX;
    case F_DIST:        return n == 0 ? P_GPS_SENSOR : P_ALT_SENSOR;
    case F_CONSUMPTION: return n == 0 ? P_CURRENT_SENSOR : P_NONE;   // PARAM2 hidden (visible() already said so)
    default:            return P_SOURCE;
  }
}

constexpr int32_t RATIO_MAX = 30000;   // MIXSRC_MAX_VALUE, the menu's limit for ratio / offset / blades / multiplier
inline void paramRange(Param p, uint8_t maxSensors, int32_t gvarSourceMax, int32_t& mn, int32_t& mx)
{
  switch (p) {
    case P_RATIO:      mn = 0; mx = RATIO_MAX; break;
    case P_BLADES:
    case P_MULTIPLIER: mn = 1; mx = RATIO_MAX; break;
    case P_OFFSET:     mn = -RATIO_MAX; mx = RATIO_MAX; break;
    case P_CELL_INDEX: mn = 0; mx = 10; break;   // TELEM_CELL_INDEX_LOWEST .. TELEM_CELL_INDEX_DELTA
    case P_SOURCE:     mx = gvarSourceMax > maxSensors ? gvarSourceMax : maxSensors; mn = -mx; break;
    case P_NONE:       mn = 0; mx = 0; break;
    default:           mn = 0; mx = maxSensors; break;   // the sensor pickers
  }
}

// A calculated sensor's source value is one EdgeTX can hold: 0, +-sensor (1..maxSensors) or, with GVars, +-(gv1 + gvar)
// for gvar < maxGvars (gv1 = maxSensors + 1, TELEM_CALC_SRC_GV1). Whether the sensor exists is the firmware's check.
inline bool sourceShapeOk(int32_t v, uint8_t maxSensors, uint8_t maxGvars)
{
  int32_t a = v < 0 ? -v : v;
  return a <= maxSensors || (maxGvars > 0 && a >= maxSensors + 1 && a <= maxSensors + maxGvars);
}

// What the menu resets when the type changes (:86): instance = 0; to Calculated also param, autoOffset and filter.
struct TypeReset { bool clearParams; };
inline TypeReset onType(bool toCalc) { return TypeReset{ toCalc }; }

// What the menu sets when the formula changes (:126): param = 0, and the unit / precision for Cell, Dist, Consumption.
struct FormulaUnit { bool set; uint8_t unit; uint8_t prec; };
inline FormulaUnit onFormula(uint8_t formula)
{
  switch (formula) {
    case F_CELL:        return { true, 1 /*UNIT_VOLTS*/, 2 };
    case F_DIST:        return { true, 9 /*UNIT_DIST (m)*/, 0 };
    case F_CONSUMPTION: return { true, 14 /*UNIT_MAH*/, 0 };
    default:            return { false, 0, 0 };
  }
}

// MSG_LIST_OP on the sensor list (CFG_TELEM_BASE). `used(i)` = slot i holds a sensor (isAvailable); `freeSlot` =
// availableTelemetryIndex() (-1 = full). Returns 0 (do it) or the NACK reason.
template <class Used>
uint8_t opCheck(uint8_t op, uint16_t index, uint16_t arg, uint8_t maxSensors, Used used, int freeSlot)
{
  using namespace ultraedge;
  switch (op) {
    case LIST_APPEND:     if (arg > 1) return NACK_OUT_OF_RANGE;               // 0 custom, 1 calculated
                          return freeSlot < 0 ? (uint8_t)NACK_OUT_OF_RANGE : (uint8_t)0;
    case LIST_COPY:       if (index >= maxSensors || !used(index)) return NACK_OUT_OF_RANGE;
                          return freeSlot < 0 ? (uint8_t)NACK_OUT_OF_RANGE : (uint8_t)0;
    case LIST_DELETE:     return index >= maxSensors ? (uint8_t)NACK_OUT_OF_RANGE : (uint8_t)0;   // EdgeTX clears any slot
    case LIST_DELETE_ALL: return 0;
    default:              return NACK_BAD_TYPE;                                  // no insert: slots are fixed
  }
}

// The label a new sensor gets, so it is listed (EdgeTX lists a slot once its label is set; its "New sensor" opens the
// editor on the free slot and the pilot names it). Custom: TelemetrySensor::init(id 0) = "0000", EdgeTX's name for an
// unknown id; calculated: "Calc".
inline const char* newLabel(bool calc) { return calc ? "Calc" : "0000"; }

}  // namespace uesensors
