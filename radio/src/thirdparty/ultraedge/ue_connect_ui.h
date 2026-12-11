// SPDX-License-Identifier: GPL-2.0-only
// s71 (owner D-BAY-5/6, 2026-11-11; docs/analysis/WIRELESS-BAY-MODULE.md §4): the agreed ULTRAEDGE screen in EVERY image.
// One "Connect:" choice cycles USB UltraEdge -> USB Joystick -> USB SD card -> BLE bay -> BLE AUX, showing only what this
// radio has (BLE bay: a bay build; BLE AUX: AUX1 in UltraEdge mode), a saved default, and a status line. Shared by the
// B&W companion screen (gui/128x64/ui_companion_stubs.cpp) and the colour page (gui/colorlcd/radio/radio_setup.cpp,
// SYS › Radio settings › UltraEdge). s73: a choice applies only after a 2 s pause (EXIT cancels), never straight from
// a key. Main (menus/UI) task only. The pure choices are ue_bay_logic.h (host-tested).
// One holder of the companion stream (s52): a USB cable in UltraEdge mode takes over from BLE; unplugging returns to the
// chosen BLE route. USB Network (s46, UE_USBNET) keeps its own screen; release images are built USBNET=OFF.
#pragma once
#include "edgetx.h"
#include "hal/usb_driver.h"
#include "ue_usb_mode.h"
#include "serial.h"
#include "ue_bay_logic.h"
#include "ue_pair_logic.h"

#if defined(UE_AUXLINK)
extern "C" uint8_t ueRouteGet();
extern "C" uint8_t ueRouteSavedGet();
extern "C" bool ueRouteSet(uint8_t r, bool save);
extern "C" bool ueRouteSave(uint8_t r);   // s73: write /UE/LINK.TXT only (a pending choice saved as Default)
extern "C" bool ueAuxAvailable();
extern "C" uint8_t ueWirelessStatus();
extern "C" void uePairRequest(uint8_t action);   // R-BL-BONDSAFE: 1 = open the pairing window, 2 = forget phones
#if defined(UE_BAYLINK)   // R-BAY-EXT-RF-OFF: companion_emit.cpp
extern "C" uint8_t ueBayRfEnterAction();
extern "C" uint8_t ueBayRfLeaveAction();
extern "C" bool ueBayRfOff();
extern "C" bool ueBayRfRestore();
extern "C" void ueBayRfDrop();
#endif
#else   // no wireless transport in this build: the three USB choices only
static inline uint8_t ueRouteGet() { return uebay::ROUTE_USB; }
static inline uint8_t ueRouteSavedGet() { return uebay::ROUTE_USB; }
static inline bool ueRouteSet(uint8_t, bool) { return true; }
static inline bool ueRouteSave(uint8_t) { return true; }
static inline bool ueAuxAvailable() { return false; }
static inline uint8_t ueWirelessStatus() { return 3; }
static inline void uePairRequest(uint8_t) {}
#endif

namespace ueconn {
using namespace uebay;

#if defined(UE_BAYLINK)
static const bool BAY = true;
#else
static const bool BAY = false;
#endif
// s75 (F-7): the app's USB mode has the same name as in the USB popup and the Radio settings field.
static const char* const NAME[C_N] = { "UltraEdge (Serial)", "USB Joystick", "USB SD card", "BLE bay", "BLE AUX" };

inline bool auxAvail() { return ueAuxAvailable(); }
inline uint8_t usbKind(int m) { return m == USB_JOYSTICK_MODE ? USB_KIND_JOY : m == USB_MASS_STORAGE_MODE ? USB_KIND_SD : USB_KIND_SERIAL; }
inline int usbMode(uint8_t k) { return k == USB_KIND_JOY ? USB_JOYSTICK_MODE : k == USB_KIND_SD ? USB_MASS_STORAGE_MODE : USB_SERIAL_MODE; }

// "Ask" as the saved USB mode: UltraEdge in a companion build (main.cpp, s43); a full (colour) build asks on plug.
inline bool askOnPlug()
{
#if defined(UI_COMPANION)
  return false;
#else
  return getSelectedUsbMode() == USB_UNSELECTED_MODE && g_eeGeneral.USBMode == USB_UNSELECTED_MODE;
#endif
}
// This session's mode, else what the next plug-in starts, the active model's USB mode included (ue_usb_mode.h)
inline int usbNow()
{
  return ueusb::now(getSelectedUsbMode(), g_model.usbMode, g_eeGeneral.USBMode, USB_MAX_MODE);
}
inline uint8_t now() { return connOf(usbKind(usbNow()), ueRouteGet(), BAY, auxAvail()); }
inline uint8_t saved()
{
  int m = (g_eeGeneral.USBMode == USB_UNSELECTED_MODE) ? USB_SERIAL_MODE : g_eeGeneral.USBMode;
  return connOf(usbKind(m), ueRouteSavedGet(), BAY, auxAvail());
}
inline uint8_t next(uint8_t c) { return connNext(c, BAY, auxAvail()); }
inline bool available(uint8_t c) { return connAvailable(c, BAY, auxAvail()); }

// The USB mode for this session (until power-off, s43): restart USB in the new mode right away (handleUsbConnection).
inline void setUsbNow(int mode)
{
  if (getSelectedUsbMode() == mode) return;
  if (usbStarted()) {
    if (getSelectedUsbMode() == USB_SERIAL_MODE) serialStop(SP_VCP);
    usbStop();
  }
  setSelectedUsbMode(mode);
}
inline void applyChoice(uint8_t c)
{
  setUsbNow(usbMode(connUsb(c)));
  ueRouteSet(routeFor(c, ueRouteGet(), BAY, auxAvail()), false);
}

// R-BAY-EXT-RF-OFF: a short note for the status line (shown 5 s), and the question a colour radio asks in a dialog.
inline const char*& noteText() { static const char* n = nullptr; return n; }
inline uint32_t& noteAt() { static uint32_t t = 0; return t; }
inline void note(const char* s) { noteText() = s; noteAt() = g_tmr10ms; }
inline const char* noteNow() { return noteText() && (uint32_t)(g_tmr10ms - noteAt()) < 500 ? noteText() : nullptr; }
inline uint8_t& askKind() { static uint8_t a = 0; return a; }      // RF_ASK_OFF / RF_ASK_RESTORE, 0 = none
inline uint8_t& askConn() { static uint8_t c = C_N; return c; }    // the choice waiting for the answer

// Apply this choice now (s73: only from pendingTick(), after the pause; never straight from a key).
inline void choose(uint8_t c)
{
  if (!available(c)) return;
#if defined(UE_BAYLINK)
  const uint8_t cur = ueRouteGet(), to = routeFor(c, cur, BAY, auxAvail());
  if (to == ROUTE_BAY) {   // the model's External RF has the bay: set it to None (asked on colour), never while live
    switch (ueBayRfEnterAction()) {
      case RF_REFUSE_LIVE: note("Model live: link off first"); return;
      case RF_AUTO_OFF:
        if (!ueBayRfOff()) { note("Ext RF not changed"); return; }
        note("Ext RF set to None (kept)");
        break;
      case RF_ASK_OFF: askKind() = RF_ASK_OFF; askConn() = c; return;
      default: break;
    }
  } else if (cur == ROUTE_BAY) {   // leaving BLE bay: the kept External RF goes back (asked on colour)
    switch (ueBayRfLeaveAction()) {
      case RF_DROP_COPY: ueBayRfDrop(); break;
      case RF_AUTO_RESTORE: if (ueBayRfRestore()) note("Ext RF restored"); break;
      case RF_ASK_RESTORE: askKind() = RF_ASK_RESTORE; askConn() = c; return;
      default: break;
    }
  }
#endif
  applyChoice(c);
}
// The colour radio's answer to askKind(): Set to None / Cancel (entering), Restore / Keep off (leaving).
inline void answer(bool yes)
{
  const uint8_t a = askKind(), c = askConn();
  askKind() = 0; askConn() = C_N;
#if defined(UE_BAYLINK)
  if (a == RF_ASK_OFF) {
    if (!yes) return;   // the mode in use stays
    if (!ueBayRfOff()) { note("Ext RF not changed: model live or SD"); return; }
    note("External RF set to None (kept)");
    applyChoice(c);
  } else if (a == RF_ASK_RESTORE) {
    if (yes) { if (ueBayRfRestore()) note("External RF put back"); else note("External RF not put back: model live"); }
    else ueBayRfDrop();   // "Keep off": not offered again
    applyChoice(c);       // leaving BLE bay happens either way
  }
#else
  (void)a; (void)c; (void)yes;
#endif
}

// s73 (radio day F-1, owner 2026-11-15 "pick, then apply after a pause"): ENTER / a list pick only moves the choice;
// it shows as pending and applies uebay::PEND_TICKS (2 s) after the last ENTER; EXIT (RTN) cancels it and keeps the
// mode in use. The timing is uebay::ConnPending (pure, host-tested). One pending choice for the radio (one screen).
inline ConnPending& pending() { static ConnPending p; return p; }
inline bool isPending() { return pending().active(); }
// What the Connect: line shows: the pending choice, else the mode in use.
inline uint8_t shown() { return pending().shown(now()); }
inline void press() { pending().press(now(), BAY, auxAvail(), g_tmr10ms); }        // B&W ENTER
inline void pick(uint8_t c) { if (available(c)) pending().pick(c, now(), g_tmr10ms); }   // colour list pick
inline bool cancelPending() { return pending().cancel(); }                             // EXIT / RTN
inline void holdPending() { pending().hold(g_tmr10ms); }
// Every UI tick of the screen that shows it: apply the pending choice once its pause is over.
inline void pendingTick()
{
  uint8_t c = pending().due(g_tmr10ms);
  if (c < C_N) {
    TRACE("UE connect: apply %d after the pause", (int)c);
    choose(c);
  }
}
// "Applies in 2 s, EXIT cancels" (nullptr when nothing is pending).
inline const char* pendingStatus(const char* key)
{
  static char buf[40];
  if (!isPending()) return nullptr;
  uint8_t s = pending().secondsLeft(g_tmr10ms);
  return pendingText(buf, s ? s : 1, key);
}

// ENTER long: the choice on the Connect: line becomes the default. USB in the radio's own USB mode (companion:
// UltraEdge saved as "Ask", s43), the wireless route in /UE/LINK.TXT (radio-written, never radio.yml), only where a BLE
// choice is offered. s73: with a choice pending, ENTER long saves THAT choice (what the line shows) as the Default
// without applying it now: the pause restarts, it applies 2 s later like any ENTER, and EXIT still keeps the mode in
// use (the saved Default stays). Nothing ever applies straight from a key.
inline const char* saveDefault()
{
  bool pend = isPending();
  uint8_t c = shown();
  int m = usbMode(connUsb(c));
#if defined(UI_COMPANION)
  g_eeGeneral.USBMode = (m == USB_SERIAL_MODE) ? USB_UNSELECTED_MODE : m;
#else
  g_eeGeneral.USBMode = m;
#endif
  storageDirty(EE_GENERAL);
  if (pend) holdPending();
  bool aux = auxAvail();
  if (!routeSaveWanted(BAY, aux)) return "Saved";
  uint8_t r = routeFor(c, ueRouteGet(), BAY, aux);
  return (pend ? ueRouteSave(r) : ueRouteSet(r, true)) ? "Saved" : "SD card: not saved";
}

// R-BL-BONDSAFE (owner 2026-11-26, BAYLINK-PAIR-ANOTHER-CONTRACT.md §1): "Pair a phone" opens the Baylink module's
// pairing window for 2 minutes (the phones it knows are kept); "Forget phones" clears every phone on the module (it
// restarts, and with no phone left its window opens at start). Offered only while a BLE route (bay or AUX) is the
// connection in use and the module hears the radio (uepair::offer). The request rides in LINK_RF byte 3
// (companion_emit.cpp); the module sends no reply, so the status after it is a local 2-minute timer (uepair::Window).
// Main (menus/UI) task only.
inline uepair::Window& pairWindow() { static uepair::Window w; return w; }
inline bool pairOffered() { return uepair::offer(now(), isPending(), ueWirelessStatus()); }
// The B&W screen keeps the row on screen while a Connect change is pending (no jumping lines); the actions wait.
inline bool pairShown() { return uepair::offer(now(), false, ueWirelessStatus()); }
inline void pairOpen()
{
  uePairRequest(uepair::ACT_OPEN);
  pairWindow().start(uepair::ACT_OPEN, g_tmr10ms);
  TRACE("UE connect: pair a phone");
}
inline void pairForget()
{
  uePairRequest(uepair::ACT_FORGET);
  pairWindow().start(uepair::ACT_FORGET, g_tmr10ms);
  TRACE("UE connect: forget phones");
}
// Every UI tick of the screen: the status ends after 2 minutes, when the new phone links, or when the connection is no
// longer a BLE route. Returns the action whose status shows (uepair::ACT_NONE = none).
inline uint8_t pairTick()
{
  uepair::Window& w = pairWindow();
  const uint8_t c = now();
  if (c != C_BAY && c != C_AUX) w.cancel();
  w.phone(ueWirelessStatus() == 1);
  return w.current(g_tmr10ms);
}
// The status line after an action. Short (B&W, 128 px): "Pair open: pick UE-.. 1:59" / "Forgotten: pair in 1:59".
// Colour: "Pairing open (1:59): pick UE-..." / "Phones forgotten: pair in 1:59" (the Status column is ~260 px).
inline const char* pairStatus(bool shortText)
{
  static char buf[64];
  const uint8_t a = pairTick();
  if (a == uepair::ACT_NONE) return nullptr;
  char t[6];
  uepair::mmss(t, pairWindow().secondsLeft(g_tmr10ms));
  if (a == uepair::ACT_OPEN)
    snprintf(buf, sizeof(buf), shortText ? "Pair open: pick UE-.. %s" : "Pairing open (%s): pick UE-...", t);
  else
    snprintf(buf, sizeof(buf), shortText ? "Forgotten: pair in %s" : "Phones forgotten: pair in %s", t);
  return buf;
}

inline const char* status(uint8_t c)
{
  switch (c) {
    case C_JOY: return "USB: simulator";
    case C_SD:  return usbPlugged() ? "USB: SD card, radio paused" : "USB: SD card when plugged";
    case C_USB:
      if (askOnPlug()) return "USB: asks when plugged";
      return usbPlugged() ? "USB: app on cable" : "USB: plug in the cable";
    default: break;
  }
  bool bay = (c == C_BAY);
  switch (ueWirelessStatus()) {
    case 1:  return bay ? "Bay: phone linked" : "AUX1: phone linked";
    case 2:  return "Armed: link off (switch)";
    case 3:  return bay ? "Bay: starting" : "AUX1: not UltraEdge";
    case 4:  return "USB cable: app on USB";
    case 5:  return "Bay: no C3 answer";        // s62 (S.Port route): powered, polling, nothing answers yet
    case 6:  return "Bay C3: update it";        // s62: the C3 speaks another UE-HD version
    case 11: return "Bay used by model RF";
    case 12: return "Bay used by trainer";
    case 13: return "Bay port failed";
    case 14: return "Bay: internal RF on";      // s62: the QX7's internal module shares the S.Port UART
    default: return bay ? "Bay on, waiting for phone" : "AUX1 on, waiting for phone";
  }
}

}  // namespace ueconn
