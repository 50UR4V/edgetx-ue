/*
 * Copyright (C) EdgeTX
 *
 * Based on code named
 *   opentx - https://github.com/opentx/opentx
 *   th9x - http://code.google.com/p/th9x
 *   er9x - http://code.google.com/p/er9x
 *   gruvin9x - http://code.google.com/p/gruvin9x
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#include "gtests.h"

#include "storage/yaml/yaml_tree_walker.h"
#include "storage/yaml/yaml_parser.h"
#include "storage/yaml/yaml_datastructs.h"
#include "storage/yaml/yaml_bits.h"
#include "mixes.h"
#include "gvars.h"
#include "notices.h"
#include "curves.h"
#include "model_arena.h"

#include <string>

extern void setDefaultGVars();

static const char* _model_config[] =
  {
    // As written by radio firmware - always enclosed in double quotes
    "header: \n"
    "   name: \"Tst Name\"\n",         // no embedded double quote

    "header: \n"
    "   name: \"Tst \\x22 Name\"\n",   // embedded and encoded double quote

    // As written by Companion - only enclosed in double quotes when necessary
    "header: \n"
    "   name: Tst Name\n",             // no embedded double quote

    "header: \n"
    "   name: Tst \" Name\n",          // embedded double quote in string

    "header: \n"
    "   name: \"\\\"Tst Name\"\n",     // embedded double quote at start of string
  };

// A cleared model: the model arena (mixes, inputs and their names, logical
// switches, special functions, curves, GVars) is emptied along with g_model
static void clearCurrentModel()
{
  memclear(&g_model, sizeof(g_model));
  inputNameIndexReset();
  modelArenaInit();
}

// GVar `index` (0-based) as a weight / offset / limit value
static ValueOrSource gvarVal(uint16_t index, bool inverted = false)
{
  ValueOrSource v = {};
  v.setSource(SourceRef_(SOURCE_TYPE_GVAR, index,
                         inverted ? SOURCE_FLAG_INVERTED : 0));
  return v;
}

static void loadModelYamlStr(const char* str)
{
  YamlTreeWalker tree;
  tree.reset(get_modeldata_nodes(), (uint8_t*)&g_model);

  YamlParser yp;
  yp.init(YamlTreeWalker::get_parser_calls(), &tree);

  size_t len = strlen(str);
  yp.parse(str, len);
}

static char* modelName()
{
  static char name[LEN_MODEL_NAME + 1];
  strncpy(name, g_model.header.name, LEN_MODEL_NAME);
  name[LEN_MODEL_NAME] = 0;
  return name;
}

TEST(Model, testModelNameParse)
{
  loadModelYamlStr(_model_config[0]);
  EXPECT_STREQ(modelName(), "Tst Name");
  loadModelYamlStr(_model_config[1]);
  EXPECT_STREQ(modelName(), "Tst \" Name");
  loadModelYamlStr(_model_config[2]);
  EXPECT_STREQ(modelName(), "Tst Name");
  loadModelYamlStr(_model_config[3]);
  EXPECT_STREQ(modelName(), "Tst \" Name");
  loadModelYamlStr(_model_config[4]);
  EXPECT_STREQ(modelName(), "\"Tst Name");
}

TEST(Model, legacySwitchWarningState)
{
  // switchWarningState is the legacy format (2.10 and older factory models).
  // It must be decoded with the same 2-bit layout as ModelData::switchWarning.
  // Only SA/SB are used, as some targets (e.g. nb4p) have no other switches.
  memset(&g_model, 0, sizeof(g_model));
  loadModelYamlStr("switchWarningState: AuBu\n");
  EXPECT_EQ(g_model.getSwitchWarning(0), 1);  // SA up
  EXPECT_EQ(g_model.getSwitchWarning(1), 1);  // SB up

  memset(&g_model, 0, sizeof(g_model));
  loadModelYamlStr("switchWarningState: AdB-\n");
  EXPECT_EQ(g_model.getSwitchWarning(0), 3);  // SA down
  EXPECT_EQ(g_model.getSwitchWarning(1), 2);  // SB mid

  memset(&g_model, 0, sizeof(g_model));
  loadModelYamlStr("switchWarningState: Bd\n");
  EXPECT_EQ(g_model.getSwitchWarning(0), 0);  // SA not checked
  EXPECT_EQ(g_model.getSwitchWarning(1), 3);  // SB down

  // trailing switch without state is ignored
  memset(&g_model, 0, sizeof(g_model));
  loadModelYamlStr("switchWarningState: AuB\n");
  EXPECT_EQ(g_model.getSwitchWarning(0), 1);  // SA up
  EXPECT_EQ(g_model.getSwitchWarning(1), 0);  // SB not checked

  // unknown switches are skipped, following entries are still decoded
  memset(&g_model, 0, sizeof(g_model));
  loadModelYamlStr("switchWarningState: AuZuBd\n");
  EXPECT_EQ(g_model.getSwitchWarning(0), 1);  // SA up
  EXPECT_EQ(g_model.getSwitchWarning(1), 3);  // SB down
}

TEST(Model, limitGVarLegacyParse)
{
  clearCurrentModel();
  loadModelYamlStr(
      "limitData:\n"
      "  0:\n"
      "    min: GV1\n"
      "    max: -GV10\n"
      "    offset: -15\n"
      "  1:\n"
      "    min: -250\n"
      "    max: 120\n"
      "    offset: GV2\n");

  // "GVn" is the n-th GVar (1-based), also above GV9
  EXPECT_EQ(g_model.limitData[0].min, gvarVal(0));
  EXPECT_EQ(g_model.limitData[0].max, gvarVal(9, true));
  EXPECT_EQ(g_model.limitData[0].offset, testVal(-15));

  EXPECT_EQ(g_model.limitData[1].min, testVal(-250));
  EXPECT_EQ(g_model.limitData[1].max, testVal(120));
  EXPECT_EQ(g_model.limitData[1].offset, gvarVal(1));
}

static bool stringWriter(void* opaque, const char* str, size_t len)
{
  static_cast<std::string*>(opaque)->append(str, len);
  return true;
}

// Mixes, inputs, logical switches and special functions live in the model
// arena: they are written from, and read back into, the current model
static std::string currentModelYaml()
{
  std::string yaml;
  YamlTreeWalker tree;
  tree.reset(get_modeldata_nodes(), (uint8_t*)&g_model);
  EXPECT_TRUE(tree.generate(stringWriter, &yaml));
  return yaml;
}

TEST(Model, limitSourcesRoundTrip)
{
  clearCurrentModel();
  ModelData src;
  memclear(&src, sizeof(src));
  src.limitData[0].min = testVal(MIXSRC_FIRST_GVAR + 2, true);
  src.limitData[0].max = testVal(-(MIXSRC_FIRST_GVAR + 1), true);
  src.limitData[0].offset = testVal(MIXSRC_FIRST_CH + 3, true);
  src.limitData[1].min = testVal(-250);
  src.limitData[1].max = testVal(499);
  src.limitData[1].offset = testVal(-1000);

  std::string yaml;
  YamlTreeWalker tree;
  tree.reset(get_modeldata_nodes(), (uint8_t*)&src);
  ASSERT_TRUE(tree.generate(stringWriter, &yaml)) << yaml;
  EXPECT_NE(yaml.find("gv(2)"), std::string::npos);

  ModelData dst;
  memclear(&dst, sizeof(dst));
  loadModelYamlStr(yaml.c_str());
  for (int i = 0; i < 2; i++) {
    EXPECT_EQ(g_model.limitData[i].min, src.limitData[i].min) << i;
    EXPECT_EQ(g_model.limitData[i].max, src.limitData[i].max) << i;
    EXPECT_EQ(g_model.limitData[i].offset, src.limitData[i].offset) << i;
  }
}

TEST(Model, legacyGVarWeightsKeepTheirIndex)
{
  clearCurrentModel();
  // "GV10" and above used to be read as GV1
  loadModelYamlStr(
      "mixData:\n"
      "  - weight: GV10\n"
      "    offset: -GV15\n"
      "    destCh: 0\n"
      "    srcRaw: Rud\n");

  ASSERT_GE(g_modelArena.sectionCount(ARENA_MIXES), 1);
  EXPECT_EQ(mixAddress(0)->weight, gvarVal(9));
  EXPECT_EQ(mixAddress(0)->offset, gvarVal(14, true));
}

// A model file holds only the entries that are not zero. For curves that
// means: fewer points in the file than the curve headers describe. After a
// load the points list must hold all of them, or a curve's last points are
// the start of the list behind it (the logical switches).
static const char _curvesWithoutZeroPoints[] =
    "curves:\n"
    "  0:\n"
    "    points: 12\n"   // 17 points
    "  1:\n"
    "    points: -10\n"  // not a curve: fewer than 2 points
    "  2:\n"
    "    type: 1\n"      // 5 points with their own x: 5 + 3 values
    "    points: 0\n"
    "points:\n"
    "  0:\n"
    "    val: -100\n"
    "  16:\n"
    "    val: 100\n";

TEST(Model, curvesFromAFileWithoutItsZeroPoints)
{
  clearCurrentModel();
  loadModelYamlStr(_curvesWithoutZeroPoints);
  ASSERT_EQ(getCurveCount(), 3);
  ASSERT_EQ(g_modelArena.sectionCount(ARENA_POINTS), 17);

  LogicalSwitchData* ls = lswAllocAt(0);
  ASSERT_NE(ls, nullptr);
  ls->func = LS_FUNC_VPOS;
  ls->v2.value = 0x1234;

  loadCurves();
  EXPECT_EQ(getCurvePoints(0), 17);
  EXPECT_EQ(getCurvePoints(1), 5) << "a header with an impossible point count is reset";
  EXPECT_EQ(getCurvePoints(2), 8);
  EXPECT_EQ(g_modelArena.sectionCount(ARENA_POINTS), 17 + 5 + 8);

  // every point of the last curve can be written
  for (int i = 0; i < 8; i++) curveAddress(2)[i] = 55;
  EXPECT_EQ(lswAddress(0)->func, LS_FUNC_VPOS);
  EXPECT_EQ(lswAddress(0)->v2.value, 0x1234);

  EXPECT_EQ(applyCustomCurve(RESX, 0), RESX);
  // a curve the model does not have gives 0, as an empty one does
  EXPECT_EQ(applyCustomCurve(RESX, 3), 0);
  EXPECT_EQ(applyCustomCurve(RESX, MAX_CURVES - 1), 0);

  clearCurrentModel();
}

// The same file with no room left for the missing points: the curves that
// cannot have their points are dropped, not left pointing past the list.
TEST(Model, curvesWithoutRoomForTheirPointsAreDropped)
{
  static uint8_t smallArena[32];
  g_modelArena.release();
  g_modelArena.attach(&modelArenaDesc, smallArena, sizeof(smallArena), sizeof(smallArena));
  memclear(&g_model, sizeof(g_model));
  loadModelYamlStr(_curvesWithoutZeroPoints);
  ASSERT_EQ(getCurveCount(), 3);

  noticesReset();
  loadCurves();
  EXPECT_EQ(getCurveCount(), 1);
  EXPECT_EQ(getCurvePoints(0), 17);
  EXPECT_EQ(getCurvePoints(1), 0);
  EXPECT_EQ(g_modelArena.sectionCount(ARENA_POINTS), 17);
  EXPECT_LE(g_modelArena.usedBytes(), sizeof(smallArena));
  EXPECT_EQ(applyCustomCurve(RESX, 1), 0);
  EXPECT_EQ(applyCustomCurve(RESX, 2), 0);
  EXPECT_EQ(noticesPending(), 1);
  noticesReset();

  clearCurrentModel();
}

// Numbers in a model file that name something the radio does not have
int getStickTrimValue(int stick, int stickValue);
TEST(Model, numbersFromAFileThatNameNothing)
{
  // a mix for a channel past the last one is not run by the mixer
  clearCurrentModel();
  for (int i = 0; i < 3; i++) {
    MixData* m = mixAllocAt(i);
    ASSERT_NE(m, nullptr);
    m->srcRaw = SourceRef_(SOURCE_TYPE_MAX, 0);
    m->weight.setNumeric(100);
    m->destCh = i;
  }
  mixAddress(2)->destCh = MAX_OUTPUT_CHANNELS + 8;
  updateMixCount();
  EXPECT_EQ(getMixCount(), 2);

  // a name for an input past the last one does not replace the first name
  clearCurrentModel();
  loadModelYamlStr(
      "inputNames:\n"
      "  3:\n"
      "    val: \"Ail\"\n");
  uint16_t names = g_modelArena.sectionCount(ARENA_INPUT_NAMES);
  clearCurrentModel();
  loadModelYamlStr(
      "inputNames:\n"
      "  3:\n"
      "    val: \"Ail\"\n"
      "  200:\n"
      "    val: \"Bad\"\n");
  ASSERT_TRUE(hasInputName(3));
  EXPECT_EQ(strncmp(inputName(3), "Ail", LEN_INPUT_NAME), 0);
  EXPECT_EQ(g_modelArena.sectionCount(ARENA_INPUT_NAMES), names);
  for (uint16_t i = 0; i < names * LEN_INPUT_NAME; i++)
    EXPECT_NE(g_modelArena.sectionBase(ARENA_INPUT_NAMES)[i], 'B');

  // a trim that follows a flight mode the model does not have, a trim past
  // the last one, a GVar taken from a flight mode that does not exist
  clearCurrentModel();
  setDefaultGVars();
  ASSERT_GT(getFlightModeCount(), 2);
  flightModeAddress(1)->trim[0].mode = 2 * 14;
  flightModeAddress(1)->trim[0].value = 55;
  EXPECT_EQ(getTrimValue(1, 0), 0);
  EXPECT_EQ(getRawTrimValue(14, 0).mode, TRIM_MODE_NONE);
  EXPECT_EQ(getRawTrimValue(0, MAX_TRIMS).mode, TRIM_MODE_NONE);
  EXPECT_FALSE(setTrimValue(1, MAX_TRIMS, 10));
  EXPECT_EQ(getStickTrimValue(MAX_TRIMS, 0), 0);
#if defined(GVARS)
  GVAR_VALUE(0, 1) = GVAR_MAX + 1 + 12;  // "as flight mode 13"
  EXPECT_EQ(getGVarFlightMode(1, 0), 0);
#endif
  clearCurrentModel();
}

TEST(Model, limitNumberBoundariesRoundTrip)
{
  clearCurrentModel();
  ModelData src;
  memclear(&src, sizeof(src));
  const int vals[] = {-1000, -500, -1, 0, 1, 500, 1000};
  for (int i = 0; i < 7; i++) {
    src.limitData[i].min = testVal(vals[i]);
    src.limitData[i].max = testVal(-vals[i]);
    src.limitData[i].offset = testVal(vals[i]);
  }

  std::string yaml;
  YamlTreeWalker tree;
  tree.reset(get_modeldata_nodes(), (uint8_t*)&src);
  ASSERT_TRUE(tree.generate(stringWriter, &yaml));

  loadModelYamlStr(yaml.c_str());
  for (int i = 0; i < 7; i++) {
    EXPECT_EQ(g_model.limitData[i].min, src.limitData[i].min) << i;
    EXPECT_EQ(g_model.limitData[i].max, src.limitData[i].max) << i;
    EXPECT_EQ(g_model.limitData[i].offset, src.limitData[i].offset) << i;
  }
}

TEST(Model, limitInvertedSourceRoundTrip)
{
  clearCurrentModel();
  ModelData src;
  memclear(&src, sizeof(src));
  src.limitData[0].min = testVal(-MIXSRC_MAX, true);
  src.limitData[0].max = testVal(-(MIXSRC_FIRST_GVAR + MAX_GVARS - 1), true);
  src.limitData[0].offset = testVal(MIXSRC_FIRST_GVAR + MAX_GVARS - 1, true);

  std::string yaml;
  YamlTreeWalker tree;
  tree.reset(get_modeldata_nodes(), (uint8_t*)&src);
  ASSERT_TRUE(tree.generate(stringWriter, &yaml));

  loadModelYamlStr(yaml.c_str());
  EXPECT_EQ(g_model.limitData[0].min, src.limitData[0].min);
  EXPECT_EQ(g_model.limitData[0].max, src.limitData[0].max);
  EXPECT_EQ(g_model.limitData[0].offset, src.limitData[0].offset);
}

// Text as written by Companion (sources unquoted unless they need it)
TEST(Model, limitCompanionFormatParses)
{
  clearCurrentModel();
  loadModelYamlStr(
      "limitData:\n"
      "  0:\n"
      "    min: gv(2)\n"
      "    max: \"!gv(8)\"\n"
      "    revert: 0\n"
      "    offset: ch(3)\n"
      "  1:\n"
      "    min: 200\n"
      "    max: 200\n"
      "    offset: -35\n");

  EXPECT_EQ(g_model.limitData[0].min, testVal(MIXSRC_FIRST_GVAR + 2, true));
  EXPECT_EQ(g_model.limitData[0].max, testVal(-(MIXSRC_FIRST_GVAR + 8), true));
  EXPECT_EQ(g_model.limitData[0].offset, testVal(MIXSRC_FIRST_CH + 3, true));
  EXPECT_EQ(g_model.limitData[1].min, testVal(200));
  EXPECT_EQ(g_model.limitData[1].max, testVal(200));
  EXPECT_EQ(g_model.limitData[1].offset, testVal(-35));
}

// The highest valid sources, plain and inverted, must survive the YAML text
TEST(Model, limitSourceExtremesRoundTrip)
{
  const int srcs[] = {1, MIXSRC_FIRST_CH, MIXSRC_LAST_CH, MIXSRC_FIRST_GVAR,
                      MIXSRC_LAST_GVAR, MIXSRC_TX_VOLTAGE, MIXSRC_FIRST_TELEM,
                      MIXSRC_LAST_TELEM};
  for (int s : srcs) {
    for (int sign : {1, -1}) {
      clearCurrentModel();
      ModelData src;
      memclear(&src, sizeof(src));
      src.limitData[0].max = testVal(sign * s, true);

      std::string yaml;
      YamlTreeWalker tree;
      tree.reset(get_modeldata_nodes(), (uint8_t*)&src);
      ASSERT_TRUE(tree.generate(stringWriter, &yaml));

      clearCurrentModel();
      loadModelYamlStr(yaml.c_str());
      EXPECT_EQ(g_model.limitData[0].max, src.limitData[0].max) << sign * s;
    }
  }
}

// Stored values are relative to -/+100%: extended limits reach -/+500, subtrim -/+1000
TEST(Model, limitExtendedRangeRoundTrip)
{
  clearCurrentModel();
  ModelData src;
  memclear(&src, sizeof(src));
  src.limitData[0].min = testVal(-LIMIT_EXT_MAX + LIMIT_STD_MAX);  // -150%
  src.limitData[0].max = testVal(LIMIT_EXT_MAX - LIMIT_STD_MAX);   // +150%
  src.limitData[0].offset = testVal(-LIMIT_STD_MAX);
  src.limitData[1].min = testVal(LIMIT_STD_MAX);                   // 0%
  src.limitData[1].max = testVal(-LIMIT_STD_MAX);
  src.limitData[1].offset = testVal(LIMIT_STD_MAX);

  std::string yaml;
  YamlTreeWalker tree;
  tree.reset(get_modeldata_nodes(), (uint8_t*)&src);
  ASSERT_TRUE(tree.generate(stringWriter, &yaml));

  clearCurrentModel();
  loadModelYamlStr(yaml.c_str());
  for (int i = 0; i < 2; i++) {
    EXPECT_EQ(LIMIT_MIN(&g_model.limitData[i]), LIMIT_MIN(&src.limitData[i])) << i;
    EXPECT_EQ(LIMIT_MAX(&g_model.limitData[i]), LIMIT_MAX(&src.limitData[i])) << i;
    EXPECT_EQ(LIMIT_OFS(&g_model.limitData[i]), LIMIT_OFS(&src.limitData[i])) << i;
  }
  EXPECT_EQ(LIMIT_MIN(&g_model.limitData[0]), -LIMIT_EXT_MAX);
  EXPECT_EQ(LIMIT_MAX(&g_model.limitData[0]), LIMIT_EXT_MAX);
}

static void expectSource(const ValueOrSource& v, int source)
{
  EXPECT_TRUE(v.isSource) << source;
  EXPECT_EQ(v, testVal(source, true)) << source;
  EXPECT_EQ(v.toSourceRef(), testSrc(source)) << source;
}

static void expectNumber(const ValueOrSource& v, int number)
{
  EXPECT_FALSE(v.isSource) << number;
  EXPECT_EQ(v.value, number);
}

// Every source, including the last telemetry sensor (581 on TX16S MK3 with 99
// sensors), must survive a YAML round trip in each field that can hold one
TEST(Model, sourceFieldsRoundTripAllSources)
{
  const int srcs[] = {1, MIXSRC_FIRST_GVAR, MIXSRC_LAST_GVAR,
                      MIXSRC_FIRST_TELEM, MIXSRC_LAST_TELEM - 1,
                      MIXSRC_LAST_TELEM};
  for (int s : srcs) {
    for (int sign : {1, -1}) {
      const int v = sign * s;
      clearCurrentModel();

      ExpoData& expo = *expoAllocAt(0);
      expo.mode = 3;
      expo.srcRaw = testSrc(v);
      expo.weight = testVal(v, true);
      expo.offset = testVal(-v, true);
      expo.curve.value = testVal(v, true);

      MixData& mix = *mixAllocAt(0);
      mix.srcRaw = testSrc(1);
      mix.weight = testVal(v, true);
      mix.offset = testVal(-v, true);
      mix.curve.value = testVal(v, true);

      lswAllocAt(1);
      lswAddress(0)->func = LS_FUNC_VPOS;
      lswAddress(0)->v1.source = testSrc(v);
      lswAddress(0)->v2.value = 10;
      lswAddress(1)->func = LS_FUNC_GREATER;
      lswAddress(1)->v1.source = testSrc(v);
      lswAddress(1)->v2.source = testSrc(-v);

      customFnAllocAt(0)->swtch = testSw(SWSRC_ON);
      customFnAddress(0)->func = FUNC_PLAY_VALUE;
      CFN_PARAM_SRC(customFnAddress(0)) = testSrc(v);

      std::string yaml = currentModelYaml();

      clearCurrentModel();
      loadModelYamlStr(yaml.c_str());

      // Compare with the intended source, a too narrow field truncates the
      // original and the reloaded copy alike
      ASSERT_GE(g_modelArena.sectionCount(ARENA_EXPOS), 1) << yaml;
      ASSERT_GE(g_modelArena.sectionCount(ARENA_MIXES), 1) << yaml;
      ASSERT_GE(g_modelArena.sectionCount(ARENA_LOGICAL_SW), 2) << yaml;
      ASSERT_GE(g_modelArena.sectionCount(ARENA_CUSTOM_FN), 1) << yaml;
      EXPECT_EQ(expoAddress(0)->srcRaw, testSrc(v)) << v;
      expectSource(expoAddress(0)->weight, v);
      expectSource(expoAddress(0)->offset, -v);
      expectSource(expoAddress(0)->curve.value, v);
      expectSource(mixAddress(0)->weight, v);
      expectSource(mixAddress(0)->offset, -v);
      expectSource(mixAddress(0)->curve.value, v);
      EXPECT_EQ(lswAddress(0)->v1.source, testSrc(v)) << v;
      EXPECT_EQ(lswAddress(0)->v2.value, 10) << v;
      EXPECT_EQ(lswAddress(1)->v1.source, testSrc(v)) << v;
      EXPECT_EQ(lswAddress(1)->v2.source, testSrc(-v)) << v;
      EXPECT_EQ(CFN_PARAM_SRC(customFnAddress(0)), testSrc(v)) << v;
    }
  }
}

// Pre 2.9 models store the input trim source as carryTrim. r_carryTrim writes
// at its own offset, so it must stay just before ExpoData::trimSource.
TEST(Model, expoLegacyCarryTrim)
{
  clearCurrentModel();
  loadModelYamlStr(
      "expoData:\n"
      "  - mode: 3\n"
      "    srcRaw: I0\n"
      "    weight: 100\n"
      "    offset: -7\n"
      "    carryTrim: -2\n");

  ASSERT_GE(g_modelArena.sectionCount(ARENA_EXPOS), 1);
  const ExpoData& expo = (*expoAddress(0));
  EXPECT_EQ(expo.trimSource, -2);
  expectNumber(expo.weight, 100);
  expectNumber(expo.offset, -7);
  EXPECT_EQ(expo.srcRaw, testSrc(MIXSRC_FIRST_INPUT));
}

// Fill every field so a field overlapping another, or a YAML node out of step
// with the struct layout, changes the round-tripped bytes
TEST(Model, mixExpoAllFieldsRoundTrip)
{
  clearCurrentModel();

  MixData mix;
  memclear(&mix, sizeof(mix));
  mix.destCh = 31;
  mix.srcRaw = testSrc(MIXSRC_LAST);
  mix.carryTrim = 1;
  mix.mixWarn = 3;
  mix.mltpx = MLTPX_REPL;
  mix.delayPrec = 1;
  mix.speedPrec = 1;
  mix.flightModes = 0x155;
  mix.weight = testVal(-(int)MIXSRC_LAST_TELEM, true);
  mix.offset = testVal(-1023);
  mix.delayUp = 201;
  mix.swtch = testSw(SWSRC_OFF);
  mix.curve.type = 3;
  mix.curve.value = testVal(MIXSRC_LAST_TELEM, true);
  mix.delayDown = 202;
  mix.speedUp = 203;
  mix.speedDown = 204;
  strncpy(mix.name, "MixNm", LEN_EXPOMIX_NAME);

  ExpoData expo;
  memclear(&expo, sizeof(expo));
  expo.mode = 3;
  expo.scale = 0x3FFF;
  expo.flightModes = 0x0AA;
  expo.srcRaw = testSrc(-(int)MIXSRC_LAST_TELEM);
  expo.weight = testVal(1023);
  expo.trimSource = -32;
  expo.offset = testVal(-(int)MIXSRC_LAST_TELEM, true);
  expo.swtch = testSw(SWSRC_OFF);
  expo.curve.type = 3;
  expo.curve.value = testVal(-1023);
  expo.chn = 31;
  strncpy(expo.name, "ExpNm", LEN_EXPOMIX_NAME);

  *mixAllocAt(0) = mix;
  *expoAllocAt(0) = expo;
  std::string yaml = currentModelYaml();

  clearCurrentModel();
  loadModelYamlStr(yaml.c_str());

  ASSERT_GE(g_modelArena.sectionCount(ARENA_MIXES), 1) << yaml;
  ASSERT_GE(g_modelArena.sectionCount(ARENA_EXPOS), 1) << yaml;

  EXPECT_EQ(memcmp(&(*mixAddress(0)), &mix, sizeof(MixData)), 0) << yaml;
  EXPECT_EQ(memcmp(&(*expoAddress(0)), &expo, sizeof(ExpoData)), 0) << yaml;
}

// Legacy GVar format: GV1..GV9 (1-based) and -GV1..-GV9
TEST(Model, testLegacyGVarWeight)
{
  modelArenaInit();

  // Positive GVar: GV6 → 0-based index 5
  loadModelYamlStr(
    "mixData:\n"
    " -\n"
    "   weight: GV6\n"
    "   destCh: 0\n"
  );

  MixData* mix = mixAddress(0);
  ASSERT_NE(mix, nullptr);
  EXPECT_TRUE(mix->weight.isSource);
  EXPECT_EQ(mix->weight.srcType, SOURCE_TYPE_GVAR);

  SourceRef ref = mix->weight.toSourceRef();
  EXPECT_EQ(ref.type, SOURCE_TYPE_GVAR);
  EXPECT_EQ(ref.index, 5);  // GV6 is 1-based → index 5
  EXPECT_FALSE(ref.isInverted());

  // Negative GVar: -GV6 → 0-based index 5, inverted
  modelArenaInit();
  loadModelYamlStr(
    "mixData:\n"
    " -\n"
    "   weight: -GV6\n"
    "   destCh: 0\n"
  );

  mix = mixAddress(0);
  ASSERT_NE(mix, nullptr);
  EXPECT_TRUE(mix->weight.isSource);
  EXPECT_EQ(mix->weight.srcType, SOURCE_TYPE_GVAR);

  ref = mix->weight.toSourceRef();
  EXPECT_EQ(ref.type, SOURCE_TYPE_GVAR);
  EXPECT_EQ(ref.index, 5);  // GV6 is 1-based → index 5
  EXPECT_TRUE(ref.isInverted());

  // New format: gv(5) → 0-based index 5
  modelArenaInit();
  loadModelYamlStr(
    "mixData:\n"
    " -\n"
    "   weight: \"gv(5)\"\n"
    "   destCh: 0\n"
  );

  mix = mixAddress(0);
  ASSERT_NE(mix, nullptr);
  EXPECT_TRUE(mix->weight.isSource);

  ref = mix->weight.toSourceRef();
  EXPECT_EQ(ref.type, SOURCE_TYPE_GVAR);
  EXPECT_EQ(ref.index, 5);
  EXPECT_FALSE(ref.isInverted());

  // New format inverted: !gv(5) → 0-based index 5, inverted
  modelArenaInit();
  loadModelYamlStr(
    "mixData:\n"
    " -\n"
    "   weight: \"!gv(5)\"\n"
    "   destCh: 0\n"
  );

  mix = mixAddress(0);
  ASSERT_NE(mix, nullptr);
  EXPECT_TRUE(mix->weight.isSource);

  ref = mix->weight.toSourceRef();
  EXPECT_EQ(ref.type, SOURCE_TYPE_GVAR);
  EXPECT_EQ(ref.index, 5);
  EXPECT_TRUE(ref.isInverted());
}

// Helper: write model YAML to a std::string
static std::string writeModelYamlToString()
{
  std::string result;
  auto writer = [](void* opaque, const char* str, size_t len) -> bool {
    auto* s = reinterpret_cast<std::string*>(opaque);
    s->append(str, len);
    return true;
  };

  YamlTreeWalker tree;
  tree.reset(get_modeldata_nodes(), (uint8_t*)&g_model);
  tree.generate(writer, &result);
  return result;
}

// Test reading old YAML format: gvar values nested inside flightModeData
TEST(Model, readGVarsNestedInFlightModes)
{
  modelArenaInit();
  setDefaultGVars();

  loadModelYamlStr(
    "flightModeData:\n"
    "   0:\n"
    "      gvars:\n"
    "         0:\n"
    "            val: 100\n"
    "         2:\n"
    "            val: -50\n"
    "   1:\n"
    "      name: \"FM1\"\n"
    "      gvars:\n"
    "         0:\n"
    "            val: 200\n"
  );

  // FM0 gvar values
  EXPECT_EQ(GVAR_VALUE(0, 0), 100);
  EXPECT_EQ(GVAR_VALUE(1, 0), 0);      // default
  EXPECT_EQ(GVAR_VALUE(2, 0), -50);

  // FM1 gvar values
  EXPECT_EQ(GVAR_VALUE(0, 1), 200);

  // FM1 name
  FlightModeData* fmd = flightModeAddress(1);
  EXPECT_EQ(strncmp(fmd->name, "FM1", 3), 0);

  // Unmodified FMs should keep defaults
  EXPECT_EQ(GVAR_VALUE(0, 2), GVAR_MAX + 1);
}

// Test writing old YAML format: gvar values appear nested inside flightModeData
TEST(Model, writeGVarsNestedInFlightModes)
{
  modelArenaInit();
  setDefaultGVars();

  // Set some gvar values
  GVAR_VALUE(0, 0) = 42;     // FM0, GV0
  GVAR_VALUE(1, 1) = 123;    // FM1, GV1

  std::string yaml = writeModelYamlToString();

  // Should contain gvars nested under flightModeData
  EXPECT_NE(yaml.find("flightModeData:"), std::string::npos)
      << "flightModeData not found in YAML output";

  // FM0 should have gvar 0 with val 42
  EXPECT_NE(yaml.find("val: 42"), std::string::npos)
      << "FM0 GV0 value not found in YAML output";

  // FM1 should have gvar 1 with val 123
  EXPECT_NE(yaml.find("val: 123"), std::string::npos)
      << "FM1 GV1 value not found in YAML output";

  // Should NOT contain top-level gvarValues
  EXPECT_EQ(yaml.find("gvarValues:"), std::string::npos)
      << "Top-level gvarValues should not appear in YAML output";
}

// Test full round-trip: write → read → verify
TEST(Model, gvarYamlRoundTrip)
{
  modelArenaInit();
  setDefaultGVars();

  // Set diverse gvar values across multiple FMs
  GVAR_VALUE(0, 0) = 500;     // FM0, GV0
  GVAR_VALUE(2, 0) = -100;    // FM0, GV2
  GVAR_VALUE(0, 1) = 200;     // FM1, GV0
  GVAR_VALUE(3, 2) = -1024;   // FM2, GV3

  // Write to YAML string
  std::string yaml = writeModelYamlToString();

  // Clear model and reinitialize
  memset(&g_model, 0, sizeof(g_model));
  inputNameIndexReset();
  modelArenaInit();
  setDefaultGVars();

  // Verify all gvar values are at defaults
  EXPECT_EQ(GVAR_VALUE(0, 0), 0);
  EXPECT_EQ(GVAR_VALUE(0, 1), GVAR_MAX + 1);

  // Parse the YAML back
  loadModelYamlStr(yaml.c_str());

  // Verify all values survived the round-trip
  EXPECT_EQ(GVAR_VALUE(0, 0), 500);
  EXPECT_EQ(GVAR_VALUE(2, 0), -100);
  EXPECT_EQ(GVAR_VALUE(0, 1), 200);
  EXPECT_EQ(GVAR_VALUE(3, 2), -1024);

  // Unset values should remain at defaults
  EXPECT_EQ(GVAR_VALUE(1, 0), 0);           // FM0 default = 0
  EXPECT_EQ(GVAR_VALUE(1, 1), GVAR_MAX + 1); // FM1+ default = inherit
}
