// SPDX-License-Identifier: GPL-2.0-only
// R-BL-BONDSAFE (owner 2026-11-26, docs/analysis/BAYLINK-PAIR-ANOTHER-CONTRACT.md §1): the pure decisions of the
// ULTRAEDGE screen's "Pair a phone" / "Forget phones", kept free of EdgeTX headers so the host test
// (ue_pair_logic_test.cpp) checks exactly what the radio runs.
//   - LINK_RF (0xE0) byte 3, the pair request: 0 = none, else bits 7-6 = action (01 open the pairing window, 10 forget
//     every phone), bits 5-0 = a counter 1..63 (wraps to 1, never 0). The radio keeps sending the same byte; the module
//     acts only when it differs from the last one it saw (and never on the first frame after it starts).
//   - When the screen offers the two actions, and the local status line after one (the radio gets no reply from the
//     module: a 120 s local timer, the module's CONFIG_UE_PAIR_WINDOW_S).
#pragma once
#include <stdint.h>
#include "ue_bay_logic.h"

namespace uepair {

enum Action : uint8_t { ACT_NONE = 0, ACT_OPEN = 1, ACT_FORGET = 2 };
static const uint8_t REQ_OPEN = 0x40, REQ_FORGET = 0x80, REQ_COUNTER = 0x3F;

// The counter after c: 1..63, wraps to 1 (0 means "no request" on the wire, so it is never used).
inline uint8_t nextCounter(uint8_t c) { return (uint8_t)((c & REQ_COUNTER) >= REQ_COUNTER ? 1 : (c & REQ_COUNTER) + 1); }
// LINK_RF byte 3 for this action and counter (0 for an unknown action).
inline uint8_t encode(uint8_t action, uint8_t counter)
{
  uint8_t n = counter & REQ_COUNTER;
  if (!n) n = 1;
  return action == ACT_OPEN ? (uint8_t)(REQ_OPEN | n) : action == ACT_FORGET ? (uint8_t)(REQ_FORGET | n) : 0;
}

// The radio's side of byte 3: the value sent in every LINK_RF. request() bumps the counter and returns the new byte;
// it changes on every request, so the frame goes out at once and the module acts on it.
struct Request {
  uint8_t counter = 0;   // 0 = nothing requested since boot
  uint8_t byte = 0;      // LINK_RF byte 3
  uint8_t request(uint8_t action)
  {
    if (action != ACT_OPEN && action != ACT_FORGET) return byte;
    counter = nextCounter(counter);
    byte = encode(action, counter);
    return byte;
  }
};

// The screen offers the two actions only when a BLE route (bay or AUX) is the connection in use, no Connect change is
// pending, and the module is reachable: ueWirelessStatus() 0 (on, no phone), 1 (phone linked) or 4 (USB cable holds the
// companion; the module is still powered and still reads LINK_RF). Armed (2), port off (3), no C3 answer (5), other
// UE-HD (6) and the bay blocks (11-14): the module would not hear the request (or would only record it as its first).
inline bool offer(uint8_t connNow, bool connPending, uint8_t wirelessStatus)
{
  if (connPending) return false;
  if (connNow != uebay::C_BAY && connNow != uebay::C_AUX) return false;
  return wirelessStatus == 0 || wirelessStatus == 1 || wirelessStatus == 4;
}

// 120 s in 10 ms ticks (g_tmr10ms): the module's pairing window (CONFIG_UE_PAIR_WINDOW_S). After "Forget phones" the
// module restarts with no phone, and the window opens at its start: the same 2 minutes.
static const uint32_t WINDOW_TICKS = 12000;
// "Forget phones" on the B&W screen: the second ENTER within this time does it (5 s); EXIT or anything else cancels.
static const uint32_t CONFIRM_TICKS = 500;

// The local status after an action, shown for WINDOW_TICKS (or until the pilot leaves the BLE route: cancel()).
// Not tied to offer(): after "Forget phones" the module restarts and the bay status blips to "no C3 answer".
struct Window {
  uint8_t kind = ACT_NONE;
  uint32_t at = 0;
  bool apart = false;   // the link was seen without a phone since start (the old phone dropped / the module restarted)
  void start(uint8_t action, uint32_t t) { kind = action; at = t; apart = false; }
  void cancel() { kind = ACT_NONE; }
  // Every UI tick: a phone linked again after the link was seen without one = the new phone paired; the window
  // closes on the module (its first new bond), so the status ends early.
  void phone(bool linked)
  {
    if (kind == ACT_NONE) return;
    if (!linked) apart = true;
    else if (apart) kind = ACT_NONE;
  }
  // The action whose status shows now (ACT_NONE once the 2 minutes are over; it then stays off).
  uint8_t current(uint32_t t)
  {
    if (kind != ACT_NONE && (uint32_t)(t - at) >= WINDOW_TICKS) kind = ACT_NONE;
    return kind;
  }
  // Whole seconds left, rounded up (0 = nothing shown).
  uint16_t secondsLeft(uint32_t t)
  {
    if (current(t) == ACT_NONE) return 0;
    return (uint16_t)((WINDOW_TICKS - (uint32_t)(t - at) + 99) / 100);
  }
};

// The B&W "Forget phones" confirmation: the first ENTER arms it, a second ENTER within CONFIRM_TICKS confirms.
struct Confirm {
  bool armed = false;
  uint32_t at = 0;
  bool active(uint32_t t)
  {
    if (armed && (uint32_t)(t - at) >= CONFIRM_TICKS) armed = false;
    return armed;
  }
  // ENTER on "Forget phones": true = do it now (the second ENTER); false = armed, asking.
  bool press(uint32_t t)
  {
    if (active(t)) { armed = false; return true; }
    armed = true; at = t;
    return false;
  }
  // EXIT, moving off the row, leaving the screen: true when it cancelled something (the screen then stays).
  bool cancel() { bool was = armed; armed = false; return was; }
};

// "m:ss" into buf (>= 5 bytes) for the countdown, e.g. 119 -> "1:59".
inline const char* mmss(char* buf, uint16_t s)
{
  uint16_t m = s / 60, r = s % 60;
  char* p = buf;
  if (m > 9) m = 9;
  *p++ = (char)('0' + m); *p++ = ':'; *p++ = (char)('0' + r / 10); *p++ = (char)('0' + r % 10); *p = 0;
  return buf;
}

}  // namespace uepair
