// SPDX-License-Identifier: GPL-2.0-only
// Host test for CFG_GEN_RTC_NOW's text form (ue_clock.h). Not compiled into the firmware.
//   c++ -std=c++17 -Wall -Wextra -o /tmp/ue_clock_test ue_clock_test.cpp && /tmp/ue_clock_test
#include "ue_clock.h"
#include <cstdio>
#include <cstring>
using namespace ueclock;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static bool p(const char* s, Fields& f) { return parse((const uint8_t*)s, (uint8_t)strlen(s), f); }

int main()
{
  Fields f{};
  CHECK(p("2026-12-08 14:05:09", f));
  CHECK(f.year == 2026 && f.mon == 12 && f.day == 8 && f.hour == 14 && f.min == 5 && f.sec == 9);
  CHECK(p("2028-02-29 00:00:00", f));                 // leap day
  CHECK(!p("2027-02-29 00:00:00", f));                // not a leap year
  CHECK(!p("2100-02-29 00:00:00", f));                // out of range anyway
  CHECK(p("2000-01-01 23:59:59", f));
  CHECK(!p("1999-12-31 23:59:59", f));
  CHECK(!p("2026-13-01 00:00:00", f));
  CHECK(!p("2026-04-31 00:00:00", f));
  CHECK(!p("2026-00-10 00:00:00", f));
  CHECK(!p("2026-01-00 00:00:00", f));
  CHECK(!p("2026-01-01 24:00:00", f));
  CHECK(!p("2026-01-01 12:60:00", f));
  CHECK(!p("2026-01-01 12:00:60", f));
  CHECK(!p("2026-01-01T12:00:00", f));                // wrong separator
  CHECK(!p("2026-1-01 12:00:00", f));                 // short
  CHECK(!p("2026-01-01 12:00:000", f));               // long
  CHECK(!p("2026-01-01 12:0a:00", f));
  CHECK(!parse(nullptr, 0, f));

  char out[LEN + 1] = {};
  format(Fields{2026, 3, 7, 9, 4, 2}, out);
  CHECK(strcmp(out, "2026-03-07 09:04:02") == 0);
  Fields g{};
  CHECK(parse((const uint8_t*)out, LEN, g) && g.year == 2026 && g.mon == 3 && g.day == 7 && g.hour == 9 && g.min == 4 && g.sec == 2);

  if (fails) { std::printf("%d failure(s)\n", fails); return 1; }
  std::printf("ue_clock_test: all passed\n");
  return 0;
}
