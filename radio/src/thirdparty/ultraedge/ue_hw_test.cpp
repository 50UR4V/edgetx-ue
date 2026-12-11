// SPDX-License-Identifier: GPL-2.0-only
// Host test for the hardware config page's pure parts (ue_hw.h, R-COMPANION-GAPS e). Not compiled into the firmware.
//   c++ -std=c++17 -Wall -Wextra -o /tmp/ue_hw_test ue_hw_test.cpp && /tmp/ue_hw_test
#include "ue_hw.h"
#include <cstdio>
#include <cstring>
using namespace uehw;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static void layout()
{
  // QX7: 4 sticks, 2 pots, 8 switch slots (SA..SH; SE, SG absent on the board are hidden by the firmware, not here)
  Row r{};
  CHECK(rowAt(0, 4, 2, 8, r) && r.kind == ROW_STICK_NAME && r.input == 0);
  CHECK(rowAt(3, 4, 2, 8, r) && r.kind == ROW_STICK_NAME && r.input == 3);
  CHECK(rowAt(4, 4, 2, 8, r) && r.kind == ROW_FLEX && r.input == 0 && r.field == FLEX_TYPE);
  CHECK(rowAt(5, 4, 2, 8, r) && r.kind == ROW_FLEX && r.input == 0 && r.field == FLEX_INVERT);
  CHECK(rowAt(6, 4, 2, 8, r) && r.kind == ROW_FLEX && r.input == 0 && r.field == FLEX_NAME);
  CHECK(rowAt(9, 4, 2, 8, r) && r.kind == ROW_FLEX && r.input == 1 && r.field == FLEX_NAME);
  CHECK(rowAt(10, 4, 2, 8, r) && r.kind == ROW_SWITCH_TYPE && r.input == 0);
  CHECK(rowAt(17, 4, 2, 8, r) && r.kind == ROW_SWITCH_TYPE && r.input == 7);
  CHECK(!rowAt(18, 4, 2, 8, r));
  // no flex inputs: straight from sticks to switches; nothing at all: no rows
  CHECK(rowAt(4, 4, 0, 2, r) && r.kind == ROW_SWITCH_TYPE && r.input == 0);
  CHECK(!rowAt(0, 0, 0, 0, r));
  // the count of rows is sticks + 3 per flex + switches (X9D+: 4, 4, 8 → 24)
  uint16_t n = 0; while (rowAt(n, 4, 4, 8, r)) n++;
  CHECK(n == 24);
}

static void names()
{
  char out[4];
  CHECK(nameFromWrite((const uint8_t*)"Thr", 3, 3, out) && !strcmp(out, "Thr"));
  // shorter than before: zero-filled, so nothing of an older longer name is left
  memset(out, 'X', sizeof(out));
  CHECK(nameFromWrite((const uint8_t*)"A", 1, 3, out) && out[0] == 'A' && out[1] == 0 && out[2] == 0 && out[3] == 0);
  // trailing spaces / NULs dropped; empty clears
  CHECK(nameFromWrite((const uint8_t*)"Ab \0", 4, 3, out) && !strcmp(out, "Ab"));
  memset(out, 'X', sizeof(out));
  CHECK(nameFromWrite((const uint8_t*)"", 0, 3, out) && out[0] == 0 && out[3] == 0);
  CHECK(nameFromWrite((const uint8_t*)"   ", 3, 3, out) && out[0] == 0);
  // too long, or not printable: refused
  CHECK(!nameFromWrite((const uint8_t*)"Rudd", 4, 3, out));
  const uint8_t ctl[] = {'A', 0x07};
  CHECK(!nameFromWrite(ctl, 2, 3, out));
  const uint8_t hi[] = {'A', 0xC3};
  CHECK(!nameFromWrite(hi, 2, 3, out));
}

static void potsConfig()
{
  // 4 bits per input: type low 3, invert above; neighbours untouched
  uint64_t c = 0;
  c = potPack(c, 0, 2, false);   // S1 pot with detent
  c = potPack(c, 1, 4, true);    // S2 multipos, inverted (EdgeTX then clears the invert; the packing itself is raw)
  CHECK(c == 0xC2);
  CHECK(potType(c, 0) == 2 && !potInverted(c, 0));
  CHECK(potType(c, 1) == 4 && potInverted(c, 1));
  c = potPack(c, 1, 3, false);
  CHECK(c == 0x32);
  c = potPack(c, 7, 7, true);    // the last input of a 32-bit word
  CHECK(potType(c, 7) == 7 && potInverted(c, 7) && potType(c, 0) == 2);
  CHECK((c >> 28) == 0xF);
  c = potPack(c, 9, 1, true);    // beyond 32 bits (radios with a 64-bit potconfig_t)
  CHECK(potType(c, 9) == 1 && potInverted(c, 9) && potType(c, 7) == 7);
}

static void types()
{
  // no flex switches on this board (QX7, X9D+): everything but Switch
  for (uint8_t t = 0; t < FLEX_SWITCH; t++) CHECK(potTypeOffered(t, FLEX_NONE, 0, 0));
  CHECK(!potTypeOffered(FLEX_SWITCH, FLEX_NONE, 0, 0));
  CHECK(!potTypeOffered(FLEX_TYPE_COUNT, FLEX_NONE, 0, 0));
  // two flex switches: offered while one is free; an input already a Switch keeps it
  CHECK(potTypeOffered(FLEX_SWITCH, FLEX_NONE, 2, 1));
  CHECK(!potTypeOffered(FLEX_SWITCH, FLEX_NONE, 2, 2));
  CHECK(potTypeOffered(FLEX_SWITCH, FLEX_SWITCH, 2, 2));
}

int main()
{
  layout(); names(); potsConfig(); types();
  std::printf(fails ? "%d FAILED\n" : "all passed\n", fails);
  return fails ? 1 : 0;
}
