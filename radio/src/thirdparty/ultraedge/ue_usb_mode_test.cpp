// SPDX-License-Identifier: GPL-2.0-only
// Host test for ue_usb_mode.h (owner 2026-12-10: a Storage model must not trap a companion radio in SD card mode).
#include "ue_usb_mode.h"
#include <cstdio>

using namespace ueusb;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

int main()
{
  // model Global follows the radio
  CHECK(modelMode(MODEL_GLOBAL, UNSELECTED, SERIAL) == UNSELECTED);
  CHECK(modelMode(MODEL_GLOBAL, JOYSTICK, SERIAL) == JOYSTICK);
  // model Ask / Joystick / Serial win, as stock
  CHECK(modelMode(1, SERIAL, SERIAL) == UNSELECTED);
  CHECK(modelMode(2, UNSELECTED, SERIAL) == JOYSTICK);
  CHECK(modelMode(4, UNSELECTED, SERIAL) == SERIAL);
  // model Storage falls back to the radio's setting (the trap)
  CHECK(modelMode(MODEL_STORAGE, UNSELECTED, SERIAL) == UNSELECTED);
  CHECK(modelMode(MODEL_STORAGE, JOYSTICK, SERIAL) == JOYSTICK);
  CHECK(modelMode(MODEL_STORAGE, STORAGE, SERIAL) == STORAGE);   // the pilot's own radio setting still counts
  // serial on a target without USB serial
  CHECK(modelMode(4, UNSELECTED, STORAGE) == UNSELECTED);
  // "USB now": the session's mode, else the next plug's, Ask = UltraEdge
  CHECK(now(JOYSTICK, 4, SERIAL, SERIAL) == JOYSTICK);
  CHECK(now(UNSELECTED, 2, UNSELECTED, SERIAL) == JOYSTICK);       // a Joystick model shows Joystick, not UltraEdge
  CHECK(now(UNSELECTED, MODEL_STORAGE, UNSELECTED, SERIAL) == SERIAL);
  CHECK(now(UNSELECTED, MODEL_GLOBAL, UNSELECTED, SERIAL) == SERIAL);
  std::printf(fails ? "%d FAILED\n" : "usb mode: all OK\n", fails);
  return fails ? 1 : 0;
}
