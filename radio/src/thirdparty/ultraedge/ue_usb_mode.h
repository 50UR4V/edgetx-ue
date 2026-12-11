// SPDX-License-Identifier: GPL-2.0-only
// The USB mode a plug-in will start, in a companion build (USB-MODEL-OVERRIDE-7956-2026-12-10, owner 2026-12-10).
//
// EdgeTX 3.x lets a model choose its own USB mode (#7956, ModelData.usbMode). A companion build keeps that, except
// SD card: a Storage model closes storage on every plug, the mono UI blocks every screen while in mass storage (so the
// UltraEdge screen's ENTER can't switch it back) and s43 keeps the mode until power-off, so the radio comes up as an
// SD card on every power-on and the app can't connect. A Storage model therefore falls back to the radio's setting.
// Joystick stays as the pilot chose it: one ENTER on the UltraEdge screen (or the Connect list) changes it.
//
// Plain numbers so the host test needs no EdgeTX headers:
//   usb modes (hal/usb_driver.h): 0 unselected ("Ask"), 1 joystick, 2 mass storage, 3 serial
//   model usbMode (dataconstants.h USBMODE_*): 0 global, 1 ask, 2 joystick, 3 storage, 4 serial
#pragma once
#include <stdint.h>

namespace ueusb {
static constexpr uint8_t UNSELECTED = 0, JOYSTICK = 1, STORAGE = 2, SERIAL = 3;
static constexpr uint8_t MODEL_GLOBAL = 0, MODEL_STORAGE = 3;

// The mode handleUsbConnection() starts on a plug-in with no mode selected yet (UNSELECTED = ask / UltraEdge).
inline uint8_t modelMode(uint8_t modelUsbMode, uint8_t radioUsbMode, uint8_t maxMode)
{
  uint8_t mode = (modelUsbMode == MODEL_GLOBAL || modelUsbMode == MODEL_STORAGE) ? radioUsbMode : (uint8_t)(modelUsbMode - 1);
  return mode > maxMode ? UNSELECTED : mode;
}

// What the UltraEdge screen and the Connect list show as "USB now": this session's mode, else what the next plug-in
// starts. In a companion build "Ask" is UltraEdge (s43).
inline uint8_t now(uint8_t selected, uint8_t modelUsbMode, uint8_t radioUsbMode, uint8_t maxMode)
{
  if (selected != UNSELECTED) return selected;
  uint8_t m = modelMode(modelUsbMode, radioUsbMode, maxMode);
  return m == UNSELECTED ? SERIAL : m;
}
}  // namespace ueusb
