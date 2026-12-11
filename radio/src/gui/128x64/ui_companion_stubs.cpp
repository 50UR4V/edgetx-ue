/*
 * Copyright (C) 2026 Sourav Karmakar (UltraEdge)
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */
// UltraEdge companion UI mode (UI_COMPANION): minimal stubs for the native config-menu / view / voice
// symbols compiled out when the phone provides the UI. These satisfy link references from the kept
// boot / home / model-select path. Config menus & views are never entered in this mode, so empty
// definitions suffice for a size-measurement build (behaviour refinement is a follow-up).
#if defined(UI_COMPANION)

#include "edgetx.h"
#include "stamp.h"        // GIT_STR — the EdgeTX base commit (s38)
#include "hal/usb_driver.h"   // USB mode on the companion screen: get/setSelectedUsbMode, usbStop (s41, s43)
#include "serial.h"           // SP_VCP / serialStop for switching out of UltraEdge (serial) mode (s43)
#include "thirdparty/ultraedge/ue_version.h"   // UE_FW_VERSION/UE_GIT/UE_BUILD_DATE, written by build-fw.sh (s28, s38)
#include "gui/common/stdlcd/menus_common.h"
#include "translations/tts/tts.h"

// --- every removed screen lands HERE (owner field test 2026-10-12: the radio-menu key called a null handler and
// rebooted; model-select page keys / statistics / telemetry opened blank screens with no way out). One small
// screen that says where the settings are and always lets EXIT go back. ---
#if !defined(UE_USBNET)
// s61 -> s71 (owner D-BAY-5/6, 2026-11-11; every image since s71, not only the bay build): the title stays ULTRAEDGE; one
// "Connect:" line chooses where the app connects: USB UltraEdge / USB Joystick / USB SD card / BLE bay / BLE AUX, only
// the ones this radio has (BLE bay: bay build; BLE AUX: AUX1 in UltraEdge mode). [ENTER] moves the choice, shown as
// pending ("[USB SD card]", "Applies in 2 s, EXIT cancels"); it applies 2 s after the last ENTER, until power-off like
// s43 (s73, radio day F-1: switching at once dropped the app or handed the SD card to the phone mid-cycle). [EXIT]
// while pending keeps the mode in use; the next EXIT leaves. [ENTER long] saves what the line shows (USB default in
// the radio's own settings as s43 does, the wireless route in /UE/LINK.TXT). A USB cable always takes over from BLE (s52 arbitration). The decisions: ue_connect_ui.h.
// A USBNET build (s46, development only) keeps the s43/s46 "USB now:" screen below.
#include "thirdparty/ultraedge/ue_connect_ui.h"
#if defined(UE_AUXMOD)
  #define UE_SCREEN_VARIANT " companion auxmod"   // s60
#else
  #define UE_SCREEN_VARIANT " companion"
#endif
static const char* s_ueConnMsg = nullptr;   // one-shot note after ENTER long ("Saved")
// R-BL-BONDSAFE (owner 2026-11-26): while a BLE route (bay or AUX) is in use and the module hears the radio, a "Pair a
// phone  Forget phones" row appears under Default:. The roller (or UP/DOWN, +/-) moves between Connect and the two
// actions; ENTER on "Pair a phone" opens the module's pairing window for 2 min (phones kept); "Forget phones" asks
// first ("ENT again: forget phones", 5 s; EXIT cancels and stays). The status line then counts the 2 minutes down.
enum : uint8_t { UE_ROW_CONNECT = 0, UE_ROW_PAIR, UE_ROW_FORGET, UE_ROW_N };
static uint8_t s_ueRow = UE_ROW_CONNECT;
static uepair::Confirm s_ueForget;
#endif

void menuCompanionOnly(event_t event)
{
#if !defined(UE_USBNET)
  if (event == EVT_ENTRY || event == EVT_ENTRY_UP) {   // s73: a choice left pending by an earlier visit never applies
    ueconn::cancelPending();
    s_ueConnMsg = nullptr;
    s_ueRow = UE_ROW_CONNECT;
    s_ueForget.cancel();
  }
  if (event == EVT_KEY_BREAK(KEY_EXIT) || event == EVT_KEY_LONG(KEY_EXIT)) {
    killEvents(event);
    s_ueConnMsg = nullptr;
    if (event == EVT_KEY_BREAK(KEY_EXIT) && s_ueForget.cancel()) return;      // "Forget phones" not confirmed: stay
    if (event == EVT_KEY_BREAK(KEY_EXIT) && ueconn::cancelPending()) return;   // s73: keep the mode in use, stay here
    ueconn::cancelPending();
    s_ueForget.cancel();
    if (menuLevel > 0) popMenu(); else chainMenu(menuMainView);
    return;
  }
  // R-BL-BONDSAFE: the phone actions only while a BLE route is in use and the module hears the radio.
  const bool phones = ueconn::pairShown();
  if (!ueconn::pairOffered()) { s_ueRow = UE_ROW_CONNECT; s_ueForget.cancel(); }   // also while a Connect change waits
  else if (IS_NEXT_EVENT(event) || IS_PREVIOUS_EVENT(event)) {
    s_ueRow = (uint8_t)((s_ueRow + (IS_NEXT_EVENT(event) ? 1 : UE_ROW_N - 1)) % UE_ROW_N);
    s_ueForget.cancel();
    s_ueConnMsg = nullptr;
  }
  if (event == EVT_KEY_BREAK(KEY_ENTER)) {
    killEvents(event);
    s_ueConnMsg = nullptr;
    if (s_ueRow == UE_ROW_PAIR) ueconn::pairOpen();
    else if (s_ueRow == UE_ROW_FORGET) { if (s_ueForget.press(g_tmr10ms)) ueconn::pairForget(); }
    else ueconn::press();   // s73: moves the choice only; it applies after the pause
  }
  else if (event == EVT_KEY_LONG(KEY_ENTER)) {
    killEvents(event);
    if (s_ueRow == UE_ROW_CONNECT) s_ueConnMsg = ueconn::saveDefault();
  }
  ueconn::pendingTick();
  uint8_t now = ueconn::now(), shown = ueconn::shown(), saved = ueconn::saved();
  const char* pend = ueconn::pendingStatus("EXIT");
  // With the phone row the lines move up 2 px and the status line drops below it (7 px pitch, as before).
  const coord_t yC = phones ? 16 : 18, yD = phones ? 23 : 25, yS = phones ? 37 : 33, yI = phones ? 44 : 40,
                yG = phones ? 51 : 47, yH = phones ? 57 : 56;
  lcdDrawText(LCD_W / 2, 0, "ULTRAEDGE", CENTERED);
  lcdInvertLine(0);
  lcdDrawText(LCD_W / 2, 9, "Settings are in the app.", CENTERED | SMLSIZE);
  // s75 (F-7): the label and the value in the small font, like the Default: row, so "UltraEdge (Serial)" (81 px) fits
  // beside "Connect:" (36 px) on 128 px.
  lcdDrawText(2, yC, "Connect:", SMLSIZE);
  if (pend) {   // s73: pending = bracketed, not inverted
    char b[24] = "[";
    strncat(b, ueconn::NAME[shown], sizeof(b) - 3);
    strcat(b, "]");
    // s75: "[UltraEdge (Serial)]" (89 px) has no room for the brackets: shown bare, still not inverted
    lcdDrawText(LCD_W - 2, yC, getTextWidth(b, 0, SMLSIZE) <= LCD_W - 44 ? b : ueconn::NAME[shown], RIGHT | SMLSIZE);
  }
  else lcdDrawText(LCD_W - 2, yC, ueconn::NAME[now], RIGHT | (s_ueRow == UE_ROW_CONNECT ? INVERS : 0) | SMLSIZE);
  lcdDrawText(2, yD, "Default:", SMLSIZE);
  lcdDrawText(LCD_W - 2, yD, ueconn::NAME[saved], RIGHT | SMLSIZE);
  if (phones) {
    lcdDrawText(2, 30, "Pair a phone", SMLSIZE | (s_ueRow == UE_ROW_PAIR ? INVERS : 0));
    lcdDrawText(LCD_W - 2, 30, "Forget phones", RIGHT | SMLSIZE | (s_ueRow == UE_ROW_FORGET ? INVERS : 0));
  }
  // R-BAY-EXT-RF-OFF: "Ext RF set to None (kept)" / "Ext RF restored" / "Model live: link off first" for 5 s
  const char* note = ueconn::noteNow();
  // R-BL-BONDSAFE: "ENT again: forget phones" while asking, then the 2-minute status after an action
  const char* ask = s_ueForget.active(g_tmr10ms) ? "ENT again: forget phones" : nullptr;
  const char* pair = ueconn::pairStatus(true);
  lcdDrawText(LCD_W / 2, yS, pend ? pend : ask ? ask : s_ueConnMsg ? s_ueConnMsg : note ? note : pair ? pair : ueconn::status(now),
              CENTERED | SMLSIZE);
  // Identity (s28, s38) on two lines to make room for the status line.
  lcdDrawText(LCD_W / 2, yI, "UE " UE_FW_VERSION UE_SCREEN_VARIANT, CENTERED | SMLSIZE);
  lcdDrawText(LCD_W / 2, yG, UE_GIT " " UE_BUILD_DATE " " GIT_STR, CENTERED | SMLSIZE);
  lcdDrawText(LCD_W / 2, yH, s_ueRow == UE_ROW_PAIR ? "ENT pair a phone  EXIT" : s_ueRow == UE_ROW_FORGET ? "ENT forget phones  EXIT"
                                                                                  : "ENT next  long:save  EXIT", CENTERED | SMLSIZE);
#else
  if (event == EVT_KEY_BREAK(KEY_EXIT) || event == EVT_KEY_LONG(KEY_EXIT)) {
    killEvents(event);
    if (menuLevel > 0) popMenu(); else chainMenu(menuMainView);
    return;
  }
  // s41/s43 (owner 2026-10-24): USB mode is the one radio setting the phone can't fix (if it isn't UltraEdge the app
  // can't connect), and this build has no Radio Setup page. Flying days must not ask on every connect, and a simulator
  // session must still be easy:
  //   [ENTER]       switch the USB mode NOW (UltraEdge app → Simulator/joystick → SD card), until power-off;
  //   [ENTER long]  make the current mode the saved default.
  // "Ask" as the saved default means UltraEdge in companion builds (main.cpp, s43), so a fresh radio just works.
  static const char* const usbName[] = { "UltraEdge", "Simulator", "SD card", "UltraEdge" };   // by usbMode
  // this session's mode, else what the next plug-in starts, the active model's USB mode included (ue_usb_mode.h)
  int now = ueusb::now(getSelectedUsbMode(), g_model.usbMode, g_eeGeneral.USBMode, USB_MAX_MODE);
  if (event == EVT_KEY_BREAK(KEY_ENTER)) {
    killEvents(event);
    int next = (now == USB_SERIAL_MODE) ? USB_JOYSTICK_MODE : (now == USB_JOYSTICK_MODE) ? USB_MASS_STORAGE_MODE : USB_SERIAL_MODE;
    if (usbStarted()) {                 // restart USB in the new mode right away (handleUsbConnection starts it)
      if (getSelectedUsbMode() == USB_SERIAL_MODE) serialStop(SP_VCP);
      usbStop();
    }
    setSelectedUsbMode(next);
    now = next;
  }
  else if (event == EVT_KEY_LONG(KEY_ENTER)) {
    killEvents(event);
    g_eeGeneral.USBMode = (now == USB_SERIAL_MODE) ? USB_UNSELECTED_MODE : now;   // UltraEdge saved as "Ask" = default
    storageDirty(EE_GENERAL);
  }
  int saved = (g_eeGeneral.USBMode == USB_UNSELECTED_MODE) ? USB_SERIAL_MODE : g_eeGeneral.USBMode;
  lcdDrawText(LCD_W / 2, 0, "ULTRAEDGE", CENTERED);
  lcdInvertLine(0);
  lcdDrawText(LCD_W / 2, 9, "Settings are in the app.", CENTERED | SMLSIZE);
  lcdDrawText(2, 17, "USB now:");
  lcdDrawText(LCD_W - 2, 17, usbName[now & 3], RIGHT | INVERS);
  lcdDrawText(2, 25, "Default:", SMLSIZE);
  lcdDrawText(LCD_W - 2, 25, usbName[saved & 3], RIGHT | SMLSIZE);
  // This build has no Version page — show the same identity the Version page and the app show (s28, s38).
  lcdDrawText(LCD_W / 2, 33, "UE " UE_FW_VERSION " companion", CENTERED | SMLSIZE);
  lcdDrawText(LCD_W / 2, 40, "git " UE_GIT " " UE_BUILD_DATE, CENTERED | SMLSIZE);
  lcdDrawText(LCD_W / 2, 47, "EdgeTX " GIT_STR, CENTERED | SMLSIZE);
  lcdDrawText(LCD_W / 2, 56, "ENT switch  long:save  EXIT", CENTERED | SMLSIZE);
#endif
}

// Unfilled tab-table slots are null; menus_common.cpp maps any null handler to menuCompanionOnly in this build.
// --- config-menu entry points / tab tables (referenced by view_main.cpp / model_select.cpp / menus_common.cpp) ---
void menuModelSetup(event_t event) { menuCompanionOnly(event); }
#define UE_PAGE { menuCompanionOnly, nullptr }
const MenuHandler menuTabModel[MENU_MODEL_PAGES_COUNT] = { UE_PAGE };
const MenuHandler menuTabGeneral[MENU_RADIO_PAGES_COUNT] = { UE_PAGE };

// --- native views the home/main loop can jump to (the phone shows these) ---
void menuStatisticsView(event_t event) { menuCompanionOnly(event); }
void menuViewTelemetry(event_t event) { menuCompanionOnly(event); }
void showTelemScreen(uint8_t) {}

// --- calibration: phone-only in this build (owner, 2026-10-12). EdgeTX chains here at boot when the radio has
// never been calibrated; say where to do it and let EXIT continue to the home view (as stock EdgeTX allows). ---
void menuFirstCalib(event_t event)
{
  if (event == EVT_KEY_BREAK(KEY_EXIT)) { chainMenu(menuMainView); return; }
  lcdDrawText(LCD_W / 2, 0, "CALIBRATION NEEDED", CENTERED);
  lcdInvertLine(0);
  lcdDrawText(LCD_W / 2, 18, "Connect the phone and", CENTERED);
  lcdDrawText(LCD_W / 2, 28, "calibrate in UltraEdge:", CENTERED);
  lcdDrawText(LCD_W / 2, 38, "System > Calibration", CENTERED);
  lcdDrawText(LCD_W / 2, 54, "[EXIT] skip", CENTERED);
}
void menuRadioCalibration(event_t event) { menuFirstCalib(event); }

// --- model notes (text viewer) ---
void pushModelNotes() {}
void readModelNotes() {}

// --- shared menu copy/move state (defined in the removed menu_model.cpp; used by kept model_inputs/
// model_mixes). Never exercised in companion mode (those editors aren't entered). ---
uint8_t s_copyMode = 0;
int8_t  s_copySrcRow = 0;
int8_t  s_copyTgtOfs = 0;

// --- language packs: EN-only in companion mode (voice moves to the phone; TRANSLATIONS=EN anyway).
// The kept translations.cpp walks this null-terminated list. ---
const LanguagePack * const languagePacks[] = { &enLanguagePack, nullptr };

#endif // UI_COMPANION
