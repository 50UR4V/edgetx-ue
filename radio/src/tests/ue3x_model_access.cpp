// UltraEdge 3.x port: tests of the companion overlay's model access layer (thirdparty/ultraedge/compat/ue3x_model_access.h).
// The firmware gate only compiles the overlay; these run its helpers: the 2.12 wire numbering against the tests'
// own legacy converters (testSrc / testSw), the field conversions, and the arena paths (stand-in reads, grow on
// write, trim on delete, insert refused when the arena is full).

#include "gtests.h"
#include "../thirdparty/ultraedge/compat/ue3x_model_access.h"
#include "storage/yaml/yaml_tree_walker.h"
#include "storage/yaml/yaml_parser.h"
#include "storage/yaml/yaml_datastructs.h"
#include "storage/sdcard_yaml.h"
#include "simulib.h"
#include "location.h"
#include <sys/stat.h>

// An empty model. MODEL_RESET() empties the arena but not the cached mix / input line counts.
static void ue3xTestModelReset()
{
  MODEL_RESET();
  updateMixCount();
  updateExpoCount();
}

// main's MixSources value -> the 2.12 (wire) value; 0 where 2.12 has no number for it
static int mainSrcToWire(int m)
{
  int a = m < 0 ? -m : m;
  int shift = 0;
#if defined(IMU)
  if (a == MIXSRC_G_FORCE) return 0;
  if (a > MIXSRC_G_FORCE) shift++;
#endif
#if defined(VOICE_CONTROL_SENSOR)
  if (a >= MIXSRC_VGR && a <= MIXSRC_LAST_VOICE) return 0;
  if (a > MIXSRC_LAST_VOICE) shift += 2;
#endif
#if defined(MODULE_BATTERY_SENSOR)
  if (a == MIXSRC_TX_BAT_CURRENT || a == MIXSRC_TX_BAT_POWER) return 0;
  if (a > MIXSRC_TX_BAT_POWER) shift += 2;
#endif
  a -= shift;
  return m < 0 ? -a : a;
}

TEST(Ue3xAccess, sourceWireNumberingMatchesLegacy)
{
  // every legacy source of this build, both signs, against the tests' independent legacy -> SourceRef converter
  for (int m = -MIXSRC_LAST_TELEM; m <= MIXSRC_LAST_TELEM; m++) {
    SourceRef ref = testSrc(m);
    int wire = mainSrcToWire(m);
    EXPECT_EQ(ue3xSrcToWire(ref), wire) << "legacy source " << m;
    if (wire != 0) {
      EXPECT_TRUE(ue3xSrcFromWire(wire) == ref) << "wire source " << wire;
    }
  }
  EXPECT_TRUE(ue3xSrcFromWire(0).isNone());
  EXPECT_TRUE(ue3xSrcFromWire(UE3X_WSRC_LAST_TELEM + 1).isNone());
  EXPECT_TRUE(ue3xSrcFromWire(32767).isNone());
  // 2.12 anchors the app is told about (CAPS)
  EXPECT_EQ(UE3X_WSRC_FIRST_INPUT, 1);
  EXPECT_EQ(ue3xSrcToWire(SourceRef_(SOURCE_TYPE_MAX, 0)), (int)UE3X_WSRC_MAX);
  EXPECT_EQ(ue3xSrcToWire(SourceRef_(SOURCE_TYPE_MIN, 0)), (int)UE3X_WSRC_MAX - 1);
  EXPECT_EQ(ue3xSrcToWire(SourceRef_(SOURCE_TYPE_GVAR, MAX_GVARS)), 0);   // past the 2.12 range
}

TEST(Ue3xAccess, switchWireNumberingMatchesLegacy)
{
  for (int s = -(SWSRC_COUNT - 1); s <= SWSRC_COUNT - 1; s++) {
#if defined(DEBUG_LATENCY)
    if (s == SWSRC_LATENCY_TOGGLE || s == -SWSRC_LATENCY_TOGGLE) continue;
#endif
    SwitchRef ref = testSw(s);
    EXPECT_EQ(ue3xSwToWire(ref), s) << "legacy switch " << s;
    EXPECT_TRUE(ue3xSwFromWire(s) == ref) << "wire switch " << s;
  }
  EXPECT_TRUE(ue3xSwFromWire(0).isNone());
  EXPECT_TRUE(ue3xSwFromWire(SWSRC_COUNT + 5).isNone());
  SwitchRef off = ue3xSwFromWire(SWSRC_OFF);
  EXPECT_EQ(off.type, SWITCH_TYPE_ON);
  EXPECT_TRUE(off.isInverted());
}

TEST(Ue3xAccess, weightAndOffset)
{
  ValueOrSource v = {};
  v.setNumeric(100);
  EXPECT_EQ(sourceNumValToLuaInt(ue3xVosToRaw(v)), 100);
  v.setNumeric(-37);
  EXPECT_EQ(sourceNumValToLuaInt(ue3xVosToRaw(v)), -37);
  EXPECT_TRUE(ue3xVosFromRaw(ue3xVosToRaw(v)) == v);
  v.setNumeric(500);
  EXPECT_EQ(sourceNumValToLuaInt(ue3xVosToRaw(v)), 500);
  EXPECT_TRUE(ue3xVosFromRaw(luaIntToSourceNumval(-500)) == testVal(-500));

  // linked to GV3: 2.12 lua-int = the source number + 1024
  v.setSource(SourceRef_(SOURCE_TYPE_GVAR, 2));
  EXPECT_EQ(sourceNumValToLuaInt(ue3xVosToRaw(v)), 1024 + UE3X_WSRC_FIRST_GVAR + 2);
  ValueOrSource back = ue3xVosFromRaw(ue3xVosToRaw(v));
  EXPECT_TRUE(back.isSource);
  EXPECT_TRUE(back.toSourceRef() == SourceRef_(SOURCE_TYPE_GVAR, 2));

  // inverted source: the negative number - 1024
  v.setSource(SourceRef_(SOURCE_TYPE_STICK, 1, SOURCE_FLAG_INVERTED));
  EXPECT_EQ(sourceNumValToLuaInt(ue3xVosToRaw(v)), -(UE3X_WSRC_FIRST_STICK + 1) - 1024);
  back = ue3xVosFromRaw(ue3xVosToRaw(v));
  EXPECT_TRUE(back.toSourceRef() == SourceRef_(SOURCE_TYPE_STICK, 1, SOURCE_FLAG_INVERTED));

  // no 2.12 number / past the 10-bit field: the number 0, never a wrong source
  v.setSource(SourceRef_(SOURCE_TYPE_TX_BATTERY, 0));
  EXPECT_EQ(sourceNumValToLuaInt(ue3xVosToRaw(v)), 0);
  v.setNumeric(2000);
  EXPECT_EQ(sourceNumValToLuaInt(ue3xVosToRaw(v)), 511);
}

TEST(Ue3xAccess, curveValue)
{
  CurveRef c = {};
  c.type = CURVE_REF_CUSTOM;
  c.value.setNumeric(-1);                       // custom curve 1, inverted
  EXPECT_EQ(ue3xCurveValToRaw(c), 1023);        // what 2.12 held: 10-bit -1, source bit clear
  c.value.setNumeric(3);
  EXPECT_EQ(ue3xCurveValToRaw(c), 3);

  // the app writes an int16; the overlay masks it to 11 bits. -1 -> 0x7FF: a curve index all the same
  ue3xCurveValFromRaw(c, (uint16_t)(int16_t)-1 & 0x7FF);
  EXPECT_FALSE(c.value.isSource);
  EXPECT_EQ(c.value.value, -1);
  ue3xCurveValFromRaw(c, 5);
  EXPECT_EQ(c.value.value, 5);

  c.type = CURVE_REF_EXPO;
  c.value.setNumeric(40);
  EXPECT_EQ(ue3xCurveValToRaw(c), 40);
  c.value.setSource(SourceRef_(SOURCE_TYPE_GVAR, 0));
  SourceNumVal s; s.rawValue = ue3xCurveValToRaw(c);
  EXPECT_TRUE(s.isSource);
  EXPECT_EQ(s.value, (int)UE3X_WSRC_FIRST_GVAR);
  ue3xCurveValFromRaw(c, s.rawValue);
  EXPECT_TRUE(c.value.toSourceRef() == SourceRef_(SOURCE_TYPE_GVAR, 0));
}

TEST(Ue3xAccess, outputLimits)
{
  ValueOrSource v = {};
  v.setNumeric(-250);
  EXPECT_EQ(ue3xLimitToLegacy(v), -250);
  v.setSource(SourceRef_(SOURCE_TYPE_GVAR, 0));
  EXPECT_EQ(ue3xLimitToLegacy(v), -1024);       // 2.12 GV_VALUE_FROM_INDEX(0)
  v.setSource(SourceRef_(SOURCE_TYPE_GVAR, 2));
  EXPECT_EQ(ue3xLimitToLegacy(v), -1022);
  v.setSource(SourceRef_(SOURCE_TYPE_GVAR, 0, SOURCE_FLAG_INVERTED));
  EXPECT_EQ(ue3xLimitToLegacy(v), 1023);        // 2.12 GV_VALUE_FROM_INDEX(-1)
  v.setSource(SourceRef_(SOURCE_TYPE_STICK, 0));
  EXPECT_EQ(ue3xLimitToLegacy(v), 0);
}

TEST(Ue3xAccess, logicalSwitchOperands)
{
  LogicalSwitchData ls = {};
  ls.func = LS_FUNC_VPOS;                       // source, number
  ue3xLsValFromWire(&ls, false, UE3X_WSRC_FIRST_STICK + 2);
  ue3xLsValFromWire(&ls, true, -50);
  EXPECT_TRUE(SourceRef(ls.v1.source) == SourceRef_(SOURCE_TYPE_STICK, 2));
  EXPECT_EQ(ls.v2.value, -50);
  EXPECT_EQ(ue3xLsValToWire(&ls, false), UE3X_WSRC_FIRST_STICK + 2);
  EXPECT_EQ(ue3xLsValToWire(&ls, true), -50);

  ls = {}; ls.func = LS_FUNC_AND;               // switch, switch
  ue3xLsValFromWire(&ls, false, SWSRC_FIRST_LOGICAL_SWITCH + 3);
  ue3xLsValFromWire(&ls, true, -SWSRC_FIRST_SWITCH);
  EXPECT_TRUE(SwitchRef(ls.v1.swtch) == SwitchRef_(SWITCH_TYPE_LOGICAL, 3));
  EXPECT_TRUE(SwitchRef(ls.v2.swtch) == SwitchRef_(SWITCH_TYPE_SWITCH, 0, SWITCH_FLAG_INVERTED));
  EXPECT_EQ(ue3xLsValToWire(&ls, false), SWSRC_FIRST_LOGICAL_SWITCH + 3);
  EXPECT_EQ(ue3xLsValToWire(&ls, true), -SWSRC_FIRST_SWITCH);

  ls = {}; ls.func = LS_FUNC_GREATER;           // source, source
  ue3xLsValFromWire(&ls, true, UE3X_WSRC_FIRST_CH + 7);
  EXPECT_TRUE(SourceRef(ls.v2.source) == SourceRef_(SOURCE_TYPE_CHANNEL, 7));
  EXPECT_EQ(ue3xLsValToWire(&ls, true), UE3X_WSRC_FIRST_CH + 7);

  ls = {}; ls.func = LS_FUNC_EDGE;              // switch, number
  ue3xLsValFromWire(&ls, false, SWSRC_FIRST_SWITCH + 1);
  ue3xLsValFromWire(&ls, true, -129);
  EXPECT_TRUE(SwitchRef(ls.v1.swtch) == SwitchRef_(SWITCH_TYPE_SWITCH, 1));
  EXPECT_EQ(ls.v2.value, -129);
  EXPECT_EQ(ue3xLsValToWire(&ls, true), -129);

  ls = {}; ls.func = LS_FUNC_TIMER;             // number, number
  ue3xLsValFromWire(&ls, false, -119);
  EXPECT_EQ(ls.v1.value, -119);
  EXPECT_EQ(ue3xLsValToWire(&ls, false), -119);

  ls = {}; ls.func = LS_FUNC_STICKY;            // switch, switch
  ue3xLsValFromWire(&ls, true, SWSRC_ON);
  EXPECT_TRUE(SwitchRef(ls.v2.swtch) == SwitchRef_(SWITCH_TYPE_ON, 0));
}

TEST(Ue3xAccess, specialFunctionParameter)
{
  CustomFunctionData cf = {};
  cf.func = FUNC_PLAY_VALUE;
  ue3xSfValFromWire(&cf, UE3X_WSRC_FIRST_TELEM + 4);
  EXPECT_TRUE(SourceRef(cf.all.val.source) == SourceRef_(SOURCE_TYPE_TELEMETRY, 4));
  EXPECT_EQ(ue3xSfValToWire(&cf), UE3X_WSRC_FIRST_TELEM + 4);

  cf = {}; cf.func = FUNC_HAPTIC;
  ue3xSfValFromWire(&cf, 3);
  EXPECT_EQ(CFN_PARAM(&cf), 3);
  EXPECT_EQ(ue3xSfValToWire(&cf), 3);

#if defined(GVARS)
  cf = {}; cf.func = FUNC_ADJUST_GVAR; cf.all.mode = FUNC_ADJUST_GVAR_CONSTANT;
  ue3xSfValFromWire(&cf, -300);
  EXPECT_EQ(CFN_PARAM(&cf), -300);
  EXPECT_EQ(ue3xSfValToWire(&cf), -300);
  cf = {}; cf.func = FUNC_ADJUST_GVAR; cf.all.mode = FUNC_ADJUST_GVAR_SOURCE;
  ue3xSfValFromWire(&cf, UE3X_WSRC_FIRST_POT);
  EXPECT_TRUE(SourceRef(cf.all.val.source) == SourceRef_(SOURCE_TYPE_POT, 0));
  EXPECT_EQ(ue3xSfValToWire(&cf), (int)UE3X_WSRC_FIRST_POT);
#endif
}

TEST(Ue3xAccess, arenaReadsPastTheEndAreBlank)
{
  ue3xTestModelReset();                                // empty arena
  EXPECT_TRUE(ue3xMix(5)->srcRaw.isNone());
  EXPECT_EQ(ue3xMixW(0), nullptr);
  EXPECT_FALSE(EXPO_VALID(ue3xExpo(MAX_EXPOS - 1)));
  EXPECT_EQ(ue3xExpoW(0), nullptr);
  EXPECT_EQ(ue3xCurvePoints(7), 5);
  EXPECT_EQ(ue3xCurvePointY(7, 2), 0);
  EXPECT_EQ(ue3xCurve(7)->name[0], 0);
  EXPECT_EQ(ue3xInputName(3)[0], 0);
  EXPECT_EQ(ue3xGvarW(0), nullptr);
  EXPECT_EQ(ue3xFmW(0), nullptr);
  EXPECT_EQ(ue3xFmGvarW(0, 0), nullptr);
  EXPECT_EQ(ue3xFmGvar(1, 1), 0);
  EXPECT_EQ(ue3xFm(8)->name[0], 0);
  Ue3xFmViews views;                            // no flight modes yet: stand-ins, readable for every index
  EXPECT_EQ(views.p()[MAX_FLIGHT_MODES - 1].trim[MAX_TRIMS - 1].value, 0);
  EXPECT_EQ(views.p()[MAX_FLIGHT_MODES - 1].gvars[MAX_GVARS - 1], 0);
}

TEST(Ue3xAccess, arenaGrowsOnWriteAndTrimsOnDelete)
{
  ue3xTestModelReset();
  LogicalSwitchData* ls = ue3xLswW(3);
  ASSERT_NE(ls, nullptr);
  EXPECT_EQ(getLswCount(), 4);
  ls->func = LS_FUNC_AND;
  EXPECT_EQ(lswAddress(3)->func, LS_FUNC_AND);
  ue3xLswClear(3);
  EXPECT_EQ(getLswCount(), 0);

  CustomFunctionData* cf = ue3xCustomFnW(2);
  ASSERT_NE(cf, nullptr);
  EXPECT_EQ(getCustomFnCount(), 3);
  cf->swtch = ue3xSwFromWire(SWSRC_ON);
  ue3xCustomFnW(0)->swtch = ue3xSwFromWire(SWSRC_ON);
  ue3xCustomFnClear(2);
  EXPECT_EQ(getCustomFnCount(), 1);             // the tail goes, entry 0 stays
  ue3xCustomFnClear(40);                        // past the end: nothing to do
  EXPECT_EQ(getCustomFnCount(), 1);

  Ue3xFnList model = { true };
  EXPECT_TRUE(ue3xFnAlloc(true, 5));
  model[5].func = FUNC_HAPTIC;
  EXPECT_EQ(customFnAddress(5)->func, FUNC_HAPTIC);
  model[5].func = 0;
  ue3xFnTrim(true);
  EXPECT_EQ(getCustomFnCount(), 1);
  Ue3xFnList radio = { false };
  radioArenaInit();
  EXPECT_TRUE(ue3xFnAlloc(false, 1));
  radio[1].swtch = ue3xSwFromWire(SWSRC_ON);
  EXPECT_FALSE(globalFnAddress(1)->swtch.isNone());
  radio[1].swtch.clear();
  ue3xFnTrim(false);
  EXPECT_EQ(getGlobalFnCount(), 0);

  CurveHeader* ch = ue3xCurveW(1);
  ASSERT_NE(ch, nullptr);
  EXPECT_EQ(getCurveCount(), 2);
  EXPECT_EQ(ue3xCurvePoints(1), 5);
  curveAddress(1)[4] = 77;
  EXPECT_EQ(ue3xCurvePointY(1, 4), 77);
  EXPECT_EQ(ue3xCurvePointY(1, 5), 0);
}

TEST(Ue3xAccess, flightModeViewAndGvars)
{
  ue3xTestModelReset();
  g_modelArena.ensureSectionCapacity(ARENA_FLIGHT_MODES, MAX_FLIGHT_MODES);   // as a model load leaves it
  g_modelArena.ensureSectionCapacity(ARENA_GVAR_DATA, MAX_GVARS);
  g_modelArena.ensureSectionCapacity(ARENA_GVAR_VALUES, MAX_FLIGHT_MODES * MAX_GVARS);

  gvar_t* cell = ue3xFmGvarW(2, 3);
  ASSERT_NE(cell, nullptr);
  *cell = -123;
  EXPECT_EQ(GVAR_VALUE(3, 2), -123);
  EXPECT_EQ(ue3xFmGvar(2, 3), -123);
  flightModeAddress(4)->trim[1].value = 55;

  Ue3xFmViews views;
  EXPECT_EQ(views.p()[2].gvars[3], -123);
  EXPECT_EQ(views.p()[4].trim[1].value, 55);
  views.p()[1].gvars[MAX_GVARS - 1] = 9;        // written through the view: lands in the arena
  views.p()[0].trim[0].value = -7;
  EXPECT_EQ(GVAR_VALUE(MAX_GVARS - 1, 1), 9);
  EXPECT_EQ(flightModeAddress(0)->trim[0].value, -7);
  ASSERT_NE(ue3xGvarW(MAX_GVARS - 1), nullptr);
  ASSERT_NE(ue3xFmW(MAX_FLIGHT_MODES - 1), nullptr);
}

TEST(Ue3xAccess, listEdits)
{
  ue3xTestModelReset();
  EXPECT_TRUE(ue3xInsertMix(0, 2));
  EXPECT_EQ(getMixCount(), 1);
  ASSERT_NE(ue3xMixW(0), nullptr);
  EXPECT_EQ(ue3xMix(0)->destCh, 2);

  EXPECT_TRUE(ue3xInsertExpoPlain(0, 4));
  EXPECT_EQ(getExpoCount(), 1);
  ExpoData* e = ue3xExpoW(0);
  ASSERT_NE(e, nullptr);
  EXPECT_TRUE(SourceRef(e->srcRaw) == SourceRef_(SOURCE_TYPE_STICK, 0));
  EXPECT_EQ(ue3xSrcToWire(e->srcRaw), (int)UE3X_WSRC_FIRST_STICK);   // what 2.12's overlay set: MIXSRC_FIRST_STICK
  EXPECT_EQ(e->chn, 4);
  EXPECT_EQ(e->mode, 3);
  EXPECT_EQ(e->curve.type, 0);
  EXPECT_EQ(sourceNumValToLuaInt(ue3xVosToRaw(e->weight)), 100);

  EXPECT_TRUE(ue3xInsertExpo(1, 5));            // EdgeTX's own defaults
  EXPECT_EQ(getExpoCount(), 2);
  EXPECT_EQ(ue3xExpo(1)->chn, 5);
  deleteExpo(0);
  EXPECT_EQ(getExpoCount(), 1);
  EXPECT_EQ(ue3xExpo(0)->chn, 5);
  EXPECT_EQ(ue3xExpoW(1), nullptr);
}

TEST(Ue3xAccess, arenaFullIsReported)
{
  ue3xTestModelReset();
  static uint8_t small[2 * sizeof(MixData) + 8];
  Arena saved = g_modelArena;                   // the real (heap) arena: put back below
  g_modelArena.attach(&modelArenaDesc, small, sizeof(small), sizeof(small));
  updateMixCount();
  updateExpoCount();

  EXPECT_TRUE(ue3xInsertMix(0, 0));
  EXPECT_TRUE(ue3xInsertMix(1, 1));
  EXPECT_FALSE(ue3xInsertMix(2, 2));            // no room: refused, nothing changed
  EXPECT_EQ(getMixCount(), 2);
  EXPECT_FALSE(ue3xInsertExpo(0, 0));
  EXPECT_FALSE(ue3xInsertExpoPlain(0, 0));
  EXPECT_EQ(getExpoCount(), 0);
  EXPECT_EQ(ue3xLswW(0), nullptr);
  EXPECT_EQ(ue3xCustomFnW(0), nullptr);
  EXPECT_EQ(ue3xCurveW(0), nullptr);
  EXPECT_FALSE(ue3xFnAlloc(true, 0));

  g_modelArena = saved;
  ue3xTestModelReset();
}

// The steps of the overlay's ueFnApplyLocked (one special function written as YAML, parsed in place into the live
// model or radio data): grow the list, clear the entry, parse, then set the references through the access layer.
static uint8_t applyFnLikeOverlay(bool model, uint8_t idx, int16_t swRaw, int16_t srcRaw, const char* yaml)
{
  Ue3xFnList fns = { model };
  static char buf[208];
  size_t n = strlen(yaml);
  memcpy(buf, yaml, n); buf[n] = 0;
  if (swRaw != 0 && !ue3xFnAlloc(model, idx)) return 4;
  memset((void*)&fns[idx], 0, sizeof(CustomFunctionData));
  if (swRaw != 0) {
    YamlTreeWalker tree;
    if (model) tree.reset(get_modeldata_nodes(), (uint8_t*)&g_model);
    else tree.reset(get_radiodata_nodes(), (uint8_t*)&g_eeGeneral);
    YamlParser yp; yp.init(YamlTreeWalker::get_parser_calls(), &tree); yp.set_eof();
    yp.parse(buf, (unsigned)n);
    CustomFunctionData* cf = &fns[idx];
    cf->swtch = ue3xSwFromWire(swRaw);
    uint8_t fn = CFN_FUNC(cf);
    if (srcRaw != 0x7FFF && (fn == FUNC_VOLUME || fn == FUNC_BACKLIGHT || fn == FUNC_PLAY_VALUE)) {
      CFN_PARAM(cf) = 0; CFN_PARAM_SRC(cf) = ue3xSrcFromWire(srcRaw);
    }
  }
  ue3xFnTrim(model);
  return 0;
}

TEST(Ue3xAccess, functionAppliedFromYamlInPlace)
{
  ue3xTestModelReset();
  // a model that already has mixes, a logical switch and one special function around the entry being written
  ASSERT_TRUE(ue3xInsertMix(0, 0));
  ASSERT_TRUE(ue3xInsertMix(1, 1));
  ue3xLswW(1)->func = LS_FUNC_AND;
  ue3xCustomFnW(0)->swtch = ue3xSwFromWire(SWSRC_ON);
  customFnAddress(0)->func = FUNC_HAPTIC;
  CFN_PARAM(customFnAddress(0)) = 1;

  EXPECT_EQ(applyFnLikeOverlay(true, 3, SWSRC_FIRST_LOGICAL_SWITCH + 1, UE3X_WSRC_FIRST_CH + 2,
                               "customFn:\n  3:\n    func: PLAY_VALUE\n    def: \"1x\"\n"), 0);
  EXPECT_EQ(getCustomFnCount(), 4);
  CustomFunctionData* cf = customFnAddress(3);
  EXPECT_EQ(CFN_FUNC(cf), FUNC_PLAY_VALUE);
  EXPECT_TRUE(SwitchRef(cf->swtch) == SwitchRef_(SWITCH_TYPE_LOGICAL, 1));
  EXPECT_TRUE(SourceRef(CFN_PARAM_SRC(cf)) == SourceRef_(SOURCE_TYPE_CHANNEL, 2));
  // the neighbours are untouched
  EXPECT_EQ(CFN_FUNC(customFnAddress(0)), FUNC_HAPTIC);
  EXPECT_EQ(CFN_PARAM(customFnAddress(0)), 1);
  EXPECT_TRUE(customFnAddress(1)->swtch.isNone());
  EXPECT_EQ(lswAddress(1)->func, LS_FUNC_AND);
  EXPECT_EQ(getMixCount(), 2);
  EXPECT_EQ(ue3xMix(1)->destCh, 1);

  // rewrite it as another function, then delete it: the list shrinks back to the one entry in use
  EXPECT_EQ(applyFnLikeOverlay(true, 3, SWSRC_ON, 0x7FFF, "customFn:\n  3:\n    func: HAPTIC\n    def: \"2,1x\"\n"), 0);
  EXPECT_EQ(CFN_FUNC(customFnAddress(3)), FUNC_HAPTIC);
  EXPECT_EQ(CFN_PARAM(customFnAddress(3)), 2);
  EXPECT_EQ(applyFnLikeOverlay(true, 3, 0, 0x7FFF, "customFn:\n  3:\n"), 0);
  EXPECT_EQ(getCustomFnCount(), 1);
  EXPECT_EQ(CFN_FUNC(customFnAddress(0)), FUNC_HAPTIC);

  // the radio's (global) functions go through the radio arena
  radioArenaInit();
  EXPECT_EQ(applyFnLikeOverlay(false, 2, SWSRC_ON, 0x7FFF, "customFn:\n  2:\n    func: HAPTIC\n    def: \"3,1x\"\n"), 0);
  EXPECT_EQ(getGlobalFnCount(), 3);
  EXPECT_EQ(CFN_FUNC(globalFnAddress(2)), FUNC_HAPTIC);
  EXPECT_EQ(CFN_PARAM(globalFnAddress(2)), 3);
  EXPECT_EQ(applyFnLikeOverlay(false, 2, 0, 0x7FFF, "customFn:\n  2:\n"), 0);
  EXPECT_EQ(getGlobalFnCount(), 0);
}

// ---- Security review 2026-11-21: the rules for what arrives from the link (thirdparty/ultraedge/compat/ue3x_sec.h) ----
#include "../thirdparty/ultraedge/compat/ue3x_sec.h"

TEST(Ue3xSec, beforeHelloOnlyHelloAndHarmlessReads)
{
  using namespace ultraedge;
  for (uint8_t t : {MSG_HELLO, MSG_HEARTBEAT, MSG_GET_PAGES, MSG_GET_CAPS, MSG_GET_RADIO_INFO, MSG_SUB_SET, MSG_SUB_CLEAR}) {
    EXPECT_TRUE(ue3xsec::allowedBeforeAttach(t)) << (int)t;
    EXPECT_FALSE(ue3xsec::refusedNotAttached(t, false)) << (int)t;
  }
  // every write, every read of the pilot's data, every card request, the audio owner and the telemetry push
  for (uint8_t t : {MSG_KEY, MSG_TOUCH, MSG_CONFIG_READ, MSG_CONFIG_WRITE, MSG_TELEM_PUSH, MSG_UX_OWNER, MSG_DESCRIBE_PAGE,
                    MSG_LIST_OP, MSG_GET_TELECAT, MSG_TELE_DISCOVER, MSG_SD_LIST, MSG_SD_PULL, MSG_SD_LIST_NEWEST,
                    MSG_SD_DIR, MSG_SD_DELETE, MSG_SD_MKDIR, MSG_GF_SET, MSG_SF_SET, MSG_GET_HW, MSG_CAL, MSG_MOD_ACTION,
                    MSG_TRIM_OP, MSG_MODEL_PULL, MSG_MODEL_SELECT, MSG_MODEL_COPY, MSG_MODEL_NEW, MSG_MODEL_DELETE}) {
    EXPECT_TRUE(ue3xsec::refusedNotAttached(t, false)) << (int)t;
    EXPECT_FALSE(ue3xsec::refusedNotAttached(t, true)) << (int)t;
  }
  // the phone's replies to our own transfers, and numbers we do not know, are dropped without an answer
  for (uint8_t t : {MSG_ACK, MSG_NACK, MSG_BULK_ACK, MSG_BULK_ABORT, (MsgType)0xEE})
    EXPECT_FALSE(ue3xsec::refusedNotAttached(t, false)) << (int)t;
  // the radio's unique id
  EXPECT_FALSE(ue3xsec::uidMayLeave(false));
  EXPECT_TRUE(ue3xsec::uidMayLeave(true));
}

TEST(Ue3xSec, bindAndRangeWhileLinked)
{
  // owner 2026-12-01: bind and range check from the app work while a receiver is linked (a range check needs it);
  // refused only while a module already binds or range-checks; stop always works
  EXPECT_FALSE(ue3xsec::modActionRefused(1, false));
  EXPECT_FALSE(ue3xsec::modActionRefused(2, false));
  EXPECT_TRUE(ue3xsec::modActionRefused(1, true));
  EXPECT_TRUE(ue3xsec::modActionRefused(2, true));
  EXPECT_FALSE(ue3xsec::modActionRefused(0, true));
  EXPECT_FALSE(ue3xsec::modActionRefused(0, false));
}

TEST(Ue3xSec, liveModelAndTheDangerousFew)
{
  using namespace ultraedge;
  EXPECT_FALSE(ue3xsec::modelMayBeLive(false, false));   // the stick position is not part of it (owner 2026-11-21)
  EXPECT_TRUE(ue3xsec::modelMayBeLive(true, false));
  EXPECT_TRUE(ue3xsec::modelMayBeLive(false, true));

  const uint8_t mods = NUM_MODULES;
  // refused while live
  for (uint16_t id : {(uint16_t)CFG_THR_REVERSED, (uint16_t)CFG_GEN_STICK_MODE, (uint16_t)CFG_PRE_THRCUST,
                      (uint16_t)CFG_PRE_THRPOS, (uint16_t)CFG_GEN_USB_MODE, (uint16_t)CFG_GEN_AUX1_MODE})
    EXPECT_TRUE(ue3xsec::cfgRefusedWhileLive(id, mods)) << id;
  for (uint8_t m = 0; m < mods; m++)
    for (uint8_t sub : {MOD_TYPE, MOD_CHANNELS, MOD_CHSTART, MOD_FAILSAFE})
      EXPECT_TRUE(ue3xsec::cfgRefusedWhileLive((uint16_t)(CFG_MOD_BASE | (m << 4) | sub), mods)) << (int)m << "/" << (int)sub;
  EXPECT_FALSE(ue3xsec::cfgRefusedWhileLive((uint16_t)(CFG_MOD_BASE | (mods << 4)), mods));   // not a module of this radio
  for (uint8_t ch : {0, 7, 31}) {
    EXPECT_TRUE(ue3xsec::cfgRefusedWhileLive((uint16_t)(CFG_OUT_BASE | (ch << 4) | OUT_REVERSE), mods)) << (int)ch;
    // the other output fields are tuning
    for (uint8_t sub : {OUT_SUBTRIM, OUT_MIN, OUT_MAX})
      EXPECT_FALSE(ue3xsec::cfgRefusedWhileLive((uint16_t)(CFG_OUT_BASE | (ch << 4) | sub), mods)) << (int)ch;
  }
  // in-flight tuning stays: mixes, inputs, logical switches, special functions, curves, GVars, names, sound, backlight, clock
  for (uint16_t id : {(uint16_t)CFG_MODEL_NAME, (uint16_t)CFG_GEN_RTC_NOW, (uint16_t)CFG_THR_WARNING, (uint16_t)CFG_GEN_VOLUME, (uint16_t)CFG_GEN_BL_MODE,
                      (uint16_t)CFG_MIX_BASE, (uint16_t)CFG_INPUT_BASE, (uint16_t)CFG_LS_BASE, (uint16_t)CFG_SF_BASE,
                      (uint16_t)CFG_CURVE_BASE, (uint16_t)CFG_GVAR_BASE, (uint16_t)(CFG_MIX_BASE + 0x25),
                      (uint16_t)(CFG_SF_BASE + 0x43)})
    EXPECT_FALSE(ue3xsec::cfgRefusedWhileLive(id, mods)) << id;

  // a module's channels all exist
  EXPECT_TRUE(ue3xsec::channelRangeOk(0, 16, 32));
  EXPECT_TRUE(ue3xsec::channelRangeOk(16, 16, 32));
  EXPECT_TRUE(ue3xsec::channelRangeOk(24, 8, 32));
  EXPECT_FALSE(ue3xsec::channelRangeOk(24, 16, 32));
  EXPECT_FALSE(ue3xsec::channelRangeOk(17, 16, 32));
  EXPECT_FALSE(ue3xsec::channelRangeOk(32, 1, 32));
  EXPECT_FALSE(ue3xsec::channelRangeOk(0, 0, 32));
}

// R-COMPANION-GAPS (F): the reserved ids and families refused while live, over their whole span; the rest allowed
TEST(Ue3xSec, companionGapsRefusedWhileLive)
{
  using namespace ultraedge;
  const uint8_t mods = NUM_MODULES;
  for (uint16_t id : {(uint16_t)CFG_FS_SET_ALL, (uint16_t)CFG_GEN_INT_MODULE, (uint16_t)CFG_GEN_INT_BAUD, (uint16_t)CFG_GEN_ANTENNA})
    EXPECT_TRUE(ue3xsec::cfgRefusedWhileLive(id, mods)) << id;
  for (uint32_t id = CFG_FS_BASE; id < CFG_FS_BASE + 0x100u; id++) EXPECT_TRUE(ue3xsec::cfgRefusedWhileLive((uint16_t)id, mods)) << id;
  for (uint32_t id = CFG_SER_BASE; id < CFG_SER_BASE + 0x100u; id++) EXPECT_TRUE(ue3xsec::cfgRefusedWhileLive((uint16_t)id, mods)) << id;
  for (uint32_t id = CFG_SWTYPE_BASE; id < CFG_SWTYPE_BASE + 0x100u; id++) EXPECT_TRUE(ue3xsec::cfgRefusedWhileLive((uint16_t)id, mods)) << id;
  for (uint32_t id = CFG_FLEX_BASE; id < CFG_FLEX_BASE + 0x400u; id++)   // type, invert and any later sub: refused; the name: allowed
    EXPECT_EQ(ue3xsec::cfgRefusedWhileLive((uint16_t)id, mods), (id & 0x0F) != FX_NAME) << id;
  for (uint8_t m = 0; m < mods; m++)   // the module detail of batch (b): refused like the module fields before it
    for (uint8_t sub = MOD_PROTO; sub <= MOD_PPM_POL; sub++)
      EXPECT_TRUE(ue3xsec::cfgRefusedWhileLive((uint16_t)(CFG_MOD_BASE | (m << 4) | sub), mods)) << (int)m << "/" << (int)sub;
  // allowed in flight: checklist, radio scalars, Bluetooth name, stick names, sensor details
  for (uint16_t id : {(uint16_t)CFG_CHECKLIST_SHOW, (uint16_t)CFG_CHECKLIST_INTERACTIVE, (uint16_t)CFG_CHECKLIST_FILE,
                      (uint16_t)CFG_GEN_BATT_CAL, (uint16_t)CFG_GEN_BATT_NOW, (uint16_t)CFG_GEN_TTS_LANG, (uint16_t)CFG_GEN_TEMPLATE,
                      (uint16_t)CFG_GEN_LIGHT_OFF, (uint16_t)CFG_GEN_BT_NAME, (uint16_t)CFG_STICKNAME_BASE, (uint16_t)(CFG_STICKNAME_BASE + 3),
                      (uint16_t)(CFG_TELEM_BASE + 3), (uint16_t)(CFG_TELEM_BASE + 2 * ITEM_STRIDE + 20)})
    EXPECT_FALSE(ue3xsec::cfgRefusedWhileLive(id, mods)) << id;
}

// R-COMPANION-GAPS (F): every reserved family reaches its own area on this build; nothing aliases trainer mix 0 or teGet
TEST(Ue3xRoute, familiesReachTheirAreaAndNothingAliases)
{
  using namespace ultraedge;
  auto area = [](uint32_t id) { return uecfg::areaOf((uint16_t)id, NUM_MODULES, MAX_TELEMETRY_SENSORS); };
  EXPECT_EQ(area(CFG_CHECKLIST_SHOW), uecfg::AREA_CHECKLIST);
  EXPECT_EQ(area(CFG_FS_SET_ALL), uecfg::AREA_FAILSAFE);
  EXPECT_EQ(area(CFG_GEN_LIGHT_OFF), uecfg::AREA_RADIO);
  EXPECT_EQ(area(CFG_GEN_BT_NAME), uecfg::AREA_PORTS);
  EXPECT_EQ(area(CFG_FS_BASE + 31), uecfg::AREA_FAILSAFE);
  EXPECT_EQ(area(CFG_SER_BASE | (2 << 4) | SER_POWER), uecfg::AREA_PORTS);
  EXPECT_EQ(area(CFG_FLEX_BASE | (5 << 4) | FX_NAME), uecfg::AREA_HW);
  EXPECT_EQ(area(CFG_STICKNAME_BASE + 3), uecfg::AREA_HW);
  EXPECT_EQ(area(CFG_SWTYPE_BASE + 7), uecfg::AREA_HW);
  EXPECT_EQ(area(CFG_MOD_BASE | (uint32_t)((NUM_MODULES - 1) << 4) | MOD_PPM_POL), uecfg::AREA_MODULE);
  EXPECT_EQ(area(CFG_MOD_BASE | MOD_FAILSAFE), uecfg::AREA_CORE);
  EXPECT_EQ(area(CFG_TELEM_BASE + (MAX_TELEMETRY_SENSORS - 1) * ITEM_STRIDE + 20), uecfg::AREA_SENSORS);
  EXPECT_EQ(area(CFG_TELEM_BASE + TE_PREC), uecfg::AREA_CORE);
  EXPECT_EQ(area(CFG_TELEM_BASE + SUB_SUMMARY), uecfg::AREA_CORE);
  // the block 0xB000-0xBFFF never reaches the trainer; the ids after the last sensor never reach teGet
  for (uint32_t id = CFG_MOD_BASE + ((uint32_t)NUM_MODULES << 4); id < CFG_TRN_BASE; id++)
    EXPECT_NE(area(id), uecfg::AREA_CORE) << id;
  for (uint32_t id = CFG_TELEM_BASE + (uint32_t)MAX_TELEMETRY_SENSORS * ITEM_STRIDE; id < CFG_SWNAME_BASE; id++)
    EXPECT_EQ(area(id), uecfg::AREA_RESERVED) << id;
  EXPECT_EQ(area(CFG_TRN_BASE), uecfg::AREA_CORE);
  EXPECT_LE((uint32_t)CFG_TELEM_BASE + (uint32_t)MAX_TELEMETRY_SENSORS * ITEM_STRIDE, (uint32_t)CFG_SWNAME_BASE);
}

// R-COMPANION-GAPS Q1 (owner 2026-12-08): a save of the active model while live keeps the radio's RF and failsafe
TEST(Ue3xSec, livePushKeepsRadioRfAndFailsafe)
{
  ue3xTestModelReset();
  g_model.moduleData[0].type = MODULE_TYPE_XJT_PXX1; g_model.moduleData[0].channelsCount = 0;
  g_model.moduleData[0].failsafeMode = FAILSAFE_CUSTOM;
  g_model.failsafeChannels[2] = -500;
  const ModelData radio = g_model;
  static ue3xsec::LiveRfKeep<ModelData> keep;

  // live: the pushed file changes the module type, its failsafe mode and a failsafe value -> the radio's come back
  keep.take(g_model, true);
  g_model.moduleData[0].type = MODULE_TYPE_NONE; g_model.moduleData[0].failsafeMode = FAILSAFE_HOLD;
  g_model.failsafeChannels[2] = 300;
  g_model.limitData[0].revert = 1;   // the rest of the file is applied
  EXPECT_TRUE(keep.putBack(g_model));
  EXPECT_EQ(0, memcmp(g_model.moduleData, radio.moduleData, sizeof(radio.moduleData)));
  EXPECT_EQ(g_model.failsafeChannels[2], -500);
  EXPECT_EQ(g_model.limitData[0].revert, 1);
  EXPECT_FALSE(keep.putBack(g_model));   // once only

  // live, the file has the same RF values: nothing to report
  keep.take(g_model, true);
  EXPECT_FALSE(keep.putBack(g_model));

  // not live: the file's values stand
  keep.take(g_model, false);
  g_model.moduleData[0].type = MODULE_TYPE_NONE; g_model.failsafeChannels[2] = 300;
  EXPECT_FALSE(keep.putBack(g_model));
  EXPECT_EQ(g_model.moduleData[0].type, MODULE_TYPE_NONE);
  EXPECT_EQ(g_model.failsafeChannels[2], 300);

  // a refused push (the old model came back): disarmed, nothing put back
  keep.take(g_model, true); keep.disarm();
  g_model.failsafeChannels[2] = 7;
  EXPECT_FALSE(keep.putBack(g_model));
  EXPECT_EQ(g_model.failsafeChannels[2], 7);

  // R-COMPANION-GAPS (b): the receiver number (header.modelId, not in moduleData) is kept the same way
  g_model.header.modelId[0] = 3;
  keep.take(g_model, true);
  g_model.header.modelId[0] = 9;
  EXPECT_TRUE(keep.putBack(g_model));
  EXPECT_EQ(g_model.header.modelId[0], 3);
  keep.take(g_model, false);
  g_model.header.modelId[0] = 9;
  EXPECT_FALSE(keep.putBack(g_model));
  EXPECT_EQ(g_model.header.modelId[0], 9);
  ue3xTestModelReset();
}

// Q1 false positive: the owner's reference models (testdata/reference-sd overlay, copied to tests/ue3x_models) read twice,
// and once through the radio's own writer, must compare equal: the "radio kept its own" note shows only on a real change.
TEST(Ue3xSec, livePushKeepIsQuietForTheSameModel)
{
  static ue3xsec::LiveRfKeep<ModelData> keep;
  char tmpDir[] = "/tmp/ue3x_rfkeep_XXXXXX";
  ASSERT_NE(mkdtemp(tmpDir), nullptr);
  char modelsDir[300]; snprintf(modelsDir, sizeof(modelsDir), "%s/MODELS", tmpDir); mkdir(modelsDir, 0755);
  for (const char* name : {"model01.yml", "model02.yml", "model05.yml"}) {
    simuFatfsSetPaths(TESTS_PATH "/ue3x_models", nullptr);
    modelArenaInit();
    ASSERT_EQ(readModelYaml(name, (uint8_t*)&g_model, sizeof(g_model)), nullptr) << name;
    keep.take(g_model, true);
    modelArenaInit();
    ASSERT_EQ(readModelYaml(name, (uint8_t*)&g_model, sizeof(g_model)), nullptr) << name;
    EXPECT_FALSE(keep.putBack(g_model)) << name << ": the same file read again";
    // the radio writes it, the push brings that text back
    keep.take(g_model, true);
    simuFatfsSetPaths(tmpDir, nullptr);
    ASSERT_EQ(writeModelYaml(name), nullptr) << name;
    modelArenaInit();
    ASSERT_EQ(readModelYaml(name, (uint8_t*)&g_model, sizeof(g_model)), nullptr) << name;
    EXPECT_FALSE(keep.putBack(g_model)) << name << ": written by the radio and read back";
  }
  simuFatfsSetPaths(TESTS_PATH, nullptr);
  ue3xTestModelReset();
}

static bool ue3xShape(const char* text, uint8_t idx) { return ue3xsec::fnYamlShapeOk(text, strlen(text), idx); }

TEST(Ue3xSec, oneFunctionTextIsOneEntryAndNothingElse)
{
  // what the app sends
  EXPECT_TRUE(ue3xShape("customFn:\n  3:\n    swtch: ON\n    func: PLAY_SOUND\n    def: 2,1x\n", 3));
  EXPECT_TRUE(ue3xShape("customFn:\n  3:\n    swtch: ON\n    func: PLAY_SOUND\n    def: 2,1x", 3));   // no final newline
  EXPECT_TRUE(ue3xShape("customFn:\n  63:\n    func: RESET\n", 63));
  EXPECT_TRUE(ue3xShape("customFn:\n  0:\n", 0));                                   // an empty entry (a delete)
  EXPECT_TRUE(ue3xShape("customFn:\n  3:\n    func: RESET\n\n\n", 3));               // empty lines at the very end
  EXPECT_TRUE(ue3xShape("customFn:\n  12:\n   swtch: ON\n   func: RESET\n", 12));    // fields at another, but one, indent

  // another entry than the one the message names, whatever its indent
  EXPECT_FALSE(ue3xShape("customFn:\n  4:\n    func: RESET\n", 3));
  EXPECT_FALSE(ue3xShape("customFn:\n 4:\n   func: RESET\n", 3));
  EXPECT_FALSE(ue3xShape("customFn:\n   4:\n     func: RESET\n", 3));
  EXPECT_FALSE(ue3xShape("customFn:\n  3:\n    func: RESET\n  4:\n    func: RESET\n", 3));
  EXPECT_FALSE(ue3xShape("customFn:\n  3:\n    func: RESET\n  3:\n    func: RESET\n", 3));
  EXPECT_FALSE(ue3xShape("customFn:\n  3:\n    func: RESET\n     5:\n", 3));          // fields at two indents
  EXPECT_FALSE(ue3xShape("customFn:\n  30:\n", 3));
  EXPECT_FALSE(ue3xShape("customFn:\n  3: x\n", 3));
  // a field before the entry line, a second key at the top, a list item, an empty line
  EXPECT_FALSE(ue3xShape("customFn:\n    func: RESET\n  3:\n", 3));
  EXPECT_FALSE(ue3xShape("customFn:\n  3:\n    func: RESET\nheader:\n", 3));
  EXPECT_FALSE(ue3xShape("header:\n  3:\n", 3));
  EXPECT_FALSE(ue3xShape("customFn: x\n  3:\n", 3));
  EXPECT_FALSE(ue3xShape("customFn:\n  3:\n    - func: RESET\n", 3));
  EXPECT_FALSE(ue3xShape("customFn:\n  3:\n\n    func: RESET\n", 3));
  EXPECT_FALSE(ue3xShape("customFn:\n  3:\n    \n", 3));
  // bytes a text does not have: the whole length is looked at, not up to the first zero
  {
    const char withZero[] = "customFn:\n  3:\n    func: RESET\n\0header:\n  name: x\n";
    EXPECT_FALSE(ue3xsec::fnYamlShapeOk(withZero, sizeof(withZero) - 1, 3));
    EXPECT_TRUE(ue3xsec::fnYamlShapeOk(withZero, strlen(withZero), 3));
  }
  EXPECT_FALSE(ue3xShape("customFn:\n  3:\n\tfunc: RESET\n", 3));
  EXPECT_FALSE(ue3xShape("customFn:\r\n  3:\r\n", 3));
  EXPECT_FALSE(ue3xsec::fnYamlShapeOk("", 0, 3));
}

TEST(Ue3xSec, restoreNameIsAModelFileName)
{
  auto ok = [](const char* n) { return ue3xsec::restoreNameOk(n, strlen(n), LEN_MODEL_FILENAME); };
  EXPECT_TRUE(ok("model1.yml"));
  EXPECT_TRUE(ok("model12.yml"));
  EXPECT_TRUE(ok("My-Plane_2.yml"));
  // a folder in the name, a climb, a second dot, another ending, nothing before the ending, too long
  EXPECT_FALSE(ok("../x.yml"));
  EXPECT_FALSE(ok("a/b.yml"));
  EXPECT_FALSE(ok("a\\b.yml"));
  EXPECT_FALSE(ok("..yml"));
  EXPECT_FALSE(ok("a.b.yml"));
  EXPECT_FALSE(ok("model1.txt"));
  EXPECT_FALSE(ok("model1"));
  EXPECT_FALSE(ok(".yml"));
  EXPECT_FALSE(ok("a b.yml"));
  EXPECT_FALSE(ok("a\"b.yml"));
  EXPECT_FALSE(ok("a\nb.yml"));
  EXPECT_FALSE(ok("abcdefghijklmnopqrstuvwxyz.yml"));
  // digits of a model number
  EXPECT_EQ(ue3xsec::modelNumberFromName("model07.yml"), 7);
  EXPECT_EQ(ue3xsec::modelNumberFromName("model59.yml"), 59);
  EXPECT_EQ(ue3xsec::modelNumberFromName("model.yml"), -1);
  EXPECT_EQ(ue3xsec::modelNumberFromName("model9999999999999999.yml"), -1);
}

TEST(Ue3xSec, scriptFoldersPushLimitsAndCardRequests)
{
  using namespace ultraedge;
  EXPECT_TRUE(ue3xsec::isScriptPath("/SCRIPTS/FUNCTIONS/a.lua"));
  EXPECT_TRUE(ue3xsec::isScriptPath("/scripts/tools/a.lua"));
  EXPECT_TRUE(ue3xsec::isScriptPath("/WIDGETS/Batt/main.lua"));
  EXPECT_FALSE(ue3xsec::isScriptPath("/SOUNDS/en/a.wav"));
  EXPECT_FALSE(ue3xsec::isScriptPath("/LOGS/a.csv"));
  EXPECT_FALSE(ue3xsec::isScriptPath("/SCRIPTS"));

  EXPECT_TRUE(ue3xsec::pushSizeOk(20000, true));
  EXPECT_TRUE(ue3xsec::pushSizeOk(90000, true));    // a model with every list full
  EXPECT_TRUE(ue3xsec::pushSizeOk(ue3xsec::MAX_MODEL_PUSH_BYTES, true));
  EXPECT_FALSE(ue3xsec::pushSizeOk(ue3xsec::MAX_MODEL_PUSH_BYTES + 1, true));
  EXPECT_TRUE(ue3xsec::pushSizeOk(2u * 1024 * 1024, false));
  EXPECT_FALSE(ue3xsec::pushSizeOk(0xFFFFFFFFu, false));
  EXPECT_FALSE(ue3xsec::pushTimedOut(1000, 900));
  EXPECT_FALSE(ue3xsec::pushTimedOut(5900, 900));
  EXPECT_TRUE(ue3xsec::pushTimedOut(5901, 900));
  EXPECT_TRUE(ue3xsec::pushTimedOut(6000, 0xFFFFFF00u));    // the clock wrapped in between
  EXPECT_FALSE(ue3xsec::pushTimedOut(100, 0xFFFFFF00u));

  for (uint8_t t : {MSG_SD_LIST, MSG_SD_PULL, MSG_SD_LIST_NEWEST, MSG_SD_DIR, MSG_SD_DELETE, MSG_SD_MKDIR, MSG_MODEL_PULL,
                    MSG_MODEL_PUSH_BEGIN, MSG_MODEL_PUSH_END, MSG_MODEL_SELECT, MSG_MODEL_COPY, MSG_MODEL_NEW, MSG_MODEL_DELETE})
    EXPECT_TRUE(ue3xsec::isSdHeavy(t)) << (int)t;
  // a save is many DATA frames per tick; typed writes and reads do not touch the card
  for (uint8_t t : {MSG_MODEL_PUSH_DATA, MSG_CONFIG_WRITE, MSG_CONFIG_READ, MSG_HEARTBEAT, MSG_SF_SET})
    EXPECT_FALSE(ue3xsec::isSdHeavy(t)) << (int)t;
  EXPECT_GE(ue3xsec::MAX_FRAMES_PER_TICK, 13);
}

// A special function that names a channel, timer, GVar, module, reset target or sound that does not exist
TEST(Ue3xAccess, functionNumbersNameSomethingThatExists)
{
  CustomFunctionData f;
  auto fn = [&](uint8_t func, uint8_t param, int16_t val) {
    memset(&f, 0, sizeof(f)); f.func = func; f.all.param = param; f.all.val.value = val; return ue3xFnParamsValid(&f);
  };
#if defined(OVERRIDE_CHANNEL_FUNCTION)
  EXPECT_TRUE(fn(FUNC_OVERRIDE_CHANNEL, MAX_OUTPUT_CHANNELS - 1, 100));
  EXPECT_FALSE(fn(FUNC_OVERRIDE_CHANNEL, MAX_OUTPUT_CHANNELS, 100));
  EXPECT_FALSE(fn(FUNC_OVERRIDE_CHANNEL, 255, 100));
#endif
  EXPECT_TRUE(fn(FUNC_SET_TIMER, TIMERS - 1, 60));
  EXPECT_FALSE(fn(FUNC_SET_TIMER, TIMERS, 60));
#if defined(GVARS)
  EXPECT_TRUE(fn(FUNC_ADJUST_GVAR, MAX_GVARS - 1, 5));
  EXPECT_FALSE(fn(FUNC_ADJUST_GVAR, MAX_GVARS, 5));
  memset(&f, 0, sizeof(f)); f.func = FUNC_ADJUST_GVAR; f.all.mode = FUNC_ADJUST_GVAR_GVAR;
  f.all.val.value = MAX_GVARS - 1; EXPECT_TRUE(ue3xFnParamsValid(&f));
  f.all.val.value = MAX_GVARS;     EXPECT_FALSE(ue3xFnParamsValid(&f));
  f.all.val.value = -1;            EXPECT_FALSE(ue3xFnParamsValid(&f));
#endif
#if defined(DANGEROUS_MODULE_FUNCTIONS)
  EXPECT_TRUE(fn(FUNC_BIND, 0, NUM_MODULES - 1));
  EXPECT_FALSE(fn(FUNC_BIND, 0, NUM_MODULES));
  EXPECT_FALSE(fn(FUNC_RANGECHECK, 0, 200));
#endif
  EXPECT_TRUE(fn(FUNC_SET_FAILSAFE, 0, 0));
  EXPECT_FALSE(fn(FUNC_SET_FAILSAFE, 0, NUM_MODULES));
  EXPECT_TRUE(fn(FUNC_RESET, 0, FUNC_RESET_PARAMS_COUNT - 1));
  EXPECT_FALSE(fn(FUNC_RESET, 0, FUNC_RESET_PARAMS_COUNT));
  EXPECT_TRUE(fn(FUNC_PLAY_SOUND, 0, 0));
  EXPECT_FALSE(fn(FUNC_PLAY_SOUND, 0, AU_SPECIAL_SOUND_LAST - AU_SPECIAL_SOUND_FIRST));
  memset(&f, 0, sizeof(f)); f.func = FUNC_VOLUME;
  f.all.val.source = SourceRef_(SOURCE_TYPE_INPUT, 0);           EXPECT_TRUE(ue3xFnParamsValid(&f));
  f.all.val.source = SourceRef_(SOURCE_TYPE_INPUT, MAX_INPUTS);  EXPECT_FALSE(ue3xFnParamsValid(&f));
  // functions without such a number
  EXPECT_TRUE(fn(FUNC_INSTANT_TRIM, 255, 32000));
}
