/*
 * Copyright (C) EdgeTX
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 */

#include "gtests.h"
#include "sourceref.h"

// ---- SourceRef struct tests ----

TEST(SourceRef, SizeIs32Bits)
{
  EXPECT_EQ(sizeof(SourceRef), 4u);
}

TEST(SourceRef, DefaultIsNone)
{
  SourceRef ref = {};
  EXPECT_TRUE(ref.isNone());
  EXPECT_FALSE(ref.isInverted());
  EXPECT_EQ(ref.index, 0);
}

TEST(SourceRef, ClearResetsAll)
{
  SourceRef ref = SourceRef_(SOURCE_TYPE_TELEMETRY, 42, SOURCE_FLAG_INVERTED);
  ref.clear();
  EXPECT_TRUE(ref.isNone());
  EXPECT_FALSE(ref.isInverted());
  EXPECT_EQ(ref.index, 0);
}

TEST(SourceRef, Equality)
{
  SourceRef a = SourceRef_(SOURCE_TYPE_STICK, 2);
  SourceRef b = SourceRef_(SOURCE_TYPE_STICK, 2);
  SourceRef c = SourceRef_(SOURCE_TYPE_STICK, 3);
  SourceRef d = SourceRef_(SOURCE_TYPE_POT, 2);

  EXPECT_EQ(a, b);
  EXPECT_NE(a, c);
  EXPECT_NE(a, d);
}

TEST(SourceRef, InvertedFlag)
{
  SourceRef ref = SourceRef_(SOURCE_TYPE_STICK, 1, SOURCE_FLAG_INVERTED);
  EXPECT_TRUE(ref.isInverted());
  EXPECT_EQ(ref.type, SOURCE_TYPE_STICK);
  EXPECT_EQ(ref.index, 1);
}

TEST(SourceRef, HighIndex)
{
  // 16-bit index supports values far beyond old 10-bit limit
  SourceRef ref = SourceRef_(SOURCE_TYPE_TELEMETRY, 65535);
  EXPECT_EQ(ref.type, SOURCE_TYPE_TELEMETRY);
  EXPECT_EQ(ref.index, 65535);
}

// ---- SwitchRef struct tests ----

TEST(SwitchRef, SizeIs32Bits)
{
  EXPECT_EQ(sizeof(SwitchRef), 4u);
}

TEST(SwitchRef, DefaultIsNone)
{
  SwitchRef ref = {};
  EXPECT_TRUE(ref.isNone());
  EXPECT_FALSE(ref.isInverted());
}

TEST(SwitchRef, InvertedFlag)
{
  SwitchRef ref = SwitchRef_(SWITCH_TYPE_LOGICAL, 5, SWITCH_FLAG_INVERTED);
  EXPECT_TRUE(ref.isInverted());
  EXPECT_EQ(ref.type, SWITCH_TYPE_LOGICAL);
  EXPECT_EQ(ref.index, 5);
}

TEST(SwitchRef, Equality)
{
  SwitchRef a = SwitchRef_(SWITCH_TYPE_SWITCH, 10);
  SwitchRef b = SwitchRef_(SWITCH_TYPE_SWITCH, 10);
  SwitchRef c = SwitchRef_(SWITCH_TYPE_LOGICAL, 10);

  EXPECT_EQ(a, b);
  EXPECT_NE(a, c);
}

// ---- ValueOrSource struct tests ----

TEST(ValueOrSource, SizeIs32Bits)
{
  EXPECT_EQ(sizeof(ValueOrSource), 4u);
}

TEST(ValueOrSource, NumericValue)
{
  ValueOrSource v = {};
  v.setNumeric(42);
  EXPECT_EQ(v.isSource, 0);
  EXPECT_EQ(v.numericValue(), 42);
}

TEST(ValueOrSource, NegativeNumericValue)
{
  ValueOrSource v = {};
  v.setNumeric(-100);
  EXPECT_EQ(v.isSource, 0);
  EXPECT_EQ(v.numericValue(), -100);
}

TEST(ValueOrSource, SourceReference)
{
  SourceRef src = SourceRef_(SOURCE_TYPE_GVAR, 3);
  ValueOrSource v = {};
  v.setSource(src);

  EXPECT_EQ(v.isSource, 1);
  EXPECT_EQ(v.srcType, SOURCE_TYPE_GVAR);
  EXPECT_EQ(v.value, 3);  // index stored in value

  SourceRef back = v.toSourceRef();
  EXPECT_EQ(back.type, SOURCE_TYPE_GVAR);
  EXPECT_EQ(back.index, 3);
}

TEST(ValueOrSource, TelemetrySourceReference)
{
  // Can hold telemetry sensor indices that overflow old 10-bit field
  SourceRef src = SourceRef_(SOURCE_TYPE_TELEMETRY, 240);  // sensor 80
  ValueOrSource v = {};
  v.setSource(src);

  EXPECT_EQ(v.isSource, 1);
  EXPECT_EQ(v.srcType, SOURCE_TYPE_TELEMETRY);
  EXPECT_EQ(v.value, 240);

  SourceRef back = v.toSourceRef();
  EXPECT_EQ(back.type, SOURCE_TYPE_TELEMETRY);
  EXPECT_EQ(back.index, 240);
}

TEST(ValueOrSource, Clear)
{
  ValueOrSource v = {};
  v.setSource(SourceRef_(SOURCE_TYPE_GVAR, 5));
  v.clear();
  EXPECT_EQ(v.value, 0);
  EXPECT_EQ(v.isSource, 0);
  EXPECT_EQ(v.srcType, 0);
}

TEST(ValueOrSource, SwitchBetweenModes)
{
  ValueOrSource v = {};

  // Start as numeric
  v.setNumeric(75);
  EXPECT_EQ(v.isSource, 0);
  EXPECT_EQ(v.numericValue(), 75);

  // Switch to source
  v.setSource(SourceRef_(SOURCE_TYPE_GVAR, 2));
  EXPECT_EQ(v.isSource, 1);
  EXPECT_EQ(v.srcType, SOURCE_TYPE_GVAR);

  // Switch back to numeric
  v.setNumeric(-50);
  EXPECT_EQ(v.isSource, 0);
  EXPECT_EQ(v.numericValue(), -50);
  EXPECT_EQ(v.srcType, 0);
}

// ---- A reference whose index is outside the list its type names ----

getvalue_t _getValue(const SourceRef& ref, bool* valid);
int32_t getSourceNumFieldValue(const ValueOrSource& vs, int16_t min, int16_t max);

TEST(SourceRefValidity, IndexInsideItsList)
{
  EXPECT_TRUE(sourceRefValid(SourceRef_(SOURCE_TYPE_NONE, 0)));
  EXPECT_TRUE(sourceRefValid(SourceRef_(SOURCE_TYPE_MAX, 0)));
  EXPECT_TRUE(sourceRefValid(SourceRef_(SOURCE_TYPE_INPUT, MAX_INPUTS - 1)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(SOURCE_TYPE_INPUT, MAX_INPUTS)));
  EXPECT_TRUE(sourceRefValid(SourceRef_(SOURCE_TYPE_CHANNEL, MAX_OUTPUT_CHANNELS - 1)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(SOURCE_TYPE_CHANNEL, MAX_OUTPUT_CHANNELS)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(SOURCE_TYPE_LOGICAL_SWITCH, MAX_LOGICAL_SWITCHES)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(SOURCE_TYPE_LOGICAL_SWITCH, 65535)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(SOURCE_TYPE_TRAINER, MAX_TRAINER_CHANNELS)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(SOURCE_TYPE_GVAR, MAX_GVARS)));
  EXPECT_TRUE(sourceRefValid(SourceRef_(SOURCE_TYPE_TIMER, MAX_TIMERS - 1)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(SOURCE_TYPE_TIMER, MAX_TIMERS)));
  EXPECT_TRUE(sourceRefValid(SourceRef_(SOURCE_TYPE_TELEMETRY, 3 * MAX_TELEMETRY_SENSORS - 1)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(SOURCE_TYPE_TELEMETRY, 3 * MAX_TELEMETRY_SENSORS)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(SOURCE_TYPE_TRIM, MAX_TRIMS)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(SOURCE_TYPE_HELI, 3)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(SOURCE_TYPE_LAST, 0)));
  EXPECT_FALSE(sourceRefValid(SourceRef_(200, 0)));

  EXPECT_TRUE(switchRefValid(SwitchRef_(SWITCH_TYPE_ON, 0)));
  EXPECT_TRUE(switchRefValid(SwitchRef_(SWITCH_TYPE_LOGICAL, MAX_LOGICAL_SWITCHES - 1)));
  EXPECT_FALSE(switchRefValid(SwitchRef_(SWITCH_TYPE_LOGICAL, MAX_LOGICAL_SWITCHES)));
  EXPECT_FALSE(switchRefValid(SwitchRef_(SWITCH_TYPE_LOGICAL, 65535)));
  EXPECT_FALSE(switchRefValid(SwitchRef_(SWITCH_TYPE_SWITCH, MAX_SWITCHES * 3)));
  EXPECT_FALSE(switchRefValid(SwitchRef_(SWITCH_TYPE_TRIM, MAX_TRIMS * 2)));
  EXPECT_FALSE(switchRefValid(SwitchRef_(SWITCH_TYPE_FLIGHT_MODE, MAX_FLIGHT_MODES)));
  EXPECT_FALSE(switchRefValid(SwitchRef_(SWITCH_TYPE_SENSOR, MAX_TELEMETRY_SENSORS)));
  EXPECT_FALSE(switchRefValid(SwitchRef_(SWITCH_TYPE_LAST, 0)));
}

// Reading the value of such a reference gives "no value", and such a switch
// is one that does not exist (off): nothing outside the lists is read.
TEST(SourceRefValidity, OutsideItsListReadsAsNothing)
{
  bool valid = true;
  EXPECT_EQ(_getValue(SourceRef_(SOURCE_TYPE_INPUT, 40000), &valid), 0);
  EXPECT_FALSE(valid);
  valid = true;
  EXPECT_EQ(_getValue(SourceRef_(SOURCE_TYPE_CHANNEL, MAX_OUTPUT_CHANNELS), &valid), 0);
  EXPECT_FALSE(valid);
  valid = true;
  EXPECT_EQ(_getValue(SourceRef_(SOURCE_TYPE_TIMER, 200), &valid), 0);
  EXPECT_FALSE(valid);

  EXPECT_FALSE(getSwitch(SwitchRef_(SWITCH_TYPE_LOGICAL, 999)));
  EXPECT_TRUE(getSwitch(SwitchRef_(SWITCH_TYPE_LOGICAL, 999, SWITCH_FLAG_INVERTED)));
  EXPECT_FALSE(getSwitch(SwitchRef_(SWITCH_TYPE_LOGICAL, 65535)));

  // a line weight taken from a GVar past the last one is 0
  ValueOrSource weight = {};
  weight.setSource(SourceRef_(SOURCE_TYPE_GVAR, 200));
  EXPECT_EQ(getSourceNumFieldValue(weight, -500, 500), 0);
}
