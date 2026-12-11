// SPDX-License-Identifier: GPL-2.0-only
// CFG_GEN_RTC_NOW (R-RADIO-CLOCK): the radio's date and time as text on the wire, "YYYY-MM-DD HH:MM:SS".
// EdgeTX's Radio Setup sets the clock by hand; the companion firmware has no menu, so the app sends the phone's local
// time here. Pure functions, host-tested in ue_clock_test.cpp; the firmware calls them from companion_emit.cpp.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace ueclock {

static constexpr uint8_t LEN = 19;   // "2026-12-08 14:05:09"

struct Fields { int year, mon, day, hour, min, sec; };   // mon 1..12

static inline bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static inline int daysIn(int y, int m) {
  static const uint8_t d[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
  return (m == 2 && leap(y)) ? 29 : d[m - 1];
}

// Parse exactly LEN bytes. Years 2000..2099 (EdgeTX's own date editor range on B&W radios is wider, but a clock set
// from a phone outside it is a bug on the phone, not a wish). Returns false on any malformed or impossible date.
static inline bool parse(const uint8_t* s, uint8_t len, Fields& f) {
  if (len != LEN) return false;
  static const char shape[] = "dddd-dd-dd dd:dd:dd";
  for (uint8_t i = 0; i < LEN; ++i) {
    if (shape[i] == 'd') { if (s[i] < '0' || s[i] > '9') return false; }
    else if (s[i] != (uint8_t)shape[i]) return false;
  }
  auto n = [&](int at, int w) { int v = 0; for (int i = 0; i < w; ++i) v = v * 10 + (s[at + i] - '0'); return v; };
  f = { n(0, 4), n(5, 2), n(8, 2), n(11, 2), n(14, 2), n(17, 2) };
  if (f.year < 2000 || f.year > 2099 || f.mon < 1 || f.mon > 12) return false;
  if (f.day < 1 || f.day > daysIn(f.year, f.mon)) return false;
  return f.hour <= 23 && f.min <= 59 && f.sec <= 59;
}

// Format into out[LEN] (no terminator needed on the wire).
static inline void format(const Fields& f, char* out) {
  auto put = [&](int at, int w, int v) { for (int i = w - 1; i >= 0; --i) { out[at + i] = (char)('0' + v % 10); v /= 10; } };
  put(0, 4, f.year); out[4] = '-'; put(5, 2, f.mon); out[7] = '-'; put(8, 2, f.day); out[10] = ' ';
  put(11, 2, f.hour); out[13] = ':'; put(14, 2, f.min); out[16] = ':'; put(17, 2, f.sec);
}

}  // namespace ueclock
