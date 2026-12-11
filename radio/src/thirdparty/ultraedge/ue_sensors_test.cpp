// SPDX-License-Identifier: GPL-2.0-only
// Host test for the telemetry sensor rows and list-op rules (ue_sensors.h). Not compiled into the firmware.
//   c++ -std=c++17 -Wall -Wextra -I. -o /tmp/ue_sensors_test ue_sensors_test.cpp protocol.cpp && /tmp/ue_sensors_test
#include "ue_sensors.h"
#include <cstdio>
#include <initializer_list>

using namespace uesensors;
using namespace ultraedge;

static int fails = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static const uint8_t SUBS[] = { TE_LABEL, TE_UNIT, TE_PREC, TE_TYPE, TE_ID, TE_INSTANCE, TE_FORMULA, TE_PARAM1, TE_PARAM2,
                                TE_PARAM3, TE_PARAM4, TE_AUTOOFFSET, TE_ONLYPOS, TE_FILTER, TE_PERSISTENT, TE_LOGS };
static unsigned rows(const View& v)
{
  unsigned m = 0;
  for (unsigned i = 0; i < sizeof(SUBS); ++i) if (visible(SUBS[i], v)) m |= 1u << SUBS[i];
  return m;
}
static unsigned bits(std::initializer_list<uint8_t> subs) { unsigned m = 0; for (uint8_t s : subs) m |= 1u << s; return m; }

static void customSensors()
{
  View volts{ false, 0, 1 };   // A2 / RxBt: custom volts
  CHECK(rows(volts) == bits({ TE_LABEL, TE_TYPE, TE_ID, TE_INSTANCE, TE_UNIT, TE_PREC, TE_PARAM1, TE_PARAM2, TE_AUTOOFFSET,
                               TE_ONLYPOS, TE_FILTER, TE_LOGS }));
  CHECK(param(0, volts) == P_RATIO && param(1, volts) == P_OFFSET && param(2, volts) == P_NONE);
  View rpm{ false, 0, U_RPMS };
  CHECK(param(0, rpm) == P_BLADES && param(1, rpm) == P_MULTIPLIER);
  CHECK(!visible(TE_AUTOOFFSET, rpm) && visible(TE_FILTER, rpm));
  View gps{ false, 0, U_GPS };   // virtual unit: no unit / ratio / offset / checkboxes, precision not configurable
  CHECK(rows(gps) == bits({ TE_LABEL, TE_TYPE, TE_ID, TE_INSTANCE, TE_LOGS }));
  View cells{ false, 0, U_CELLS };   // Cels: precision only
  CHECK(rows(cells) == bits({ TE_LABEL, TE_TYPE, TE_ID, TE_INSTANCE, TE_PREC, TE_LOGS }));
  View fahr{ false, 0, U_FAHRENHEIT };
  CHECK(!visible(TE_PREC, fahr) && visible(TE_UNIT, fahr));
}

static void calculatedSensors()
{
  View add{ true, F_ADD, 1 };
  CHECK(rows(add) == bits({ TE_LABEL, TE_TYPE, TE_FORMULA, TE_UNIT, TE_PREC, TE_PARAM1, TE_PARAM2, TE_PARAM3, TE_PARAM4,
                             TE_AUTOOFFSET, TE_ONLYPOS, TE_FILTER, TE_PERSISTENT, TE_LOGS }));
  for (uint8_t n = 0; n < 4; ++n) CHECK(param(n, add) == P_SOURCE);
  View mul{ true, F_MULTIPLY, 1 };
  CHECK(param(0, mul) == P_SOURCE && param(1, mul) == P_SOURCE && param(2, mul) == P_NONE && param(3, mul) == P_NONE);
  View tot{ true, F_TOTALIZE, 14 };
  CHECK(param(0, tot) == P_SOURCE && param(1, tot) == P_NONE);
  View cell{ true, F_CELL, 1 };   // the formula set unit V
  CHECK(param(0, cell) == P_CELLS_SENSOR && param(1, cell) == P_CELL_INDEX && !visible(TE_UNIT, cell));
  CHECK(!visible(TE_AUTOOFFSET, cell) && !visible(TE_FILTER, cell) && visible(TE_PERSISTENT, cell));
  View dist{ true, F_DIST, 9 };
  CHECK(param(0, dist) == P_GPS_SENSOR && param(1, dist) == P_ALT_SENSOR && visible(TE_UNIT, dist) && !visible(TE_PREC, dist));
  View cons{ true, F_CONSUMPTION, 14 };
  CHECK(param(0, cons) == P_CURRENT_SENSOR && param(1, cons) == P_NONE);
}

static void encodings()
{
  int32_t mn, mx;
  paramRange(P_RATIO, 60, 69, mn, mx);  CHECK(mn == 0 && mx == 30000);
  paramRange(P_OFFSET, 60, 69, mn, mx); CHECK(mn == -30000 && mx == 30000);
  paramRange(P_BLADES, 60, 69, mn, mx); CHECK(mn == 1);
  paramRange(P_SOURCE, 60, 69, mn, mx); CHECK(mn == -69 && mx == 69);   // 60 sensors + 9 GVars
  paramRange(P_SOURCE, 40, 0, mn, mx);  CHECK(mn == -40 && mx == 40);   // no GVars
  paramRange(P_GPS_SENSOR, 40, 49, mn, mx); CHECK(mn == 0 && mx == 40);
  paramRange(P_CELL_INDEX, 40, 49, mn, mx); CHECK(mx == 10);
  CHECK(sourceShapeOk(0, 40, 9) && sourceShapeOk(-40, 40, 9) && sourceShapeOk(41, 40, 9) && sourceShapeOk(-49, 40, 9));
  CHECK(!sourceShapeOk(50, 40, 9) && !sourceShapeOk(41, 40, 0));
  CHECK(onFormula(F_CELL).set && onFormula(F_CELL).unit == 1 && onFormula(F_CELL).prec == 2);
  CHECK(onFormula(F_DIST).unit == 9 && onFormula(F_CONSUMPTION).unit == 14 && !onFormula(F_ADD).set);
  CHECK(onType(true).clearParams && !onType(false).clearParams);
}

static void listOps()
{
  bool slots[4] = { true, false, true, false };
  auto used = [&](uint16_t i) { return i < 4 && slots[i]; };
  CHECK(opCheck(LIST_APPEND, 0, 0, 4, used, 1) == 0);
  CHECK(opCheck(LIST_APPEND, 0, 1, 4, used, 1) == 0);
  CHECK(opCheck(LIST_APPEND, 0, 2, 4, used, 1) == NACK_OUT_OF_RANGE);   // only custom / calculated
  CHECK(opCheck(LIST_APPEND, 0, 0, 4, used, -1) == NACK_OUT_OF_RANGE);  // telemetry full
  CHECK(opCheck(LIST_COPY, 2, 0, 4, used, 1) == 0);
  CHECK(opCheck(LIST_COPY, 1, 0, 4, used, 1) == NACK_OUT_OF_RANGE);     // nothing to copy
  CHECK(opCheck(LIST_COPY, 0, 0, 4, used, -1) == NACK_OUT_OF_RANGE);
  CHECK(opCheck(LIST_DELETE, 3, 0, 4, used, 1) == 0 && opCheck(LIST_DELETE, 4, 0, 4, used, 1) == NACK_OUT_OF_RANGE);
  CHECK(opCheck(LIST_DELETE_ALL, 0, 0, 4, used, -1) == 0);
  CHECK(opCheck(LIST_INSERT, 0, 0, 4, used, 1) == NACK_BAD_TYPE && opCheck(LIST_INSERT_AFTER, 0, 0, 4, used, 1) == NACK_BAD_TYPE);
  CHECK(newLabel(false)[0] == '0' && newLabel(true)[0] == 'C');
}

int main()
{
  customSensors(); calculatedSensors(); encodings(); listOps();
  // the subs fit the per-sensor stride below the summary sub
  CHECK(TE_LOGS < SUB_SUMMARY && TE_LOGS <= 20);
  if (fails) { std::printf("%d of %d checks FAILED\n", fails, checks); return 1; }
  std::printf("ue_sensors: %d checks OK\n", checks);
  return 0;
}
