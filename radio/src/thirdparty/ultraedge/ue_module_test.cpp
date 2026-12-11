// SPDX-License-Identifier: GPL-2.0-only
// Host test for the RF module detail rows and encodings (ue_module.h). Not compiled into the firmware.
//   c++ -std=c++17 -Wall -Wextra -I. -o /tmp/ue_module_test ue_module_test.cpp protocol.cpp && /tmp/ue_module_test
#include "ue_module.h"
#include <cstdio>
#include <initializer_list>

using namespace uemodule;
using namespace ultraedge;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static const uint8_t SUBS[] = { MOD_PROTO, MOD_SUBTYPE, MOD_RXNUM, MOD_POWER, MOD_OPTION, MOD_AUTOBIND, MOD_LOWPOWER,
                                MOD_PPM_FRAME, MOD_PPM_DELAY, MOD_PPM_POL };
// the rows a module shows, as a bit per SUBS entry
static unsigned rows(const ModView& v)
{
  unsigned m = 0;
  for (unsigned i = 0; i < sizeof(SUBS); ++i) if (visible(SUBS[i], v)) m |= 1u << i;
  return m;
}
static unsigned bits(std::initializer_list<uint8_t> subs)
{
  unsigned m = 0;
  for (uint8_t s : subs) for (unsigned i = 0; i < sizeof(SUBS); ++i) if (SUBS[i] == s) m |= 1u << i;
  return m;
}

static void visibilityPerType()
{
  ModView none{};
  CHECK(rows(none) == 0);
  ModView xjt{}; xjt.xjt = true; xjt.rxNum = true;                     // D16 / LR12
  CHECK(rows(xjt) == bits({MOD_SUBTYPE, MOD_RXNUM}));
  xjt.rxNum = false;                                                    // D8: no receiver number
  CHECK(rows(xjt) == bits({MOD_SUBTYPE}));
  ModView r9m{}; r9m.r9m = true; r9m.rxNum = true;
  CHECK(rows(r9m) == bits({MOD_SUBTYPE, MOD_RXNUM, MOD_POWER}));
  ModView ppm{}; ppm.ppm = true;
  CHECK(rows(ppm) == bits({MOD_SUBTYPE, MOD_PPM_FRAME, MOD_PPM_DELAY, MOD_PPM_POL}));
  ModView sbus{}; sbus.sbus = true;
  CHECK(rows(sbus) == bits({MOD_SUBTYPE}));
  ModView dsm{}; dsm.dsm2 = true; dsm.rxNum = true;
  CHECK(rows(dsm) == bits({MOD_SUBTYPE, MOD_RXNUM}));
  ModView crsf{}; crsf.rxNum = true;                                    // CRSF / ELRS: the receiver number only
  CHECK(rows(crsf) == bits({MOD_RXNUM}));
  ModView mm{}; mm.multi = mm.multiKnown = mm.multiHasSubtype = mm.rxNum = mm.optionTitle = true;
  CHECK(rows(mm) == bits({MOD_PROTO, MOD_SUBTYPE, MOD_RXNUM, MOD_LOWPOWER, MOD_OPTION, MOD_AUTOBIND}));
  mm.multiHasSubtype = false; mm.optionTitle = false;
  CHECK(rows(mm) == bits({MOD_PROTO, MOD_RXNUM, MOD_LOWPOWER, MOD_AUTOBIND}));
  mm.rxMulti = true;                                                    // a receiver protocol: no autobind
  CHECK(rows(mm) == bits({MOD_PROTO, MOD_RXNUM, MOD_LOWPOWER}));
  ModView unknown{}; unknown.multi = unknown.rxNum = true;              // a protocol the radio doesn't know
  CHECK(rows(unknown) == bits({MOD_PROTO, MOD_RXNUM}));
  CHECK(!visible(MOD_TYPE, mm) && !visible(14, mm) && !visible(15, mm));
}

static void ppmEncoding()
{
  CHECK(ppmFrameUs(0) == 22500 && ppmFrameUs(-20) == 12500 && ppmFrameUs(35) == 40000);
  CHECK(ppmDelayUs(0) == 300 && ppmDelayUs(-4) == 100 && ppmDelayUs(10) == 800);
  int8_t f = 99;
  CHECK(ppmFrameOf(22500, f) && f == 0);
  CHECK(ppmFrameOf(12500, f) && f == -20);
  CHECK(ppmFrameOf(40000, f) && f == 35);
  CHECK(!ppmFrameOf(12000, f) && !ppmFrameOf(40500, f) && !ppmFrameOf(22700, f));
  for (int v = -20; v <= 35; ++v) { int8_t o; CHECK(ppmFrameOf(ppmFrameUs((int8_t)v), o) && o == v); }
  int8_t d = 99;
  CHECK(ppmDelayOf(300, d) && d == 0);
  CHECK(ppmDelayOf(100, d) && d == -4);
  CHECK(!ppmDelayOf(50, d) && !ppmDelayOf(850, d) && !ppmDelayOf(310, d));
  for (int v = -4; v <= 10; ++v) { int8_t o; CHECK(ppmDelayOf(ppmDelayUs((int8_t)v), o) && o == v); }
}

static void r9mPower()
{
  CHECK(power(true, false).table == PWR_FCC && power(true, false).max == 3);
  CHECK(power(true, true).table == PWR_LITE_FCC && power(true, true).max == 0);
  CHECK(power(false, false).table == PWR_LBT && power(false, false).max == 3);
  CHECK(power(false, true).table == PWR_LITE_LBT && power(false, true).max == 2);
  // FCC: only a count above the maximum moves the range
  uint8_t s = 4; int8_t c = 0;
  powerChannels(true, 8, s, c); CHECK(s == 4 && c == 0);
  s = 4; c = 8; powerChannels(true, 0, s, c); CHECK(s == 0 && c == 0);
  // EU-LBT: always from channel 1, count clamped
  s = 4; c = 0; powerChannels(false, 8, s, c); CHECK(s == 0 && c == 0);
  s = 4; c = 8; powerChannels(false, 0, s, c); CHECK(s == 0 && c == 0);
}

static void multiOption()
{
  OptShape s = optShape(TITLE_NONE, false, false, -128, 127);
  CHECK(s.kind == OPT_NONE);
  int8_t o = 0;
  CHECK(!optStore(s, 0, 0, o));
  s = optShape(TITLE_RFPOWER, false, false, -128, 127);
  CHECK(s.kind == OPT_POWER && s.vmin == 0 && s.vmax == 15);
  CHECK(optStore(s, 15, 0, o) && o == 15 && !optStore(s, 16, 0, o));
  s = optShape(TITLE_TELEMETRY, false, false, 0, 3);                    // Bayang
  CHECK(s.kind == OPT_BAYANG && s.vmax == 3 && !optStore(s, 4, 0, o));
  s = optShape(TITLE_OTHER, true, false, 0, 70);                       // AFHDS2A servo rate
  CHECK(s.kind == OPT_AFHDS_HZ && s.vmin == 50 && s.vmax == 400);
  CHECK(optShow(s, 10) == 100);
  CHECK(optStore(s, 100, 0, o) && o == 10);
  CHECK(!optStore(s, 102, 0, o) && !optStore(s, 405, 0, o) && !optStore(s, 45, 0, o));
  s = optShape(TITLE_WBUS, false, false, -128, 127);
  CHECK(s.kind == OPT_WBUS && s.vmax == 1);
  s = optShape(TITLE_OTHER, false, true, 0, 1);                        // DSM2: bit 0 only, the clone / rate bits kept
  CHECK(s.kind == OPT_DSM_BIT0);
  CHECK(optShow(s, 0x07) == 1 && optShow(s, 0x06) == 0);
  CHECK(optStore(s, 1, 0x06, o) && o == 0x07);
  CHECK(optStore(s, 0, 0x07, o) && o == 0x06);
  s = optShape(TITLE_OTHER, false, false, 0, 1);
  CHECK(s.kind == OPT_BOOL);
  s = optShape(TITLE_OTHER, false, false, -128, 127);                  // RF tune etc.
  CHECK(s.kind == OPT_NUMBER && s.vmin == -128 && s.vmax == 127);
  CHECK(optStore(s, -128, 0, o) && o == -128 && optShow(s, -5) == -5 && !optStore(s, 128, 0, o));
}

static void servoRate()
{
  CHECK(servoRateShow(0x02) == 1 && servoRateShow(0x05) == 0);
  CHECK(servoRateStore(0x05, 1) == 0x07);
  CHECK(servoRateStore(0x07, 0) == 0x05);
}

int main()
{
  visibilityPerType();
  ppmEncoding();
  r9mPower();
  multiOption();
  servoRate();
  if (fails) { std::printf("%d failed\n", fails); return 1; }
  std::printf("ue_module: all OK\n");
  return 0;
}
