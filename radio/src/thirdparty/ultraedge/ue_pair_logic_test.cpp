// SPDX-License-Identifier: GPL-2.0-only
// Host test for R-BL-BONDSAFE's pair request (ue_pair_logic.h). Not compiled into the firmware.
//   c++ -std=c++17 -Wall -Wextra -o /tmp/ue_pair_logic_test ue_pair_logic_test.cpp && /tmp/ue_pair_logic_test
#include "ue_pair_logic.h"
#include <cstdio>
#include <cstring>
#include <initializer_list>
using namespace uepair;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

int main()
{
  // The wire byte: bits 7-6 action, bits 5-0 counter 1..63.
  CHECK(encode(ACT_OPEN, 1) == 0x41);
  CHECK(encode(ACT_FORGET, 1) == 0x81);
  CHECK(encode(ACT_OPEN, 63) == 0x7F);
  CHECK(encode(ACT_FORGET, 63) == 0xBF);
  CHECK(encode(ACT_NONE, 5) == 0);
  CHECK(encode(3, 5) == 0);
  CHECK(encode(ACT_OPEN, 0) == 0x41);   // never a zero counter on the wire

  // The counter: 1..63, wraps to 1, never 0.
  CHECK(nextCounter(0) == 1);
  CHECK(nextCounter(1) == 2);
  CHECK(nextCounter(62) == 63);
  CHECK(nextCounter(63) == 1);
  {
    Request r;
    CHECK(r.byte == 0 && r.counter == 0);   // boot: no request
    CHECK(r.request(ACT_OPEN) == 0x41);
    CHECK(r.request(ACT_OPEN) == 0x42);     // a second "Pair a phone" differs, so the module acts again
    CHECK(r.request(ACT_FORGET) == 0x83);   // one counter for both actions
    CHECK(r.request(ACT_NONE) == 0x83 && r.counter == 3);   // nothing else changes the byte
    uint8_t prev = r.byte;
    for (int i = 0; i < 200; ++i) {         // every request differs from the one before, and none is 0
      uint8_t b = r.request(i & 1 ? ACT_FORGET : ACT_OPEN);
      CHECK(b != 0 && b != prev && (b & REQ_COUNTER) != 0);
      CHECK((b & 0xC0) == (i & 1 ? REQ_FORGET : REQ_OPEN));
      prev = b;
    }
    Request w; w.counter = 63;
    CHECK(w.request(ACT_OPEN) == 0x41);     // 63 wraps to 1
  }

  // When the screen offers the actions: a BLE route in use, nothing pending, the module reachable.
  CHECK(offer(uebay::C_BAY, false, 0));
  CHECK(offer(uebay::C_BAY, false, 1));
  CHECK(offer(uebay::C_AUX, false, 1));
  CHECK(offer(uebay::C_AUX, false, 4));     // USB holds the companion: the module still reads LINK_RF
  CHECK(!offer(uebay::C_BAY, true, 1));     // a Connect change pending
  CHECK(!offer(uebay::C_USB, false, 0));
  CHECK(!offer(uebay::C_JOY, false, 0));
  CHECK(!offer(uebay::C_SD, false, 0));
  for (uint8_t s : { 2, 3, 5, 6, 11, 12, 13, 14 }) {   // armed, off, no C3 answer, other UE-HD, bay blocked
    CHECK(!offer(uebay::C_BAY, false, s));
    CHECK(!offer(uebay::C_AUX, false, s));
  }

  // The local 2-minute status.
  {
    Window w;
    CHECK(w.current(0) == ACT_NONE && w.secondsLeft(0) == 0);
    w.start(ACT_OPEN, 1000);
    CHECK(w.current(1000) == ACT_OPEN);
    CHECK(w.secondsLeft(1000) == 120);
    CHECK(w.secondsLeft(1001) == 120);      // rounded up
    CHECK(w.secondsLeft(1100) == 119);
    CHECK(w.secondsLeft(1000 + WINDOW_TICKS - 1) == 1);
    CHECK(w.current(1000 + WINDOW_TICKS) == ACT_NONE);
    CHECK(w.current(1000) == ACT_NONE);     // stays off once over
    w.start(ACT_FORGET, 0xFFFFFF00u);       // g_tmr10ms wraps
    CHECK(w.current(0x00000100u) == ACT_FORGET);
    CHECK(w.secondsLeft(0x00000100u) == 115);   // 512 ticks gone
    w.cancel();
    CHECK(w.current(0x00000100u) == ACT_NONE);
    // The new phone paired: the link was seen without a phone, then with one.
    w.start(ACT_OPEN, 0);
    w.phone(true);                          // the old phone still linked (it drops next)
    CHECK(w.current(10) == ACT_OPEN);
    w.phone(false);                         // dropped
    CHECK(w.current(20) == ACT_OPEN);
    w.phone(true);                          // the new phone
    CHECK(w.current(30) == ACT_NONE);
    w.start(ACT_FORGET, 0);                 // a fresh start forgets the earlier "apart"
    w.phone(true);
    CHECK(w.current(10) == ACT_FORGET);
  }

  // The B&W "Forget phones" confirmation.
  {
    Confirm c;
    CHECK(!c.active(0));
    CHECK(!c.press(100));                   // first ENTER asks
    CHECK(c.active(100 + CONFIRM_TICKS - 1));
    CHECK(c.press(200));                    // second ENTER does it
    CHECK(!c.active(200));
    CHECK(!c.press(300));
    CHECK(!c.press(300 + CONFIRM_TICKS));   // too late: asks again
    CHECK(c.cancel());                      // EXIT cancels
    CHECK(!c.cancel());                     // the next EXIT leaves
    CHECK(!c.press(5000));
    CHECK(c.press(5001));
  }

  char b[8];
  CHECK(!strcmp(mmss(b, 120), "2:00"));
  CHECK(!strcmp(mmss(b, 119), "1:59"));
  CHECK(!strcmp(mmss(b, 5), "0:05"));
  CHECK(!strcmp(mmss(b, 0), "0:00"));

  if (fails) { std::printf("%d FAILED\n", fails); return 1; }
  std::printf("ue_pair_logic_test: all passed\n");
  return 0;
}
