// UltraEdge 3.x port: model access layer for the companion overlay (thirdparty/ultraedge/companion_emit.cpp).
// Included by ue3x_compat.h, which is force-included ahead of that one file (radio/src/CMakeLists.txt).
//
// NAMING NOTE (2026-11-21): "2.12" in this file is a misnomer kept so the comments match the history. The numbering
// frozen here is that of the overlay's own EdgeTX base, 90bbce17: EdgeTX main of 2026-08-30 (the 3.0 line), not the
// 2.12 release. Read "2.12" below as "the overlay's base". See (see the UltraEdge 3.x notes)
// The overlay is written against EdgeTX 2.12: fixed arrays in g_model (mixData[], expoData[], curves[], logicalSw[],
// customFn[], gvars[], flightModeData[], inputNames[]) and packed integer source / switch codes. EdgeTX main keeps
// those lists in the model arena (model_arena.h) and uses SourceRef / SwitchRef / ValueOrSource (sourceref.h).
//
// WIRE RULE: the phone app speaks the 2.12 numbering. Every source or switch the overlay sends or receives is a
// 2.12 MixSources / SwitchSources value, and weight / offset / curve fields are the 2.12 11-bit SourceNumVal. This
// file is the only place that converts. The numbering is FROZEN here (a copy of the 2.12 enums, with the 2.12 build
// conditions), so a source EdgeTX main adds later cannot renumber what the app sees.
//
// Provenance of the conversions: EdgeTX's own bridge functions sourceRefToMixSrc / mixSrcToSourceRef /
// switchRefToSwSrc / swSrcToSwitchRef, removed upstream in 2dca784518 (radio/src/mixer.cpp of its parent), and
// testSrc / testSw in radio/src/tests/gtests.h. The LS operand map is upstream's r_logicSw / w_logicSw, the SF
// parameter map is functions.cpp, the limit GVar code is 2.12's GV_VALUE_FROM_INDEX (gvars.h).
#pragma once
#if defined(__cplusplus)
#include "edgetx.h"
#include "model_arena.h"
#include "mixes.h"
#include "expos.h"
#include "customfn.h"
#include "logicalsw.h"
#include "curves.h"
#include "gvars.h"

// ---- 2.12 MixSources, frozen ---------------------------------------------------------------------------------------
// Copy of `enum MixSources` of EdgeTX 2.12 (base 90bbce17), same order, same build conditions. EdgeTX main has since
// added MIXSRC_G_FORCE (IMU radios, e.g. TX16S), MIXSRC_VGR/VFL (voice sensor) and MIXSRC_TX_BAT_CURRENT/POWER: on
// those builds main's MIXSRC_* values are NOT the wire values, so the overlay must use these constants.
enum Ue3xWireSrc : int {
  UE3X_WSRC_NONE = 0,
  UE3X_WSRC_FIRST_INPUT = 1,
  UE3X_WSRC_LAST_INPUT = UE3X_WSRC_FIRST_INPUT + MAX_INPUTS - 1,
#if defined(LUA_INPUTS)
  UE3X_WSRC_FIRST_LUA,
  UE3X_WSRC_LAST_LUA = UE3X_WSRC_FIRST_LUA + (MAX_SCRIPTS * MAX_SCRIPT_OUTPUTS) - 1,
#endif
  UE3X_WSRC_FIRST_STICK,
  UE3X_WSRC_LAST_STICK = UE3X_WSRC_FIRST_STICK + MAX_STICKS - 1,
  UE3X_WSRC_FIRST_POT,
  UE3X_WSRC_LAST_POT = UE3X_WSRC_FIRST_POT + MAX_POTS - 1,
#if defined(IMU)
  UE3X_WSRC_TILT_X,
  UE3X_WSRC_TILT_Y,
#endif
#if defined(PCBHORUS)
  UE3X_WSRC_FIRST_SPACEMOUSE,
  UE3X_WSRC_LAST_SPACEMOUSE = UE3X_WSRC_FIRST_SPACEMOUSE + 5,
#endif
  UE3X_WSRC_MIN,
  UE3X_WSRC_MAX,
#if defined(LUMINOSITY_SENSOR)
  UE3X_WSRC_LIGHT,
#endif
  UE3X_WSRC_FIRST_HELI,
  UE3X_WSRC_LAST_HELI = UE3X_WSRC_FIRST_HELI + 2,
  UE3X_WSRC_FIRST_TRIM,
  UE3X_WSRC_LAST_TRIM = UE3X_WSRC_FIRST_TRIM + MAX_TRIMS - 1,
  UE3X_WSRC_FIRST_SWITCH,
  UE3X_WSRC_LAST_SWITCH = UE3X_WSRC_FIRST_SWITCH + MAX_SWITCHES - 1,
#if defined(FUNCTION_SWITCHES)
  UE3X_WSRC_FIRST_CUSTOMSWITCH_GROUP,
  UE3X_WSRC_LAST_CUSTOMSWITCH_GROUP = UE3X_WSRC_FIRST_CUSTOMSWITCH_GROUP + NUM_FUNCTIONS_GROUPS - 1,
#endif
  UE3X_WSRC_FIRST_LOGICAL_SWITCH,
  UE3X_WSRC_LAST_LOGICAL_SWITCH = UE3X_WSRC_FIRST_LOGICAL_SWITCH + MAX_LOGICAL_SWITCHES - 1,
  UE3X_WSRC_FIRST_TRAINER,
  UE3X_WSRC_LAST_TRAINER = UE3X_WSRC_FIRST_TRAINER + MAX_TRAINER_CHANNELS - 1,
  UE3X_WSRC_FIRST_CH,
  UE3X_WSRC_LAST_CH = UE3X_WSRC_FIRST_CH + MAX_OUTPUT_CHANNELS - 1,
  UE3X_WSRC_FIRST_GVAR,
  UE3X_WSRC_LAST_GVAR = UE3X_WSRC_FIRST_GVAR + MAX_GVARS - 1,
  UE3X_WSRC_TX_VOLTAGE,
  UE3X_WSRC_TX_TIME,
  UE3X_WSRC_TX_GPS,
  UE3X_WSRC_FIRST_TIMER,
  UE3X_WSRC_LAST_TIMER = UE3X_WSRC_FIRST_TIMER + MAX_TIMERS - 1,
  UE3X_WSRC_FIRST_TELEM,
  UE3X_WSRC_LAST_TELEM = UE3X_WSRC_FIRST_TELEM + 3 * MAX_TELEMETRY_SENSORS - 1,
  UE3X_WSRC_LAST = UE3X_WSRC_LAST_GVAR,   // 2.12: #define MIXSRC_LAST MIXSRC_LAST_GVAR
};

// Where main has added nothing, the copy must equal main's enum (checks the copy on those radios).
#if !defined(IMU) && !defined(VOICE_CONTROL_SENSOR) && !defined(MODULE_BATTERY_SENSOR)
static_assert((int)UE3X_WSRC_FIRST_STICK == (int)MIXSRC_FIRST_STICK && (int)UE3X_WSRC_MAX == (int)MIXSRC_MAX &&
              (int)UE3X_WSRC_FIRST_TRIM == (int)MIXSRC_FIRST_TRIM && (int)UE3X_WSRC_FIRST_CH == (int)MIXSRC_FIRST_CH &&
              (int)UE3X_WSRC_FIRST_GVAR == (int)MIXSRC_FIRST_GVAR && (int)UE3X_WSRC_TX_GPS == (int)MIXSRC_TX_GPS &&
              (int)UE3X_WSRC_LAST_TELEM == (int)MIXSRC_LAST_TELEM, "ue3x: 2.12 MixSources copy differs from main");
#endif
#if defined(IMU) && !defined(VOICE_CONTROL_SENSOR) && !defined(MODULE_BATTERY_SENSOR)
// main's MIXSRC_G_FORCE sits after TILT_Y: everything behind it is one higher than on the wire
static_assert((int)UE3X_WSRC_TILT_Y == (int)MIXSRC_TILT_Y && (int)UE3X_WSRC_MAX + 1 == (int)MIXSRC_MAX &&
              (int)UE3X_WSRC_LAST_TELEM + 1 == (int)MIXSRC_LAST_TELEM, "ue3x: 2.12 MixSources copy differs from main");
#endif

// ---- 2.12 SwitchSources, frozen -------------------------------------------------------------------------------------
// `enum SwitchSources` is the same text in 2.12 and in main. The copy is still the one the conversions use; the
// assert below covers the SWSRC_* constants the overlay itself still names (range checks, CAPS anchors).
enum Ue3xWireSw : int {
  UE3X_WSW_NONE = 0,
  UE3X_WSW_FIRST_SWITCH,
  UE3X_WSW_LAST_SWITCH = UE3X_WSW_FIRST_SWITCH + (MAX_SWITCHES * 3) - 1,
  UE3X_WSW_FIRST_MULTIPOS_SWITCH,
  UE3X_WSW_LAST_MULTIPOS_SWITCH = UE3X_WSW_FIRST_MULTIPOS_SWITCH + MAX_XPOTS_POSITIONS - 1,
  UE3X_WSW_FIRST_TRIM,
  UE3X_WSW_LAST_TRIM = UE3X_WSW_FIRST_TRIM + 2 * MAX_TRIMS - 1,
  UE3X_WSW_FIRST_LOGICAL_SWITCH,
  UE3X_WSW_LAST_LOGICAL_SWITCH = UE3X_WSW_FIRST_LOGICAL_SWITCH + MAX_LOGICAL_SWITCHES - 1,
  UE3X_WSW_ON,
  UE3X_WSW_ONE,
  UE3X_WSW_FIRST_FLIGHT_MODE,
  UE3X_WSW_LAST_FLIGHT_MODE = UE3X_WSW_FIRST_FLIGHT_MODE + MAX_FLIGHT_MODES - 1,
  UE3X_WSW_TELEMETRY_STREAMING,
  UE3X_WSW_FIRST_SENSOR,
  UE3X_WSW_LAST_SENSOR = UE3X_WSW_FIRST_SENSOR + MAX_TELEMETRY_SENSORS - 1,
  UE3X_WSW_RADIO_ACTIVITY,
  UE3X_WSW_TRAINER_CONNECTED,
#if defined(DEBUG_LATENCY)
  UE3X_WSW_LATENCY_TOGGLE,
#endif
  UE3X_WSW_COUNT,
};
static_assert((int)UE3X_WSW_FIRST_MULTIPOS_SWITCH == (int)SWSRC_FIRST_MULTIPOS_SWITCH &&
              (int)UE3X_WSW_FIRST_TRIM == (int)SWSRC_FIRST_TRIM &&
              (int)UE3X_WSW_FIRST_LOGICAL_SWITCH == (int)SWSRC_FIRST_LOGICAL_SWITCH &&
              (int)UE3X_WSW_ON == (int)SWSRC_ON && (int)UE3X_WSW_TRAINER_CONNECTED == (int)SWSRC_TRAINER_CONNECTED &&
              (int)UE3X_WSW_COUNT == (int)SWSRC_COUNT,
              "ue3x: main renumbered SwitchSources; the overlay's SWSRC_* uses must move to UE3X_WSW_*");

// ---- source: wire <-> SourceRef -------------------------------------------------------------------------------------
struct Ue3xRange { int first; int count; uint8_t type; };

constexpr Ue3xRange ue3xSrcRanges[] = {
  { UE3X_WSRC_FIRST_INPUT, MAX_INPUTS, SOURCE_TYPE_INPUT },
#if defined(LUA_INPUTS)
  { UE3X_WSRC_FIRST_LUA, MAX_SCRIPTS * MAX_SCRIPT_OUTPUTS, SOURCE_TYPE_LUA },
#endif
  { UE3X_WSRC_FIRST_STICK, MAX_STICKS, SOURCE_TYPE_STICK },
  { UE3X_WSRC_FIRST_POT, MAX_POTS, SOURCE_TYPE_POT },
#if defined(IMU)
  { UE3X_WSRC_TILT_X, 2, SOURCE_TYPE_IMU },                 // index 2 (G force) is main-only: no wire number
#endif
#if defined(PCBHORUS)
  { UE3X_WSRC_FIRST_SPACEMOUSE, 6, SOURCE_TYPE_SPACEMOUSE },
#endif
  { UE3X_WSRC_MIN, 1, SOURCE_TYPE_MIN },
  { UE3X_WSRC_MAX, 1, SOURCE_TYPE_MAX },
#if defined(LUMINOSITY_SENSOR)
  { UE3X_WSRC_LIGHT, 1, SOURCE_TYPE_LIGHT },
#endif
  { UE3X_WSRC_FIRST_HELI, 3, SOURCE_TYPE_HELI },
  { UE3X_WSRC_FIRST_TRIM, MAX_TRIMS, SOURCE_TYPE_TRIM },
  { UE3X_WSRC_FIRST_SWITCH, MAX_SWITCHES, SOURCE_TYPE_SWITCH },
#if defined(FUNCTION_SWITCHES)
  { UE3X_WSRC_FIRST_CUSTOMSWITCH_GROUP, NUM_FUNCTIONS_GROUPS, SOURCE_TYPE_CUSTOM_SWITCH_GROUP },
#endif
  { UE3X_WSRC_FIRST_LOGICAL_SWITCH, MAX_LOGICAL_SWITCHES, SOURCE_TYPE_LOGICAL_SWITCH },
  { UE3X_WSRC_FIRST_TRAINER, MAX_TRAINER_CHANNELS, SOURCE_TYPE_TRAINER },
  { UE3X_WSRC_FIRST_CH, MAX_OUTPUT_CHANNELS, SOURCE_TYPE_CHANNEL },
  { UE3X_WSRC_FIRST_GVAR, MAX_GVARS, SOURCE_TYPE_GVAR },
  { UE3X_WSRC_TX_VOLTAGE, 1, SOURCE_TYPE_TX_VOLTAGE },
  { UE3X_WSRC_TX_TIME, 1, SOURCE_TYPE_TX_TIME },
  { UE3X_WSRC_TX_GPS, 1, SOURCE_TYPE_TX_GPS },
  { UE3X_WSRC_FIRST_TIMER, MAX_TIMERS, SOURCE_TYPE_TIMER },
  { UE3X_WSRC_FIRST_TELEM, 3 * MAX_TELEMETRY_SENSORS, SOURCE_TYPE_TELEMETRY },
};

// Wire (2.12 MixSources, negative = inverted) -> SourceRef. A number outside the 2.12 table gives "none".
constexpr SourceRef ue3xSrcFromWire(int w)
{
  const uint8_t flags = (w < 0) ? SOURCE_FLAG_INVERTED : SOURCE_FLAG_NONE;
  const int a = (w < 0) ? -w : w;
  for (const auto& r : ue3xSrcRanges) {
    if (a >= r.first && a < r.first + r.count)
      return SourceRef_(r.type, (uint16_t)(a - r.first), flags);
  }
  return SourceRef_(SOURCE_TYPE_NONE, 0);
}

// SourceRef -> wire. LOSSY: a source 2.12 has no number for is sent as 0 ("none"): G force (IMU index 2), voice
// sources, TX battery current / power, a light sensor on a build without one, and any index past the 2.12 range.
constexpr int ue3xSrcToWire(const SourceRef& ref)
{
  for (const auto& r : ue3xSrcRanges) {
    if (r.type == ref.type && (int)ref.index < r.count) {
      const int w = r.first + (int)ref.index;
      return (ref.flags & SOURCE_FLAG_INVERTED) ? -w : w;
    }
  }
  return UE3X_WSRC_NONE;
}

// ---- switch: wire <-> SwitchRef -------------------------------------------------------------------------------------
constexpr Ue3xRange ue3xSwRanges[] = {
  { UE3X_WSW_FIRST_SWITCH, MAX_SWITCHES * 3, SWITCH_TYPE_SWITCH },
  { UE3X_WSW_FIRST_MULTIPOS_SWITCH, MAX_XPOTS_POSITIONS, SWITCH_TYPE_MULTIPOS },
  { UE3X_WSW_FIRST_TRIM, 2 * MAX_TRIMS, SWITCH_TYPE_TRIM },
  { UE3X_WSW_FIRST_LOGICAL_SWITCH, MAX_LOGICAL_SWITCHES, SWITCH_TYPE_LOGICAL },
  { UE3X_WSW_ON, 1, SWITCH_TYPE_ON },
  { UE3X_WSW_ONE, 1, SWITCH_TYPE_ONE },
  { UE3X_WSW_FIRST_FLIGHT_MODE, MAX_FLIGHT_MODES, SWITCH_TYPE_FLIGHT_MODE },
  { UE3X_WSW_TELEMETRY_STREAMING, 1, SWITCH_TYPE_TELEMETRY },
  { UE3X_WSW_FIRST_SENSOR, MAX_TELEMETRY_SENSORS, SWITCH_TYPE_SENSOR },
  { UE3X_WSW_RADIO_ACTIVITY, 1, SWITCH_TYPE_RADIO_ACTIVITY },
  { UE3X_WSW_TRAINER_CONNECTED, 1, SWITCH_TYPE_TRAINER },
};

// Wire (2.12 SwitchSources, negative = inverted, so -SWSRC_ON is OFF) -> SwitchRef.
constexpr SwitchRef ue3xSwFromWire(int w)
{
  const uint8_t flags = (w < 0) ? SWITCH_FLAG_INVERTED : SWITCH_FLAG_NONE;
  const int a = (w < 0) ? -w : w;
  for (const auto& r : ue3xSwRanges) {
    if (a >= r.first && a < r.first + r.count)
      return SwitchRef_(r.type, (uint16_t)(a - r.first), flags);
  }
  return SwitchRef_(SWITCH_TYPE_NONE, 0);
}

// SwitchRef -> wire. Every SwitchRefType has a 2.12 number; only an index past the 2.12 range is sent as 0.
constexpr int ue3xSwToWire(const SwitchRef& ref)
{
  for (const auto& r : ue3xSwRanges) {
    if (r.type == ref.type && (int)ref.index < r.count) {
      const int w = r.first + (int)ref.index;
      return (ref.flags & SWITCH_FLAG_INVERTED) ? -w : w;
    }
  }
  return UE3X_WSW_NONE;
}

// Compile-time proof: every wire number in the 2.12 tables survives wire -> ref -> wire, both signs.
constexpr bool ue3xSrcRoundTrips()
{
  for (int w = -UE3X_WSRC_LAST_TELEM; w <= UE3X_WSRC_LAST_TELEM; w++)
    if (ue3xSrcToWire(ue3xSrcFromWire(w)) != w) return false;
  return true;
}
constexpr bool ue3xSwRoundTrips()
{
  for (int w = -(UE3X_WSW_COUNT - 1); w <= UE3X_WSW_COUNT - 1; w++) {
#if defined(DEBUG_LATENCY)
    if (w == UE3X_WSW_LATENCY_TOGGLE || w == -UE3X_WSW_LATENCY_TOGGLE) continue;
#endif
    if (ue3xSwToWire(ue3xSwFromWire(w)) != w) return false;
  }
  return true;
}
static_assert(ue3xSrcRoundTrips(), "ue3x: source wire numbering does not round-trip");
static_assert(ue3xSwRoundTrips(), "ue3x: switch wire numbering does not round-trip");
static_assert(ue3xSrcFromWire(UE3X_WSRC_FIRST_STICK + 2).type == SOURCE_TYPE_STICK &&
              ue3xSrcFromWire(UE3X_WSRC_FIRST_STICK + 2).index == 2 &&
              ue3xSrcFromWire(-UE3X_WSRC_FIRST_CH).flags == SOURCE_FLAG_INVERTED &&
              ue3xSrcFromWire(UE3X_WSRC_MAX).type == SOURCE_TYPE_MAX &&
              ue3xSrcFromWire(UE3X_WSRC_LAST_TELEM + 1).type == SOURCE_TYPE_NONE &&
              ue3xSwFromWire(-UE3X_WSW_ON).type == SWITCH_TYPE_ON &&
              ue3xSwFromWire(-UE3X_WSW_ON).flags == SWITCH_FLAG_INVERTED &&
              ue3xSwFromWire(UE3X_WSW_FIRST_LOGICAL_SWITCH + 4).index == 4, "ue3x: wire conversion anchors");

// ---- weight / offset: ValueOrSource <-> 2.12 SourceNumVal (11-bit raw) ----------------------------------------------
// 2.12: value:10 (signed) + isSource:1; with isSource the value is a MixSources number (negative = inverted).
// LOSSY: a number outside -512..511 is clamped, a source whose wire number is 0 or past +-511 is sent as the number 0.
inline uint16_t ue3xVosToRaw(const ValueOrSource& v)
{
  if (v.isSource) {
    int w = ue3xSrcToWire(v.toSourceRef());
    if (w == 0 || w > 511 || w < -512) return makeSourceNumVal(0, false);
    return makeSourceNumVal((int16_t)w, true);
  }
  int n = v.value;
  if (n > 511) n = 511;
  if (n < -512) n = -512;
  return makeSourceNumVal((int16_t)n, false);
}

inline ValueOrSource ue3xVosFromRaw(uint16_t raw)
{
  SourceNumVal s; s.rawValue = raw;
  ValueOrSource v = {};
  if (s.isSource) v.setSource(ue3xSrcFromWire(s.value));
  else v.setNumeric(s.value);
  return v;
}

// Curve reference value. 2.12 kept it in the same 11-bit field, but read a custom curve / function index from the
// low 10 bits whatever the source bit said (curves.cpp applyCurve); only diff and expo can be a source.
inline uint16_t ue3xCurveValToRaw(const CurveRef& c)
{
  if (c.value.isSource && (c.type == CURVE_REF_DIFF || c.type == CURVE_REF_EXPO)) return ue3xVosToRaw(c.value);
  ValueOrSource n = {}; n.setNumeric(c.value.value);
  return ue3xVosToRaw(n);
}

inline void ue3xCurveValFromRaw(CurveRef& c, uint16_t raw)
{
  SourceNumVal s; s.rawValue = raw;
  if (s.isSource && (c.type == CURVE_REF_DIFF || c.type == CURVE_REF_EXPO)) c.value = ue3xVosFromRaw(raw);
  else c.value.setNumeric(s.value);
}

// ---- output limits (min / max / subtrim) ----------------------------------------------------------------------------
// The stored number means the same as in 2.12 (0.1 % units, min / max relative to -100 % / +100 %). 2.12 could link a
// limit to a GVar only, coded in the same 11-bit field: GV_VALUE_FROM_INDEX(idx) = idx < 0 ? 1024 + idx : -1024 + idx,
// with idx = n for GVn+1 and -(n + 1) for its negative. LOSSY: any other source (main only) is sent as the number 0.
inline int ue3xLimitToLegacy(const ValueOrSource& v)
{
  if (!v.isSource) return v.value;
  SourceRef r = v.toSourceRef();
  if (r.type != SOURCE_TYPE_GVAR || r.index >= MAX_GVARS) return 0;
  return r.isInverted() ? 1024 - ((int)r.index + 1) : -1024 + (int)r.index;
}

// ---- logical switch operands ----------------------------------------------------------------------------------------
// v1 / v2 are a source, a switch or a number depending on the function family (yaml r_logicSw / w_logicSw):
//   BOOL, STICKY: v1 switch, v2 switch    EDGE: v1 switch, v2 number    COMP: v1 source, v2 source
//   TIMER: v1 number, v2 number           OFS, DIFF (default): v1 source, v2 number
enum Ue3xLsKind : uint8_t { UE3X_LS_NUMBER, UE3X_LS_SOURCE, UE3X_LS_SWITCH };

inline Ue3xLsKind ue3xLsKind(uint8_t func, bool second)
{
  switch (lswFamily(func)) {
    case LS_FAMILY_BOOL:
    case LS_FAMILY_STICKY: return UE3X_LS_SWITCH;
    case LS_FAMILY_EDGE:   return second ? UE3X_LS_NUMBER : UE3X_LS_SWITCH;
    case LS_FAMILY_COMP:   return UE3X_LS_SOURCE;
    case LS_FAMILY_TIMER:  return UE3X_LS_NUMBER;
    default:               return second ? UE3X_LS_NUMBER : UE3X_LS_SOURCE;
  }
}

inline int16_t ue3xLsValToWire(const LogicalSwitchData* s, bool second)
{
  LSValue v; memcpy(&v, second ? (const void*)&s->v2 : (const void*)&s->v1, sizeof(v));   // packed struct: copy out
  switch (ue3xLsKind(s->func, second)) {
    case UE3X_LS_SOURCE: return (int16_t)ue3xSrcToWire(v.source);
    case UE3X_LS_SWITCH: return (int16_t)ue3xSwToWire(v.swtch);
    default:             return (int16_t)v.value;
  }
}

inline void ue3xLsValFromWire(LogicalSwitchData* s, bool second, int16_t w)
{
  LSValue v; v.value = 0;
  switch (ue3xLsKind(s->func, second)) {
    case UE3X_LS_SOURCE: v.source = ue3xSrcFromWire(w); break;
    case UE3X_LS_SWITCH: v.swtch = ue3xSwFromWire(w); break;
    default:             v.value = w; break;
  }
  memcpy(second ? (void*)&s->v2 : (void*)&s->v1, &v, sizeof(v));
}

// ---- special function parameter (2.12: int16 all.val) ---------------------------------------------------------------
// A source for Play Value, Volume, Backlight and for Adjust GVar in its two source modes (functions.cpp); a number
// for everything else.
inline bool ue3xSfValIsSource(const CustomFunctionData* c)
{
  uint8_t f = CFN_FUNC(c);
  if (f == FUNC_PLAY_VALUE || f == FUNC_VOLUME || f == FUNC_BACKLIGHT) return true;
#if defined(GVARS)
  if (f == FUNC_ADJUST_GVAR)
    return CFN_GVAR_MODE(c) == FUNC_ADJUST_GVAR_SOURCE || CFN_GVAR_MODE(c) == FUNC_ADJUST_GVAR_SOURCERAW;
#endif
  return false;
}

inline int16_t ue3xSfValToWire(const CustomFunctionData* c)
{
  return ue3xSfValIsSource(c) ? (int16_t)ue3xSrcToWire(c->all.val.source) : (int16_t)c->all.val.value;
}

inline void ue3xSfValFromWire(CustomFunctionData* c, int16_t w)
{
  c->all.val.value = 0;
  if (ue3xSfValIsSource(c)) c->all.val.source = ue3xSrcFromWire(w);
  else c->all.val.value = w;
}

// ---- arena access ---------------------------------------------------------------------------------------------------
// 2.12 arrays always had MAX_* slots, an unused one read as zeros. The arena holds only what the model uses and
// mixAddress / expoAddress / curveHeaderAddress / flightModeAddress / gvarDataAddress do not check the index.
//   read  (ue3xXxx):  the element, or a zeroed stand-in past the end, so the app reads what 2.12 sent for a free slot
//   write (ue3xXxxW): the element, grown on demand where EdgeTX's menus grow it (logical switches, special
//                     functions, curves), else nullptr: the caller answers NACK_OUT_OF_RANGE (list full / no such line)
// Growing or trimming a section moves the sections behind it (and, on F4, can move the whole arena), so it is done
// with the mixer locked; never keep a pointer across another ue3x*W / insert / delete / trim call.
void mixerTaskLock();
void mixerTaskUnlock();

template <class T> inline T* ue3xZeroed()
{
  static T z;
  memset((void*)&z, 0, sizeof(T));
  return &z;
}

inline MixData* ue3xMix(uint8_t i)
{ return i < g_modelArena.sectionCount(ARENA_MIXES) ? mixAddress(i) : ue3xZeroed<MixData>(); }
inline MixData* ue3xMixW(uint8_t i)
{ return i < g_modelArena.sectionCount(ARENA_MIXES) ? mixAddress(i) : nullptr; }

inline ExpoData* ue3xExpo(uint8_t i)
{ return i < g_modelArena.sectionCount(ARENA_EXPOS) ? expoAddress(i) : ue3xZeroed<ExpoData>(); }
inline ExpoData* ue3xExpoW(uint8_t i)
{ return i < g_modelArena.sectionCount(ARENA_EXPOS) ? expoAddress(i) : nullptr; }

inline GVarData* ue3xGvar(uint8_t i)
{ return i < getGVarCount() ? gvarDataAddress(i) : ue3xZeroed<GVarData>(); }
inline GVarData* ue3xGvarW(uint8_t i)
{ return i < getGVarCount() ? gvarDataAddress(i) : nullptr; }

inline FlightModeData* ue3xFm(uint8_t i)
{ return i < getFlightModeCount() ? flightModeAddress(i) : ue3xZeroed<FlightModeData>(); }
inline FlightModeData* ue3xFmW(uint8_t i)
{ return i < getFlightModeCount() ? flightModeAddress(i) : nullptr; }

// A GVar's value in a flight mode (2.12: flightModeData[fm].gvars[gv]); nullptr when the model has no such cell.
inline gvar_t* ue3xFmGvarW(uint8_t fm, uint8_t gv)
{
  if (fm >= getFlightModeCount() || gv >= getGVarCount()) return nullptr;
  if ((uint32_t)fm * getGVarCount() + gv >= g_modelArena.sectionCount(ARENA_GVAR_VALUES)) return nullptr;
  return &GVAR_VALUE(gv, fm);
}
inline gvar_t ue3xFmGvar(uint8_t fm, uint8_t gv)
{ gvar_t* p = ue3xFmGvarW(fm, gv); return p ? *p : 0; }

// Input name (2.12: g_model.inputNames[in], blank when unset). Never nullptr.
inline const char* ue3xInputName(uint8_t in)
{
  static const char blank[LEN_INPUT_NAME] = {};
  const char* n = in < MAX_INPUTS ? inputName(in) : nullptr;
  return n ? n : blank;
}

// Logical switches / special functions: lswAddress / customFnAddress / globalFnAddress already give a stand-in when
// reading past the end, but a write to that stand-in is lost. These grow the section first, as EdgeTX's menus do.
inline LogicalSwitchData* ue3xLswW(uint8_t i)
{
  if (i < getLswCount()) return lswAddress(i);
  mixerTaskLock();
  LogicalSwitchData* p = lswAllocAt(i);
  mixerTaskUnlock();
  return p;
}
inline void ue3xLswClear(uint8_t i)   // 2.12: memclear of the slot; here the freed tail is given back too
{
  mixerTaskLock();
  if (i < getLswCount()) memset((void*)lswAddress(i), 0, sizeof(LogicalSwitchData));
  lswTrimTrailing();
  mixerTaskUnlock();
}

inline CustomFunctionData* ue3xCustomFnW(uint8_t i)
{
  if (i < getCustomFnCount()) return customFnAddress(i);
  mixerTaskLock();
  CustomFunctionData* p = customFnAllocAt(i);
  mixerTaskUnlock();
  return p;
}
inline void ue3xCustomFnClear(uint8_t i)
{
  mixerTaskLock();
  if (i < getCustomFnCount()) memset((void*)customFnAddress(i), 0, sizeof(CustomFunctionData));
  customFnTrimTrailing();
  mixerTaskUnlock();
}

// Model or radio (global) special functions as one indexable list: fns[i] looks the element up again every time,
// so nothing goes stale when the YAML parser or an alloc moves the arena. For ueFnApply, which holds the mixer
// lock itself: ue3xFnAlloc / ue3xFnTrim therefore do NOT lock.
struct Ue3xFnList {
  bool model;
  CustomFunctionData& operator[](uint8_t i) const { return *(model ? customFnAddress(i) : globalFnAddress(i)); }
};
inline bool ue3xFnAlloc(bool model, uint8_t i)
{ return (model ? customFnAllocAt(i) : globalFnAllocAt(i)) != nullptr; }
inline void ue3xFnTrim(bool model)
{ if (model) customFnTrimTrailing(); else globalFnTrimTrailing(); }

// ue3x-sec (security review S-03): true if the numbers a special function carries name something that exists. The
// mixer task uses them as list positions on every pass, and the app sets them (a typed write, or the YAML of
// SF_SET / GF_SET): a function that fails this is refused, with the entry put back as it was.
inline bool ue3xFnParamsValid(const CustomFunctionData* c)
{
  const unsigned param = c->all.param;          // channel / timer / GVar number
  const int32_t val = CFN_PARAM(c);
  switch (CFN_FUNC(c)) {
#if defined(OVERRIDE_CHANNEL_FUNCTION)
    case FUNC_OVERRIDE_CHANNEL: return param < MAX_OUTPUT_CHANNELS;
#endif
    case FUNC_SET_TIMER:        return param < TIMERS;
#if defined(GVARS)
    case FUNC_ADJUST_GVAR:
      if (param >= MAX_GVARS) return false;
      if (CFN_GVAR_MODE(c) == FUNC_ADJUST_GVAR_GVAR) return val >= 0 && val < MAX_GVARS;   // "copy from GVar n"
      if (CFN_GVAR_MODE(c) == FUNC_ADJUST_GVAR_SOURCE) return sourceRefValid(CFN_PARAM_SRC(c));
      return true;
#endif
#if defined(DANGEROUS_MODULE_FUNCTIONS)
    case FUNC_RANGECHECK: case FUNC_BIND: return val >= 0 && val < NUM_MODULES;
#endif
    case FUNC_SET_FAILSAFE:     return val >= 0 && val < NUM_MODULES;
    case FUNC_RESET:            return val >= 0 && val < FUNC_RESET_PARAMS_COUNT;
    case FUNC_PLAY_SOUND:       return val >= 0 && val < AU_SPECIAL_SOUND_LAST - AU_SPECIAL_SOUND_FIRST;
    case FUNC_VOLUME: case FUNC_BACKLIGHT: case FUNC_PLAY_VALUE:
      return sourceRefValid(CFN_PARAM_SRC(c));
    default: return true;
  }
}

// Curves. A curve past the model's last one reads as 2.12's unused curve: standard type, 5 points, all 0.
inline CurveHeader* ue3xCurve(uint8_t i)
{ return i < getCurveCount() ? curveHeaderAddress(i) : ue3xZeroed<CurveHeader>(); }
inline uint8_t ue3xCurvePoints(uint8_t i)
{ return i < getCurveCount() ? getCurvePoints(i) : 5; }
inline int8_t ue3xCurvePointY(uint8_t i, uint8_t pt)
{ return (i < getCurveCount() && pt < getCurvePoints(i)) ? curveAddress(i)[pt] : 0; }
// For a write: the header, with the curve (and those before it) created first as EdgeTX's curve menu does.
inline CurveHeader* ue3xCurveW(uint8_t i)
{
  if (i < getCurveCount()) return curveHeaderAddress(i);
  mixerTaskLock();
  bool ok = curveAllocAt(i);
  mixerTaskUnlock();
  return ok ? curveHeaderAddress(i) : nullptr;
}

// ---- list edits -----------------------------------------------------------------------------------------------------
// EdgeTX's insertMix / insertExpo return nothing and do nothing when the arena is full: tell by the line count.
inline bool ue3xInsertMix(uint8_t at, uint8_t ch)
{
  uint8_t n0 = getMixCount();
  insertMix(at, ch);
  return getMixCount() != n0;
}
inline bool ue3xInsertExpo(uint8_t at, uint8_t input)   // EdgeTX's own new-input defaults (expos.cpp insertExpo)
{
  uint8_t n0 = getExpoCount();
  insertExpo(at, input);
  return getExpoCount() != n0;
}
// The overlay's own "add a line to this input" defaults (2.12 overlay: first stick, 100 %, pos+neg, no curve type).
void mixerTaskStop();
void mixerTaskStart();
inline bool ue3xInsertExpoPlain(uint8_t at, uint8_t input)
{
  if (!ue3xInsertExpo(at, input)) return false;
  mixerTaskStop();
  ExpoData* e = expoAddress(at);
  e->srcRaw = SourceRef_(SOURCE_TYPE_STICK, 0);
  e->curve.type = 0;
  e->weight.setNumeric(100);
  e->mode = 3;
  e->chn = input;
  mixerTaskStart();
  return true;
}

// ---- flight modes as the 2.12 array, for ue_trims.h LiveValues::take / putBack --------------------------------------
// Those templates read fms[fm].trim[t].value and fms[fm].gvars[g]. GVar values now live in their own arena section
// (a fm x gvar matrix), so give them one small view per flight mode. Build it, use it, drop it: the pointers do not
// survive an arena change.
struct Ue3xFmView { trim_t* trim; gvar_t* gvars; };
struct Ue3xFmViews {
  Ue3xFmView v[MAX_FLIGHT_MODES];
  Ue3xFmViews()
  {
    static trim_t noTrim[MAX_TRIMS];
    static gvar_t noGvars[MAX_GVARS];
    memset((void*)noTrim, 0, sizeof(noTrim));
    memset((void*)noGvars, 0, sizeof(noGvars));
    const bool fullRows = getGVarCount() >= MAX_GVARS &&
        g_modelArena.sectionCount(ARENA_GVAR_VALUES) >= (uint32_t)getFlightModeCount() * getGVarCount();
    for (uint8_t fm = 0; fm < MAX_FLIGHT_MODES; fm++) {
      const bool have = fm < getFlightModeCount();
      v[fm].trim = have ? flightModeAddress(fm)->trim : noTrim;
      v[fm].gvars = (have && fullRows) ? &GVAR_VALUE(0, fm) : noGvars;
    }
  }
  Ue3xFmView* p() { return v; }
};

#endif  // __cplusplus
