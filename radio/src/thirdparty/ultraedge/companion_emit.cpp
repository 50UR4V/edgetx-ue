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
/*
 * UltraEdge companion module (HW-3 emit + HW-4 bidirectional).
 *
 * When USB is in Serial (CDC) mode:
 *   - emits CHANNELS at ~10 Hz and an advertising HELLO (radio -> host);
 *   - receives host frames, runs the companion protocol Decoder + LinkManager;
 *   - replies HELLO_ACK to a host HELLO (link -> ATTACHED);
 *   - accepts a KEY only when ATTACHED (link-state gating), replying ACK; a KEY
 *     received while DETACHED is ignored — the on-hardware version of the
 *     "inputs inert until a companion is attached" safety rule.
 *
 * The receive callback runs in USB-interrupt context, so it only pushes bytes
 * into a lock-free single-producer/single-consumer ring; all protocol work runs
 * in ultraedgeCompanionTick() from per10ms() (main context). The control path is
 * never touched.
 */

#if defined(USB_COMPANION)

#include "edgetx.h"
#include "os/time.h"           // s27: time_get_ms() for the bounded TX-room wait
#include "hal/usb_driver.h"
#include "timers.h"                 // timersStates[] for the Home screen (docs/13)
#include "mixes.h"                  // insertMix/deleteMix for list edits (docs/13)
#include "curves.h"                 // curveAddress/getCurvePoints for the graph editor (docs/13)
#include "input_mapping.h"          // inputMappingConvertMode/GetThrottle — Home trim/stick slots (docs/13)
#include "strhelpers.h"             // getMainControlLabel — trainer stick names (Set 5)
#include "trainer.h"                // trainerInput[] — trainer calibration snapshot (Set 5)
#include "hal/adc_driver.h"         // ADC_MAIN_LH/LV/RV/RH physical stick slot indices (docs/13)
#include "hal/switch_driver.h"      // switchGetMaxSwitches / switchGetDefaultName — Set 3b switch naming
#include "pulses/pulses_common.h"   // setModuleMode (bind/range) — Set 3c
#include "storage/yaml/yaml_node.h" // YamlIdStr — reuse EdgeTX's own ModuleType table for authoritative labels
#include "telemetry/telemetry.h"    // telemetryItems[] + isTelemetryFieldAvailable (docs/15)
#include "telemetry/crossfire.h"    // MODULE_ADDRESS/COMMAND_ID — CRSF injection (ELRS tool, ADR-0021)
#include "crc.h"                    // crc8 / crc8_BA for the CRSF output frame
#include "audio.h"                  // AUDIO_FILENAME_MAXLEN + PLAY_* for the unified-audio tap (docs/ARCH §4)
#include "storage/sdcard_common.h"  // getModelPath — BULK model-file pull (docs/protocol §8)
#include "storage/sdcard_yaml.h"    // getModelNumberStr/MODELIDX_STRLEN — active model file (non-colorlcd)
#if defined(STORAGE_MODELSLIST)
#include "storage/modelslist.h"     // modelslist.getCurrentModel()->modelFilename (colorlcd)
#include "layout.h"                 // LayoutFactory — custom-screen teardown/reload on model SELECT (Set 6)
#include "mainwindow.h"             // MainWindow::instance()->enableWidgetRefresh — pause refresh during switch
#endif
#include "model_init.h"                       // s36: setModelDefaults (new blank model, mono)
#include "storage/yaml/yaml_tree_walker.h"   // s36: apply one global-function entry with EdgeTX's own YAML parser
#include "storage/yaml/yaml_parser.h"
#include "ue_clock.h"          // R-RADIO-CLOCK: CFG_GEN_RTC_NOW text form, host-tested (ue_clock_test.cpp)
#include "ue_trims.h"          // s68: the trim-op gate and the live-value keep, host-tested (ue_trims_test.cpp)
#include "ue_sensors.h"        // R-COMPANION-GAPS (c): which sensor rows EdgeTX shows (ue_sensors_test.cpp)
#include "ue_life.h"           // R1: the link layer's lifecycle, host-tested (ue_life_test.cpp)
#include "serial.h"            // R1: serialUltraEdgeOpen/Close (UE_AUXLINK)
#if __has_include("lifecycle.h")
#include "lifecycle.h"         // R4 (core): boot watchdog, stage record, safe mode, menus liveness
#define UE_HAS_CORE_LIFECYCLE 1
#endif
#include "storage/yaml/yaml_datastructs.h"
#include "protocol.h"
extern FIL g_oLogFile;              // s54: logs.cpp — the flight log being recorded must not be overwritten/deleted
#include "stamp.h"                  // s38: VERSION / GIT_STR — the EdgeTX base, for MSG_RADIO_INFO v2
#include "ue_version.h"             // s38: UE_FW_VERSION / UE_GIT / UE_BUILD_DATE / UE_BUILD_TIME (build-fw.sh)
#if defined(UI_COMPANION)
  #if defined(UE_AUXMOD)
    #define UE_STAMP_VARIANT " companion auxmod"   // s60 (ADR-0063): never offered to a stock QX7, and the reverse
  #else
    #define UE_STAMP_VARIANT " companion"
  #endif
#elif defined(UE_AUXMOD)
  #define UE_STAMP_VARIANT " auxmod"   // R-AUXMOD-ALL: a colour radio's AUXMOD image (X10 Express, self-build)
#else
  #define UE_STAMP_VARIANT ""
#endif

// ---------------------------------------------------------------------------
// UE_DEBUG_CRUMBS — power-off-surviving breadcrumbs for diagnosing the colorlcd
// (TX16S) shutdown. The companion tick runs in the menus task (systemMain, main.cpp; ADR-0020); we
// only set a RAM stage code there (cheap, no I/O) and flush it to the SD card
// from the MAIN task (ueCrumbFlush(), called from perMain) where FatFs is safe.
// Entirely compiled out unless -DUE_DEBUG_CRUMBS, so normal builds are unchanged.
// ---------------------------------------------------------------------------
#if defined(UE_DEBUG_CRUMBS)
volatile uint8_t ueCrumbStage = 0;   // last milestone reached in the companion path
volatile uint8_t ueCrumbMsg   = 0;   // last protocol message type dispatched in onFrame
#define UE_CRUMB(n)      do { ueCrumbStage = (uint8_t)(n); } while (0)
#define UE_CRUMB_MSG(t)  do { ueCrumbMsg   = (uint8_t)(t); } while (0)
extern "C" void ueCrumbFlush() {   // called from perMain() — MAIN task, SD-safe
  // High-water mark: each tick re-climbs 10..20, so only log when a NEW furthest stage is
  // reached. The trail ascends monotonically; its LAST line is where the firmware died.
  static uint8_t hiStage = 0, hiMsg = 0;
  uint8_t s = ueCrumbStage, mg = ueCrumbMsg;
  if (s <= hiStage && mg == hiMsg) return;
  if (s > hiStage) hiStage = s;
  hiMsg = mg;
  uint8_t lastStage = s, lastMsg = mg;
  FIL f;
  if (f_open(&f, "/uecrumb.txt", FA_OPEN_ALWAYS | FA_WRITE) != FR_OK) return;
  f_lseek(&f, f_size(&f));
  char line[48];
  int n = 0; const char* p = "stage=";
  while (*p) line[n++] = *p++;
  line[n++] = '0' + (lastStage / 100) % 10;
  line[n++] = '0' + (lastStage / 10) % 10;
  line[n++] = '0' + lastStage % 10;
  p = " msg=0x"; while (*p) line[n++] = *p++;
  const char* hex = "0123456789abcdef";
  line[n++] = hex[(lastMsg >> 4) & 0xF];
  line[n++] = hex[lastMsg & 0xF];
  line[n++] = '\n';
  UINT bw; f_write(&f, line, n, &bw); f_sync(&f); f_close(&f);
}
#else
#define UE_CRUMB(n)      do {} while (0)
#define UE_CRUMB_MSG(t)  do {} while (0)
#endif

extern void mixerTaskStop();
extern void mixerTaskLock();     // s55: hold the mixer while a special function entry is rewritten
extern void mixerTaskUnlock();
extern void mixerTaskStart();
extern uint8_t getCurvePoints(uint8_t index);   // curves.cpp (no header decl); docs/13

extern void usbSerialPutc(void*, uint8_t c);
extern void usbSerialSetReceiveDataCb(void*, void (*cb)(uint8_t*, uint32_t));
extern uint32_t usbSerialFreeSpace();   // bytes free in the CDC TX ring (docs/09)

#if defined(UE_AUXLINK)
// ---- s52 (ADR-0057, research): the companion on an AUX serial port ---------------------------------------------
// An ESP32-C3 on the port set to "UltraEdge" bridges the phone (WiFi/BLE) to this UART at 460800. The radio sees the
// same UE v4 frames as on USB. One transport carries the companion at a time (s_via); the tick arbitrates
// (ueAuxLinkTransport, below): USB first, never in the middle of a model push, a silent holder is released after 3 s.
static void* s_auxCtx = nullptr;
static const etx_serial_driver_t* s_auxDrv = nullptr;
// serial.cpp: serialSetCallBacks(UART_MODE_ULTRAEDGE, ctx, port) on init, (…, nullptr, …) on teardown (menus task).
#if defined(UE_BAYLINK)
// s61 (ADR-0064, prototype): the AUX serial port and the module bay both feed s52's transport. serial.cpp hands over
// the AUX port (s_ser*); the bay is claimed by the companion itself (s_bay*). ueRouteTick() picks which one is the
// "AUX" transport the s52 arbitration below sees (s_aux*), from the pilot's route (/UE/LINK.TXT, the Connect: line).
#include "hal/module_port.h"
#include "pulses/pulses.h"
#if !defined(HARDWARE_EXTERNAL_MODULE)
  #error "UE_BAYLINK needs an external module bay"
#endif
#if defined(UE_BAY_HD)
// s62 (ADR-0064 route B, owner approved UE-HD 2026-11-12): the link runs UE-HD (ue_hd.h, §2.5) on the one-wire S.Port
// pin. s52 sees a virtual serial driver; ueHdPump() runs the bus. s63 (owner 2026-11-13, route B only): the Pocket and
// Zorro run it too; their full-duplex bay USART (route A) stays unused unless UE_BAY_ROUTE_A.
  #if !defined(TELEMETRY_USART)
    #error "UE_BAY_HD is route B: it needs the bay's S.Port UART"
  #endif
  #include "ue_hd.h"
  #include "os/task.h"
  #include "os/sleep.h"
  #include "tasks.h"
#elif !defined(EXTMODULE_USART)
  #error "UE_BAYLINK route A needs a full-duplex external module USART (route B is UE_BAY_HD)"
#endif
#endif   // UE_BAYLINK
// s71 (owner D-BAY-5/6, every image): the route (USB / AUX, + bay in a bay build) is chosen on the Connect: line of the
// companion screen (B&W) or SYS › Radio settings › UltraEdge (colour). serial.cpp hands over the AUX port (s_ser*);
// ueRouteTick() decides whether it is the "AUX" transport s52's arbitration sees (s_aux*). No /UE/LINK.TXT = AUX: the
// s52/s59 behaviour before s61, unchanged on a radio whose pilot never touches the Connect: line.
#include "ue_bay_logic.h"      // the pure decisions, host-tested (ue_bay_logic_test.cpp)
static void* s_serCtx = nullptr;
static const etx_serial_driver_t* s_serDrv = nullptr;
extern "C" void ueAuxSetSerialDriver(void* ctx, const etx_serial_driver_t* drv) { s_serCtx = ctx; s_serDrv = ctx ? drv : nullptr; }
enum : uint8_t { UE_ROUTE_USB = 0, UE_ROUTE_AUX = 1, UE_ROUTE_BAY = 2 };
static uint8_t s_route = UE_ROUTE_AUX;        // this session (no LINK.TXT = AUX: the s52/s59 behaviour, unchanged)
static uint8_t s_routeSaved = UE_ROUTE_AUX;   // /UE/LINK.TXT
static bool    s_routeLoaded = false;
#if defined(UE_BAYLINK)
static etx_module_state_t* volatile s_bay = nullptr;   // read by the pulses hook (mixer task); written in the main task
static void* s_bayCtx = nullptr;
static const etx_serial_driver_t* s_bayDrv = nullptr;
static volatile bool s_bayYieldReq = false;   // the pulses hook wants the bay for the model's RF module
static uint8_t  s_bayBlock = 0;               // why the bay isn't ours: 0 = it is (or will be), 1 model RF, 2 trainer, 3 port init failed
static uint32_t s_bayRetryMs = 0;
#endif   // UE_BAYLINK
static void ueRouteLoad();
static void ueRouteTick();
extern "C" bool ueAuxLinkPresent()
{
  ueRouteLoad();
#if defined(UE_BAYLINK)
  if (s_route == UE_ROUTE_BAY) return true;
#endif
  return s_route == UE_ROUTE_AUX && s_serDrv != nullptr;
}
enum : uint8_t { UE_VIA_USB = 0, UE_VIA_AUX = 1 };
static uint8_t s_via = UE_VIA_USB;
// TX: our own ring, because the EdgeTX UART FIFO drops bytes silently when full and cannot report room. It is moved
// to the UART in chunks only when the previous chunk has gone out (DMA where the port has it, e.g. TX16S AUX1).
static const uint16_t AUX_TX_RING = 2048;
static uint8_t  s_auxTx[AUX_TX_RING];
static uint16_t s_auxTxHead = 0, s_auxTxTail = 0;
// 384 B per chunk: under the 512-slot UART FIFO (which holds one byte less) when the port has no TX DMA.
// s74 (radio day P-B1): in main SRAM (__DMA = .ram). On an STM32F407 radio (Pocket, Zorro) .bss is the 64 KB CCM,
// which the DMA controllers can't read, and this is the source of the TX DMA on ports that have one (bay USART6).
static uint8_t  s_auxStage[384] __DMA;
static uint32_t s_auxTxBytes = 0, s_auxRxBytes = 0;
static void auxFlush()
{
  if (!s_auxDrv || s_auxTxHead == s_auxTxTail) return;
  if (s_auxDrv->txCompleted && !s_auxDrv->txCompleted(s_auxCtx)) return;   // previous chunk still on the wire
  uint16_t n = 0;
  while (n < sizeof(s_auxStage) && s_auxTxTail != s_auxTxHead) {
    s_auxStage[n++] = s_auxTx[s_auxTxTail];
    s_auxTxTail = (uint16_t)((s_auxTxTail + 1) % AUX_TX_RING);
  }
  if (s_auxDrv->sendBuffer) s_auxDrv->sendBuffer(s_auxCtx, s_auxStage, n);
  else for (uint16_t i = 0; i < n; ++i) s_auxDrv->sendByte(s_auxCtx, s_auxStage[i]);
  s_auxTxBytes += n;
}
static void uePutc(uint8_t b)
{
  if (s_via != UE_VIA_AUX) { usbSerialPutc(nullptr, b); return; }
  uint16_t next = (uint16_t)((s_auxTxHead + 1) % AUX_TX_RING);
  if (next == s_auxTxTail) return;   // callers size every frame against ueTxFree() first (s27), so this never hits
  s_auxTx[s_auxTxHead] = b;
  s_auxTxHead = next;
}
static uint32_t ueTxFree()
{
  if (s_via != UE_VIA_AUX) return usbSerialFreeSpace();
  auxFlush();
  return (uint32_t)(AUX_TX_RING - 1 - (uint16_t)((s_auxTxHead + AUX_TX_RING - s_auxTxTail) % AUX_TX_RING));
}
#define UE_PUTC(b)   uePutc(b)
#define UE_TXFREE()  ueTxFree()
// ---- s59 (ADR-0062): AUX1 mode set from the app (CFG_GEN_AUX1_MODE) ------------------------------------------------
// The Pocket/Zorro companion builds have no SYS › Hardware menu, so the pilot turns the wireless port on from the app.
// Only Off <-> UltraEdge: another mode on AUX1 (trainer, telemetry, GPS…) is never overwritten. The radio saves its own
// settings (storageDirty); the port is re-opened 200 ms later from the tick, after the ACK has gone out, because
// switching the port the companion may be talking over would cut the ACK off. Menus task only (perMain), like SYS › Hardware.
#include "serial.h"
static bool uePushOpen();
static int8_t   s_aux1Apply = -1;   // pending serialInit(SP_AUX1, mode); -1 = none
static uint32_t s_aux1ApplyAt = 0;
static bool ueAux1Exists() { return serialGetPort(SP_AUX1) != nullptr; }
static uint8_t ueAux1ModeValue()
{
  int m = serialGetMode(SP_AUX1);
  return m == UART_MODE_NONE ? 0 : m == UART_MODE_ULTRAEDGE ? 1 : 2;
}
static uint8_t ueAux1ModeSet(uint8_t v)
{
  if (!ueAux1Exists()) return ultraedge::NACK_UNSUPPORTED;
  if (v > 1) return ultraedge::NACK_OUT_OF_RANGE;
  if (uePushOpen()) return ultraedge::NACK_PUSH_STATE;
  uint8_t now = ueAux1ModeValue();
  if (now == 2) return ultraedge::NACK_AUX_IN_USE;
  if (now == v) return 0;                                    // unchanged: nothing written
  int mode = v ? UART_MODE_ULTRAEDGE : UART_MODE_NONE;
  serialSetMode(SP_AUX1, mode);
  const etx_serial_port_t* port = serialGetPort(SP_AUX1);
  if (port && port->set_pwr) serialSetPower(SP_AUX1, v != 0);   // TX16S: the module runs on the port's switched 5 V
  storageDirty(EE_GENERAL);
  s_aux1Apply = (int8_t)mode; s_aux1ApplyAt = time_get_ms() + 200;
  return 0;
}
static void ueAux1ApplyTick()
{
  if (s_aux1Apply < 0 || (int32_t)(time_get_ms() - s_aux1ApplyAt) < 0) return;
  int mode = s_aux1Apply; s_aux1Apply = -1;
  serialInit(SP_AUX1, mode);
}
static uint32_t ueAuxModeCaps() { return ueAux1Exists() ? (uint32_t)ultraedge::CAP_AUX_MODE : 0u; }
#else
#define UE_PUTC(b)   usbSerialPutc(nullptr, (b))
#define UE_TXFREE()  usbSerialFreeSpace()
#endif

using namespace ultraedge;

// ue3x-sec (security review 2026-11-21, S-02): the rules for what arrives from the link live in ue3x_sec.h, where the
// native tests run them. Here: their inputs. [ue3x-sec]
#include "compat/ue3x_sec.h"   // ue3x-sec
#include "compat/ue3x_alerts.h"   // ue3x-alerts
#include "model_init.h"   // ue3x-sec: applyDefaultTemplate (a push that left no model to go back to)
// ue3x-sec (S-02): may a receiver be listening to this radio right now? Telemetry is coming in, or a module is binding
// or range-checking (owner 2026-11-21: not the stick position). While this is true the "dangerous few" requests are [ue3x-sec]
// refused with NACK_UNSAFE (ue3xsec::cfgRefusedWhileLive and the message handlers below). The one place that decides it.
static bool ueModuleBindOrRange()   // ue3x-sec: a module is binding or range-checking right now
{   // ue3x-sec
  for (uint8_t mod = 0; mod < NUM_MODULES; mod++)   // ue3x-sec
    if (moduleState[mod].mode == MODULE_MODE_BIND || moduleState[mod].mode == MODULE_MODE_RANGECHECK) return true;   // ue3x-sec
  return false;   // ue3x-sec
}   // ue3x-sec
static bool ueModelMayBeLive()   // ue3x-sec
{   // ue3x-sec
  return ue3xsec::modelMayBeLive(TELEMETRY_STREAMING(), ueModuleBindOrRange());   // ue3x-sec
}   // ue3x-sec

// ---- Config field registry --------------------------------------------------
// Typed-field access (docs/06-config-prd.md). Each field: a getter that fills a
// CONFIG_VALUE payload, and a validating setter. This list is the safety
// boundary — only model/radio SETTINGS, never the control path. Persistence uses
// EdgeTX's own storageDirty(), the same path the radio's menus use.

// R-COMPANION-GAPS (F): the value and row helpers (cfgValuePayload, v*, setStrField, RowDef, mk*) live in ue_cfg_core.h,
// shared with the per-area files ue_cfg_<area>.cpp; uecfg::areaOf (ue_cfg_route.h) sends each new id to its area.
#include "ue_cfg_core.h"

// Build a CONFIG_VALUE payload: [field_id(2), type(1), len(1), bytes...].   (R-COMPANION-GAPS F: no longer static,
// declared in ue_cfg_core.h for the area files; same code)
size_t cfgValuePayload(uint16_t id, uint8_t type, const uint8_t* data,
                              uint8_t len, uint8_t* out) {
  out[0] = (uint8_t)(id & 0xFF); out[1] = (uint8_t)(id >> 8);
  out[2] = type; out[3] = len;
  for (uint8_t i = 0; i < len; ++i) out[4 + i] = data[i];
  return 4 + len;
}

// ---- Outputs page: per-channel fields via channel-encoded field ids ---------
// id = CFG_OUT_BASE | (channel<<4) | subfield.  Value encoding:
//   reverse: bool
//   subtrim: int percent = offset/10  (offset stored in tenths, ±1000)
//   min:     int percent P; displayed_tenths = stored_min - 1000 => P = (stored-1000)/10, stored = P*10+1000  (P in -150..0)
//   max:     int percent P; displayed_tenths = stored_max + 1000 => P = (stored+1000)/10, stored = P*10-1000   (P in 0..150)
// Ranges are chosen so the 11-bit stored fields never overflow (validated in setter).
static inline uint8_t outChannel(uint16_t id) { return (uint8_t)((id >> 4) & 0xFF); }
static inline uint8_t outSub(uint16_t id)     { return (uint8_t)(id & 0x0F); }

void putI16(uint8_t* b, int16_t v) { b[0] = (uint8_t)(v & 0xFF); b[1] = (uint8_t)((uint16_t)v >> 8); }

size_t strTrim(const char* src, uint8_t cap, char* tmp) {
  uint8_t n = cap; for (uint8_t i = 0; i < cap; ++i) tmp[i] = src[i];
  while (n > 0 && (tmp[n-1] == ' ' || tmp[n-1] == '\0')) n--;
  return n;
}

static size_t cfgGetOutput(uint16_t id, uint8_t* out) {
  uint8_t ch = outChannel(id); uint8_t sub = outSub(id);
  if (ch >= OUT_CHANNELS) return 0;
  LimitData* ld = &g_model.limitData[ch];
  switch (sub) {
    case OUT_REVERSE: { uint8_t b = ld->revert ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case OUT_SUBTRIM: { int16_t p = (int16_t)(ue3xLimitToLegacy(ld->offset) / 10); uint8_t b[2]; putI16(b, p); return cfgValuePayload(id, T_I16, b, 2, out); }   // ue3x-arena
    case OUT_MIN:     { int16_t p = (int16_t)((ue3xLimitToLegacy(ld->min) - 1000) / 10); uint8_t b[2]; putI16(b, p); return cfgValuePayload(id, T_I16, b, 2, out); }   // ue3x-arena
    case OUT_MAX:     { int16_t p = (int16_t)((ue3xLimitToLegacy(ld->max) + 1000) / 10); uint8_t b[2]; putI16(b, p); return cfgValuePayload(id, T_I16, b, 2, out); }   // ue3x-arena
    case OUT_NAME:    { char tmp[LEN_CHANNEL_NAME]; size_t n = strTrim(ld->name, LEN_CHANNEL_NAME, tmp); return cfgValuePayload(id, T_STR, (const uint8_t*)tmp, (uint8_t)n, out); }
    case OUT_CURVE:   { int16_t v = (int16_t)ld->curve; uint8_t b[2]; putI16(b, v); return cfgValuePayload(id, T_I16, b, 2, out); }
    case OUT_PPMCENTER:{ int16_t v = (int16_t)(PPM_CENTER + ld->ppmCenter); uint8_t b[2]; putI16(b, v); return cfgValuePayload(id, T_I16, b, 2, out); }
    case OUT_SUBTRIMMODE:{ uint8_t b = ld->symetrical ? 1 : 0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    default: return 0;
  }
}

static uint8_t cfgSetOutput(uint16_t id, uint8_t type, const uint8_t* data, uint8_t len) {
  uint8_t ch = outChannel(id); uint8_t sub = outSub(id);
  if (ch >= OUT_CHANNELS) return NACK_UNKNOWN_FIELD;
  LimitData* ld = &g_model.limitData[ch];
  switch (sub) {
    case OUT_REVERSE: { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; ld->revert = data[0] ? 1 : 0; storageDirty(EE_MODEL); return 0; }
    case OUT_SUBTRIM: { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t p = (int16_t)(data[0] | (data[1] << 8)); if (p < -100 || p > 100) return NACK_OUT_OF_RANGE; ld->offset.setNumeric((int16_t)(p * 10)); storageDirty(EE_MODEL); return 0; }   // ue3x-arena
    case OUT_MIN:     { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t p = (int16_t)(data[0] | (data[1] << 8)); if (p < -150 || p > 0)   return NACK_OUT_OF_RANGE; ld->min.setNumeric((int16_t)(p * 10 + 1000)); storageDirty(EE_MODEL); return 0; }   // ue3x-arena
    case OUT_MAX:     { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t p = (int16_t)(data[0] | (data[1] << 8)); if (p < 0 || p > 150)    return NACK_OUT_OF_RANGE; ld->max.setNumeric((int16_t)(p * 10 - 1000)); storageDirty(EE_MODEL); return 0; }   // ue3x-arena
    case OUT_NAME:    { if (type != T_STR) return NACK_BAD_TYPE; if (len > LEN_CHANNEL_NAME) return NACK_BAD_LENGTH; for (uint8_t i=0;i<LEN_CHANNEL_NAME;++i) ld->name[i] = (i<len)?(char)data[i]:' '; storageDirty(EE_MODEL); return 0; }
    case OUT_CURVE:   { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v = (int16_t)(data[0] | (data[1] << 8)); if (v < -MAX_CURVES || v > MAX_CURVES) return NACK_OUT_OF_RANGE; ld->curve = (int8_t)v; storageDirty(EE_MODEL); return 0; }
    case OUT_PPMCENTER:{ if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v = (int16_t)(data[0] | (data[1] << 8)); int c = (int)v - PPM_CENTER; if (c < -500 || c > 500) return NACK_OUT_OF_RANGE; ld->ppmCenter = c; storageDirty(EE_MODEL); return 0; }
    case OUT_SUBTRIMMODE:{ if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 1) return NACK_OUT_OF_RANGE; ld->symetrical = data[0] ? 1 : 0; storageDirty(EE_MODEL); return 0; }
    default: return NACK_UNKNOWN_FIELD;
  }
}

// ---- Timer detail fields: id = CFG_TMR_BASE | (timer<<4) | TmrSub ------------
static inline uint8_t tmrIndex(uint16_t id) { return (uint8_t)((id >> 4) & 0x0F); }
static inline uint8_t tmrSub(uint16_t id)   { return (uint8_t)(id & 0x0F); }

static size_t cfgGetTimer(uint16_t id, uint8_t* out) {
  uint8_t k = tmrIndex(id); uint8_t sub = tmrSub(id);
  if (k >= NUM_TIMERS) return 0;
  TimerData* t = &g_model.timers[k];
  switch (sub) {
    case TMR_NAME:    { char tmp[LEN_TIMER_NAME]; size_t n = strTrim(t->name, LEN_TIMER_NAME, tmp); return cfgValuePayload(id, T_STR, (const uint8_t*)tmp, (uint8_t)n, out); }
    case TMR_MODE:    { uint8_t b = (uint8_t)(t->mode & 0x07); if (b>5) b=0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case TMR_START:   { uint16_t v = (uint16_t)t->start; uint8_t b[2] = {(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case TMR_MINBEEP: { uint8_t b = t->minuteBeep ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case TMR_COUNTDOWN:{ uint8_t b = (uint8_t)(t->countdownBeep & 0x03); return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case TMR_PERSIST: { uint8_t b = (uint8_t)(t->persistent & 0x03); if (b>2) b=0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case TMR_DIR:     { uint8_t b = t->showElapsed ? 1 : 0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case TMR_SWITCH:  { int16_t v = (int16_t)ue3xSwToWire(t->swtch) /* ue3x-arena */; uint8_t b[2] = {(uint8_t)(v&0xFF),(uint8_t)((uint16_t)v>>8)}; return cfgValuePayload(id, T_I16, b, 2, out); }   // s31
    default: return 0;
  }
}

// ---- Set 5 trainer per-channel mix: id = CFG_TRN_BASE | (channel<<4) | TrnSub ----
static inline uint8_t trnCh(uint16_t id)  { return (uint8_t)((id >> 4) & 0x0F); }
static inline uint8_t trnSub(uint16_t id) { return (uint8_t)(id & 0x0F); }
static size_t cfgGetTrainer(uint16_t id, uint8_t* out) {
  uint8_t ch = trnCh(id), sub = trnSub(id);
  if (ch >= 4) return 0;
  TrainerMix* m = &g_eeGeneral.trainer.mix[ch];
  switch (sub) {
    case TRN_SRC:    { uint8_t b = (uint8_t)(m->srcChn & 0x03); return cfgValuePayload(id, T_ENUM, &b, 1, out); }  // 0..3 = CH1..CH4
    case TRN_MUX:    { uint8_t b = (uint8_t)(m->mode & 0x03); if (b > 2) b = 0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case TRN_WEIGHT: { int16_t v = (int16_t)m->studWeight; uint8_t b[2] = {(uint8_t)(v&0xFF),(uint8_t)((v>>8)&0xFF)}; return cfgValuePayload(id, T_I16, b, 2, out); }
    default: return 0;
  }
}
static uint8_t cfgSetTrainer(uint16_t id, uint8_t type, const uint8_t* data, uint8_t len) {
  uint8_t ch = trnCh(id), sub = trnSub(id);
  if (ch >= 4) return NACK_UNKNOWN_FIELD;
  TrainerMix* m = &g_eeGeneral.trainer.mix[ch];
  switch (sub) {
    case TRN_SRC:    { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 3) return NACK_OUT_OF_RANGE; m->srcChn = data[0]; storageDirty(EE_GENERAL); return 0; }  // 0..3 = CH1..CH4
    case TRN_MUX:    { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 2) return NACK_OUT_OF_RANGE; m->mode = data[0]; storageDirty(EE_GENERAL); return 0; }
    case TRN_WEIGHT: { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v = (int16_t)(data[0]|(data[1]<<8)); if (v < -125 || v > 125) return NACK_OUT_OF_RANGE; m->studWeight = (int8_t)v; storageDirty(EE_GENERAL); return 0; }
    default: return NACK_UNKNOWN_FIELD;
  }
}
static uint8_t cfgSetTimer(uint16_t id, uint8_t type, const uint8_t* data, uint8_t len) {
  uint8_t k = tmrIndex(id); uint8_t sub = tmrSub(id);
  if (k >= NUM_TIMERS) return NACK_UNKNOWN_FIELD;
  TimerData* t = &g_model.timers[k];
  switch (sub) {
    case TMR_NAME:    { if (type != T_STR) return NACK_BAD_TYPE; if (len > LEN_TIMER_NAME) return NACK_BAD_LENGTH; for (uint8_t i=0;i<LEN_TIMER_NAME;++i) t->name[i] = (i<len)?(char)data[i]:' '; storageDirty(EE_MODEL); return 0; }
    case TMR_MODE:    { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 5) return NACK_OUT_OF_RANGE; t->mode = data[0]; storageDirty(EE_MODEL); return 0; }
    case TMR_START:   { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v = data[0]|(data[1]<<8); if (v > 3600) return NACK_OUT_OF_RANGE; t->start = v; storageDirty(EE_MODEL); return 0; }
    case TMR_MINBEEP: { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; t->minuteBeep = data[0] ? 1 : 0; storageDirty(EE_MODEL); return 0; }
    case TMR_COUNTDOWN:{ if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 3) return NACK_OUT_OF_RANGE; t->countdownBeep = data[0]; storageDirty(EE_MODEL); return 0; }
    case TMR_PERSIST: { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 2) return NACK_OUT_OF_RANGE; t->persistent = data[0]; storageDirty(EE_MODEL); return 0; }
    case TMR_DIR:     { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 1) return NACK_OUT_OF_RANGE; t->showElapsed = data[0] ? 1 : 0; storageDirty(EE_MODEL); return 0; }
    case TMR_SWITCH:  { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v = (int16_t)(data[0]|(data[1]<<8));   // s31: EdgeTX's timer switch range
                        if (v < SWSRC_FIRST_IN_MIXES || v > SWSRC_LAST_IN_MIXES) return NACK_OUT_OF_RANGE; t->swtch = ue3xSwFromWire(v); storageDirty(EE_MODEL); return 0; }   // ue3x-arena
    default: return NACK_UNKNOWN_FIELD;
  }
}

// ---- Per-item subsystems (docs/11) -----------------------------------------
// id = <BASE> + item*ITEM_STRIDE + sub. These are model SETTINGS / discrete
// references — never the mixer math itself. Inputs/Mixes expose Name + the
// discrete source/switch/curve/multiplex selectors; their weight/offset (which
// ride EdgeTX's source-value accessor and feed the control path) are deferred to
// the picker pass rather than written with an approximate mapping.
void putI16v(uint8_t* b, int16_t v) { b[0]=(uint8_t)(v&0xFF); b[1]=(uint8_t)((uint16_t)v>>8); }
size_t vI16(uint16_t id, int16_t v, uint8_t* out) { uint8_t b[2]; putI16v(b,v); return cfgValuePayload(id,T_I16,b,2,out); }
size_t vU16(uint16_t id, uint16_t v, uint8_t* out) { uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id,T_U16,b,2,out); }
size_t vBool(uint16_t id, uint8_t v, uint8_t* out) { uint8_t b=v?1:0; return cfgValuePayload(id,T_BOOL,&b,1,out); }
size_t vEnum(uint16_t id, uint8_t v, uint8_t* out) { return cfgValuePayload(id,T_ENUM,&v,1,out); }
size_t vStr(uint16_t id, const char* s, uint8_t cap, uint8_t* out) { char t[24]; uint8_t n=(uint8_t)strTrim(s,cap,t); return cfgValuePayload(id,T_STR,(const uint8_t*)t,n,out); }
uint8_t setStrField(char* dst, uint8_t cap, uint8_t type, const uint8_t* d, uint8_t len) {
  if (type!=T_STR) return NACK_BAD_TYPE; if (len>cap) return NACK_BAD_LENGTH;
  // NUL-pad, not space-pad (docs/40). EdgeTX stores these names NUL-terminated and its own consumers
  // rely on it: playCustomFunctionFile() copies the whole SF play.name field and appends ".wav", so a
  // space-padded name became "/SOUNDS/en/althld  .wav" — unresolvable on the phone AND a real radio.
  for (uint8_t i=0;i<cap;++i) dst[i]=(i<len)?(char)d[i]:'\0'; storageDirty(EE_MODEL); return 0; }
int16_t rdI16(const uint8_t* d){ return (int16_t)(d[0]|(d[1]<<8)); }

// ---- Weight/Offset (SourceNumVal fields) — control-path-adjacent, docs/13 -----
// Inputs/Mixes weight & offset are 11-bit SourceNumVal fields: a literal number,
// OR a source/gvar reference (isSource=1). We use EdgeTX's OWN authoritative
// conversions (datastructs_private.h) so the encoding can never drift:
//   read : sourceNumValToLuaInt(rawValue)  -> signed literal, or ±1024+idx for a ref
//   write: luaIntToSourceNumval(val)       -> packed 11-bit rawValue
// SAFETY: this pass edits LITERALS only. A write whose |value| >= 1024 would be a
// source/gvar reference — we NACK it rather than risk clobbering a linked weight.
// So a weight bound to a GVAR/source stays exactly as the radio set it.
static size_t vNumVal(uint16_t id, uint16_t rawValue, uint8_t* out) {
  int v = sourceNumValToLuaInt(rawValue);
  uint8_t b[2]; putI16v(b, (int16_t)v); return cfgValuePayload(id, T_I16, b, 2, out);
}
// Returns 0 and fills *raw on success; else a NACK reason. lo/hi bound the literal.
static uint8_t setNumVal(uint8_t t, const uint8_t* d, uint8_t len, int lo, int hi, uint16_t* raw) {
  if (t != T_I16 || len != 2) return NACK_BAD_TYPE;
  int v = rdI16(d);
  if (v <= -1024 || v >= 1024) return NACK_OUT_OF_RANGE;   // would be a source ref — refuse
  if (v < lo || v > hi) return NACK_OUT_OF_RANGE;
  *raw = luaIntToSourceNumval(v);
  return 0;
}

static uint8_t listUsedExpos();   // fwd decl: used-expo count for the Inputs list (docs/13)

// (itemOf, subOf: ue_cfg_core.h)

// ---- Inputs (ExpoData) ----
static size_t inGet(uint16_t id, uint8_t* out){ uint16_t i=itemOf(id,CFG_INPUT_BASE); if(i>=MAX_EXPOS) return 0; ExpoData* e=ue3xExpo((uint8_t)i);   // ue3x-arena
  switch(subOf(id,CFG_INPUT_BASE)){
    case IN_NAME:  return vStr(id,e->name,LEN_EXPOMIX_NAME,out);
    case IN_WEIGHT:return vNumVal(id,ue3xVosToRaw(e->weight),out);   // ue3x-arena
    case IN_OFFSET:return vNumVal(id,ue3xVosToRaw(e->offset),out);   // ue3x-arena
    case IN_SRC:   return vI16(id,(int16_t)ue3xSrcToWire(e->srcRaw),out);   // ue3x-arena
    case IN_SWITCH:return vI16(id,(int16_t)ue3xSwToWire(e->swtch),out);   // ue3x-arena
    case IN_CURVE: return vI16(id,(int16_t)ue3xCurveValToRaw(e->curve),out);   // ue3x-arena
    case IN_LINE_CH:return vU16(id,(uint16_t)e->chn,out);
    default: return 0; } }
static uint8_t inSet(uint16_t id, uint8_t t, const uint8_t* d, uint8_t len){ uint16_t i=itemOf(id,CFG_INPUT_BASE); if(i>=MAX_EXPOS) return NACK_UNKNOWN_FIELD; ExpoData* e=ue3xExpoW((uint8_t)i); if(!e) return NACK_OUT_OF_RANGE;   // ue3x-arena
  switch(subOf(id,CFG_INPUT_BASE)){
    case IN_NAME:  return setStrField(e->name,LEN_EXPOMIX_NAME,t,d,len);
    case IN_WEIGHT:{uint16_t raw; uint8_t rc=setNumVal(t,d,len,-100,100,&raw); if(rc)return rc; e->weight=ue3xVosFromRaw(raw); storageDirty(EE_MODEL); return 0;}   // ue3x-arena
    case IN_OFFSET:{uint16_t raw; uint8_t rc=setNumVal(t,d,len,-100,100,&raw); if(rc)return rc; e->offset=ue3xVosFromRaw(raw); storageDirty(EE_MODEL); return 0;}   // ue3x-arena
    case IN_SRC:   if(t!=T_I16||len!=2)return NACK_BAD_TYPE; e->srcRaw=ue3xSrcFromWire(rdI16(d)); storageDirty(EE_MODEL); return 0;   // ue3x-arena
    case IN_SWITCH:if(t!=T_I16||len!=2)return NACK_BAD_TYPE; e->swtch=ue3xSwFromWire(rdI16(d)); storageDirty(EE_MODEL); return 0;   // ue3x-arena
    case IN_CURVE: if(t!=T_I16||len!=2)return NACK_BAD_TYPE; ue3xCurveValFromRaw(e->curve,(uint16_t)rdI16(d)&0x7FF); storageDirty(EE_MODEL); return 0;   // ue3x-arena
    default: return NACK_UNKNOWN_FIELD; } }

// ---- Mixes (MixData) ----
static size_t mxGet(uint16_t id, uint8_t* out){ uint16_t i=itemOf(id,CFG_MIX_BASE); if(i>=MAX_MIXERS) return 0; MixData* m=ue3xMix((uint8_t)i);   // ue3x-arena
  switch(subOf(id,CFG_MIX_BASE)){
    case MX_NAME:  return vStr(id,m->name,LEN_EXPOMIX_NAME,out);
    case MX_WEIGHT:return vNumVal(id,ue3xVosToRaw(m->weight),out);   // ue3x-arena
    case MX_OFFSET:return vNumVal(id,ue3xVosToRaw(m->offset),out);   // ue3x-arena
    case MX_SRC:   return vI16(id,(int16_t)ue3xSrcToWire(m->srcRaw),out);   // ue3x-arena
    case MX_DESTCH:return vU16(id,(uint16_t)(m->destCh+1),out);
    case MX_SWITCH:return vI16(id,(int16_t)ue3xSwToWire(m->swtch),out);   // ue3x-arena
    case MX_MULT:  return vEnum(id,(uint8_t)m->mltpx,out);
    case MX_CURVE: return vI16(id,(int16_t)ue3xCurveValToRaw(m->curve),out);   // ue3x-arena
    default: return 0; } }
static uint8_t mxSet(uint16_t id, uint8_t t, const uint8_t* d, uint8_t len){ uint16_t i=itemOf(id,CFG_MIX_BASE); if(i>=MAX_MIXERS) return NACK_UNKNOWN_FIELD; MixData* m=ue3xMixW((uint8_t)i); if(!m) return NACK_OUT_OF_RANGE;   // ue3x-arena
  switch(subOf(id,CFG_MIX_BASE)){
    case MX_NAME:  return setStrField(m->name,LEN_EXPOMIX_NAME,t,d,len);
    case MX_WEIGHT:{uint16_t raw; uint8_t rc=setNumVal(t,d,len,MIX_WEIGHT_MIN,MIX_WEIGHT_MAX,&raw); if(rc)return rc; m->weight=ue3xVosFromRaw(raw); storageDirty(EE_MODEL); return 0;}   // ue3x-arena
    case MX_OFFSET:{uint16_t raw; uint8_t rc=setNumVal(t,d,len,MIX_OFFSET_MIN,MIX_OFFSET_MAX,&raw); if(rc)return rc; m->offset=ue3xVosFromRaw(raw); storageDirty(EE_MODEL); return 0;}   // ue3x-arena
    case MX_SRC:   if(t!=T_I16||len!=2)return NACK_BAD_TYPE; m->srcRaw=ue3xSrcFromWire(rdI16(d)); storageDirty(EE_MODEL); return 0;   // ue3x-arena
    case MX_DESTCH:if(t!=T_U16||len!=2)return NACK_BAD_TYPE;{uint16_t v=d[0]|(d[1]<<8); if(v<1||v>OUT_CHANNELS)return NACK_OUT_OF_RANGE; m->destCh=v-1;} storageDirty(EE_MODEL); return 0;
    case MX_SWITCH:if(t!=T_I16||len!=2)return NACK_BAD_TYPE; m->swtch=ue3xSwFromWire(rdI16(d)); storageDirty(EE_MODEL); return 0;   // ue3x-arena
    case MX_MULT:  if(t!=T_ENUM||len!=1)return NACK_BAD_TYPE; if(d[0]>2)return NACK_OUT_OF_RANGE; m->mltpx=d[0]; storageDirty(EE_MODEL); return 0;
    // s25 (ADR-0028/L2.2): MX_CURVE retired — it wrote a raw int16 into the 11-bit SourceNumVal. Curves are edited
    // through the model file now; the typed setter answers "unknown field".
    default: return NACK_UNKNOWN_FIELD; } }

// ---- Curves (CurveHeader) ----
static size_t cvGet(uint16_t id, uint8_t* out){ uint16_t i=itemOf(id,CFG_CURVE_BASE); if(i>=MAX_CURVES) return 0; CurveHeader* c=ue3xCurve((uint8_t)i);   // ue3x-arena
  switch(subOf(id,CFG_CURVE_BASE)){
    case CV_NAME:  return vStr(id,c->name,LEN_CURVE_NAME,out);
    case CV_TYPE:  return vEnum(id,(uint8_t)c->type,out);
    case CV_SMOOTH:return vBool(id,c->smooth,out);
    case CV_POINTS:return vI16(id,(int16_t)(c->points+5),out);
    default: {
      uint8_t sub=subOf(id,CFG_CURVE_BASE);
      if (sub>=CV_PT0 && sub<CV_PT0+MAX_POINTS_PER_CURVE) {   // curve point Y-value (docs/13)
        uint8_t pt=(uint8_t)(sub-CV_PT0); if (pt>=ue3xCurvePoints((uint8_t)i)) return 0;   // ue3x-arena
        return vI16(id,(int16_t)ue3xCurvePointY((uint8_t)i,pt),out);   // ue3x-arena
      }
      return 0; } } }
static uint8_t cvSet(uint16_t id, uint8_t t, const uint8_t* d, uint8_t len){ uint16_t i=itemOf(id,CFG_CURVE_BASE); if(i>=MAX_CURVES) return NACK_UNKNOWN_FIELD; CurveHeader* c=ue3xCurve((uint8_t)i);   // ue3x-arena: read view; the setters below take ue3xCurveW
  switch(subOf(id,CFG_CURVE_BASE)){
    case CV_NAME:  if(!(c=ue3xCurveW((uint8_t)i))) return NACK_OUT_OF_RANGE; return setStrField(c->name,LEN_CURVE_NAME,t,d,len);   // ue3x-arena
    // s25: CV_TYPE / CV_POINTS retired — changing type/count without EdgeTX moveCurve() shifted every later curve's
    // points (corruption). The app edits curves whole via the model file (CurveSet).
    case CV_TYPE: case CV_POINTS: return NACK_UNKNOWN_FIELD;
    case CV_SMOOTH:if(t!=T_BOOL||len!=1)return NACK_BAD_TYPE; if(!(c=ue3xCurveW((uint8_t)i))) return NACK_OUT_OF_RANGE; c->smooth=d[0]?1:0; storageDirty(EE_MODEL); return 0;   // ue3x-arena
    default: {
      uint8_t sub=subOf(id,CFG_CURVE_BASE);
      if (sub>=CV_PT0 && sub<CV_PT0+MAX_POINTS_PER_CURVE) {   // curve point Y-value (docs/13)
        uint8_t pt=(uint8_t)(sub-CV_PT0); if (pt>=ue3xCurvePoints((uint8_t)i)) return NACK_OUT_OF_RANGE;   // ue3x-arena
        if (t!=T_I16||len!=2) return NACK_BAD_TYPE;
        int16_t y=rdI16(d); if (y<-100||y>100) return NACK_OUT_OF_RANGE;
        if(!ue3xCurveW((uint8_t)i)) return NACK_OUT_OF_RANGE; curveAddress(i)[pt]=(int8_t)y; storageDirty(EE_MODEL); return 0;   // ue3x-arena
      }
      return NACK_UNKNOWN_FIELD; } } }

// ---- Logical switches (LogicalSwitchData) ----
static size_t lsGet(uint16_t id, uint8_t* out){ uint16_t i=itemOf(id,CFG_LS_BASE); if(i>=MAX_LOGICAL_SWITCHES) return 0; LogicalSwitchData* s=lswAddress((uint8_t)i);   // ue3x-arena
  switch(subOf(id,CFG_LS_BASE)){
    case LS_FUNC:    return vI16(id,(int16_t)s->func,out);
    case LS_V1:      return vI16(id,ue3xLsValToWire(s,false),out);   // ue3x-arena
    case LS_V2:      return vI16(id,ue3xLsValToWire(s,true),out);   // ue3x-arena
    case LS_V3:      return vI16(id,(int16_t)s->v3,out);
    case LS_AND:     return vI16(id,(int16_t)ue3xSwToWire(s->andsw),out);   // ue3x-arena
    case LS_DELAY:   return vU16(id,(uint16_t)s->delay,out);
    case LS_DURATION:return vU16(id,(uint16_t)s->duration,out);
    default: return 0; } }
static uint8_t lsSet(uint16_t id, uint8_t t, const uint8_t* d, uint8_t len){ uint16_t i=itemOf(id,CFG_LS_BASE); if(i>=MAX_LOGICAL_SWITCHES) return NACK_UNKNOWN_FIELD; LogicalSwitchData* s=lswAddress((uint8_t)i);   // ue3x-arena: read view; the setters below take ue3xLswW
  switch(subOf(id,CFG_LS_BASE)){
    case LS_FUNC:    return NACK_UNKNOWN_FIELD;   // s25: retired — no operand reset on a function change (model file now)
    case LS_V1:      if(t!=T_I16||len!=2)return NACK_BAD_TYPE; if(!(s=ue3xLswW((uint8_t)i))) return NACK_OUT_OF_RANGE; ue3xLsValFromWire(s,false,rdI16(d)); storageDirty(EE_MODEL); return 0;   // ue3x-arena
    case LS_V2:      if(t!=T_I16||len!=2)return NACK_BAD_TYPE; if(!(s=ue3xLswW((uint8_t)i))) return NACK_OUT_OF_RANGE; ue3xLsValFromWire(s,true,rdI16(d)); storageDirty(EE_MODEL); return 0;   // ue3x-arena
    case LS_V3:      if(t!=T_I16||len!=2)return NACK_BAD_TYPE; if(!(s=ue3xLswW((uint8_t)i))) return NACK_OUT_OF_RANGE; /* ue3x-arena */ s->v3=rdI16(d); storageDirty(EE_MODEL); return 0;
    case LS_AND:     if(t!=T_I16||len!=2)return NACK_BAD_TYPE; if(!(s=ue3xLswW((uint8_t)i))) return NACK_OUT_OF_RANGE; s->andsw=ue3xSwFromWire(rdI16(d)); /* ue3x-arena */ storageDirty(EE_MODEL); return 0;
    case LS_DELAY:   if(t!=T_U16||len!=2)return NACK_BAD_TYPE; if(!(s=ue3xLswW((uint8_t)i))) return NACK_OUT_OF_RANGE; /* ue3x-arena */ s->delay=(uint8_t)(d[0]|(d[1]<<8)); storageDirty(EE_MODEL); return 0;
    case LS_DURATION:if(t!=T_U16||len!=2)return NACK_BAD_TYPE; if(!(s=ue3xLswW((uint8_t)i))) return NACK_OUT_OF_RANGE; /* ue3x-arena */ s->duration=(uint8_t)(d[0]|(d[1]<<8)); storageDirty(EE_MODEL); return 0;
    default: return NACK_UNKNOWN_FIELD; } }

// ---- Special functions (CustomFunctionData) ----
// EdgeTX parity (docs/32): SF_FUNC is a real function picker and SF_PARAM/SF_PARAM2 carry the
// per-function parameter mapped to the correct CustomFunctionData union member, exactly as
// EdgeTX's own SF editor (gui/128x64/model_special_functions.cpp) does via the CFN_* macros:
//   CFN_PARAM = fp.all.val   CFN_CH/GVAR/TIMER_INDEX = fp.all.param   play.name = filename.
enum SfParamKind : uint8_t {
  SFP_NONE=0, SFP_SOUND, SFP_SOURCE, SFP_FILE, SFP_HAPTIC, SFP_SCREEN,
  SFP_RESET, SFP_MODULE, SFP_CHVAL, SFP_TIMERVAL, SFP_GVAR,
};
static SfParamKind sfParamKind(uint8_t func){
  switch(func){
    case FUNC_PLAY_SOUND: return SFP_SOUND;
    case FUNC_PLAY_VALUE: case FUNC_VOLUME: case FUNC_BACKLIGHT: return SFP_SOURCE;
    case FUNC_PLAY_TRACK: case FUNC_BACKGND_MUSIC: case FUNC_PLAY_SCRIPT: case FUNC_RGB_LED: return SFP_FILE;
    case FUNC_HAPTIC:     return SFP_HAPTIC;
    case FUNC_SET_SCREEN: return SFP_SCREEN;
    case FUNC_RESET:      return SFP_RESET;
    case FUNC_RANGECHECK: case FUNC_BIND: return SFP_MODULE;
    case FUNC_OVERRIDE_CHANNEL: return SFP_CHVAL;
    case FUNC_SET_TIMER:  return SFP_TIMERVAL;
    case FUNC_ADJUST_GVAR: return SFP_GVAR;
    default: return SFP_NONE;
  }
}
static size_t sfGet(uint16_t id, uint8_t* out){ uint16_t i=itemOf(id,CFG_SF_BASE); if(i>=MAX_SPECIAL_FUNCTIONS) return 0; CustomFunctionData* c=customFnAddress((uint8_t)i);   // ue3x-arena
  SfParamKind k=sfParamKind((uint8_t)c->func);
  switch(subOf(id,CFG_SF_BASE)){
    case SF_SWITCH:return vI16(id,(int16_t)ue3xSwToWire(c->swtch),out);   // ue3x-arena
    case SF_FUNC:  return vEnum(id,(uint8_t)c->func,out);
    case SF_REPEAT:return vI16(id,(int16_t)c->repeat,out);
    case SF_ENABLE:return vBool(id,c->active,out);
    case SF_PARAM:
      if(k==SFP_FILE)  return vStr(id,c->play.name,sizeof(c->play.name),out);
      if(k==SFP_SOUND||k==SFP_RESET||k==SFP_MODULE) return vEnum(id,(uint8_t)CFN_PARAM(c),out);   // ue3x-arena
      if(k==SFP_NONE)  return 0;
      return vI16(id,ue3xSfValToWire(c),out);              // SOURCE(T_REF)/HAPTIC/SCREEN/CH/TIMER/GVAR value  ue3x-arena
    case SF_PARAM2:
      if(k==SFP_CHVAL||k==SFP_TIMERVAL||k==SFP_GVAR) return vI16(id,(int16_t)c->all.param,out);
      return 0;
    default: return 0; } }
static uint8_t sfSetField(uint16_t id, uint8_t t, const uint8_t* d, uint8_t len){ uint16_t i=itemOf(id,CFG_SF_BASE); if(i>=MAX_SPECIAL_FUNCTIONS) return NACK_UNKNOWN_FIELD; CustomFunctionData* c=ue3xCustomFnW((uint8_t)i); if(!c) return NACK_OUT_OF_RANGE;   // ue3x-arena   // ue3x-sec
  SfParamKind k=sfParamKind((uint8_t)c->func);
  switch(subOf(id,CFG_SF_BASE)){
    case SF_SWITCH:if(t!=T_I16||len!=2)return NACK_BAD_TYPE; c->swtch=ue3xSwFromWire(rdI16(d)); storageDirty(EE_MODEL); return 0;   // ue3x-arena
    case SF_FUNC:  return NACK_UNKNOWN_FIELD;   // s25: retired — left `active` stale on a function change (model file now)
    case SF_REPEAT:if(t!=T_I16||len!=2)return NACK_BAD_TYPE; c->repeat=(int8_t)rdI16(d); storageDirty(EE_MODEL); return 0;
    case SF_ENABLE:if(t!=T_BOOL||len!=1)return NACK_BAD_TYPE; c->active=d[0]?1:0; storageDirty(EE_MODEL);
      if(CFN_FUNC(c)==FUNC_PLAY_SCRIPT||CFN_FUNC(c)==FUNC_RGB_LED) LUA_LOAD_MODEL_SCRIPTS();   // s55: as EdgeTX's SF menu
      return 0;
    case SF_PARAM:
      if(k==SFP_FILE){ uint8_t r=setStrField(c->play.name,sizeof(c->play.name),t,d,len);
        if(r==0 && (CFN_FUNC(c)==FUNC_PLAY_SCRIPT||CFN_FUNC(c)==FUNC_RGB_LED)) LUA_LOAD_MODEL_SCRIPTS();   // s55: the new script runs
        return r; }
      if(k==SFP_SOUND||k==SFP_RESET||k==SFP_MODULE){ if(t!=T_ENUM||len!=1)return NACK_BAD_TYPE; CFN_PARAM(c)=d[0]; storageDirty(EE_MODEL); return 0; }   // ue3x-arena
      if(k==SFP_NONE) return NACK_UNKNOWN_FIELD;
      if(t!=T_I16||len!=2)return NACK_BAD_TYPE; ue3xSfValFromWire(c,rdI16(d)); storageDirty(EE_MODEL); return 0;   // ue3x-arena
    case SF_PARAM2:
      if(k!=SFP_CHVAL&&k!=SFP_TIMERVAL&&k!=SFP_GVAR) return NACK_UNKNOWN_FIELD;
      if(t!=T_I16||len!=2)return NACK_BAD_TYPE; c->all.param=(uint8_t)rdI16(d); storageDirty(EE_MODEL); return 0;
    default: return NACK_UNKNOWN_FIELD; } }
// ue3x-sec (S-03): a write that leaves the function naming a channel, timer, GVar, module, reset target or sound that
// does not exist is refused and the entry put back (the mixer task uses these numbers as list positions). [ue3x-sec]
static uint8_t sfSet(uint16_t id, uint8_t t, const uint8_t* d, uint8_t len){   // ue3x-sec
  uint16_t i=itemOf(id,CFG_SF_BASE);   // ue3x-sec
  bool had = i < getCustomFnCount();   // ue3x-sec
  CustomFunctionData was; if (had) was = *customFnAddress((uint8_t)i); else memset(&was, 0, sizeof(was));   // ue3x-sec
  uint8_t r = sfSetField(id,t,d,len);   // ue3x-sec
  if (r == 0 && i < getCustomFnCount() && !ue3xFnParamsValid(customFnAddress((uint8_t)i))) {   // ue3x-sec
    *customFnAddress((uint8_t)i) = was;   // ue3x-sec
    return NACK_OUT_OF_RANGE;   // ue3x-sec
  }   // ue3x-sec
  return r; }   // ue3x-sec

// ---- Global variables (GVarData) ----
static size_t gvGet(uint16_t id, uint8_t* out){ uint16_t i=itemOf(id,CFG_GVAR_BASE); if(i>=MAX_GVARS) return 0; GVarData* g=ue3xGvar((uint8_t)i);   // ue3x-arena
  switch(subOf(id,CFG_GVAR_BASE)){
    case GV_NAME: return vStr(id,g->name,LEN_GVAR_NAME,out);
    case GV_MIN:  return vI16(id,(int16_t)((int)g->min-1024),out);
    case GV_MAX:  return vI16(id,(int16_t)(1024-(int)g->max),out);
    case GV_POPUP:return vBool(id,g->popup,out);
    case GV_PREC: return vEnum(id,(uint8_t)g->prec,out);
    case GV_UNIT: return vEnum(id,(uint8_t)(g->unit&1),out);
    default: return 0; } }
static uint8_t gvSet(uint16_t id, uint8_t t, const uint8_t* d, uint8_t len){ uint16_t i=itemOf(id,CFG_GVAR_BASE); if(i>=MAX_GVARS) return NACK_UNKNOWN_FIELD; GVarData* g=ue3xGvarW((uint8_t)i); if(!g) return NACK_OUT_OF_RANGE;   // ue3x-arena
  switch(subOf(id,CFG_GVAR_BASE)){
    case GV_NAME: return setStrField(g->name,LEN_GVAR_NAME,t,d,len);
    case GV_MIN:  if(t!=T_I16||len!=2)return NACK_BAD_TYPE;{int v=rdI16(d); if(v<-1024||v>1024)return NACK_OUT_OF_RANGE; g->min=v+1024;} storageDirty(EE_MODEL); return 0;
    case GV_MAX:  if(t!=T_I16||len!=2)return NACK_BAD_TYPE;{int v=rdI16(d); if(v<-1024||v>1024)return NACK_OUT_OF_RANGE; g->max=1024-v;} storageDirty(EE_MODEL); return 0;
    case GV_POPUP:if(t!=T_BOOL||len!=1)return NACK_BAD_TYPE; g->popup=d[0]?1:0; storageDirty(EE_MODEL); return 0;
    case GV_PREC: if(t!=T_ENUM||len!=1)return NACK_BAD_TYPE; if(d[0]>1)return NACK_OUT_OF_RANGE; g->prec=d[0]; storageDirty(EE_MODEL); return 0;
    case GV_UNIT: if(t!=T_ENUM||len!=1)return NACK_BAD_TYPE; if(d[0]>1)return NACK_OUT_OF_RANGE; g->unit=d[0]; storageDirty(EE_MODEL); return 0;
    default: return NACK_UNKNOWN_FIELD; } }

// ---- Flight modes (FlightModeData) ----
static size_t fmGet(uint16_t id, uint8_t* out){ uint16_t i=itemOf(id,CFG_FM_BASE); if(i>=MAX_FLIGHT_MODES) return 0; FlightModeData* fmd=ue3xFm((uint8_t)i);   // ue3x-arena
  switch(subOf(id,CFG_FM_BASE)){
    case FM_NAME:   return vStr(id,fmd->name,LEN_FLIGHT_MODE_NAME,out);
    case FM_SWITCH: return vI16(id,(int16_t)ue3xSwToWire(fmd->swtch),out);   // ue3x-arena
    case FM_FADEIN: return vU16(id,(uint16_t)fmd->fadeIn,out);
    case FM_FADEOUT:return vU16(id,(uint16_t)fmd->fadeOut,out);
    default: { uint8_t gv=(uint8_t)(subOf(id,CFG_FM_BASE)-FM_GV0); if (subOf(id,CFG_FM_BASE)>=FM_GV0 && gv<MAX_GVARS) return vI16(id,ue3xFmGvar((uint8_t)i,gv),out); return 0; } } }   // ue3x-arena
static uint8_t fmSet(uint16_t id, uint8_t t, const uint8_t* d, uint8_t len){ uint16_t i=itemOf(id,CFG_FM_BASE); if(i>=MAX_FLIGHT_MODES) return NACK_UNKNOWN_FIELD; FlightModeData* fmd=ue3xFmW((uint8_t)i); if(!fmd) return NACK_OUT_OF_RANGE;   // ue3x-arena
  switch(subOf(id,CFG_FM_BASE)){
    case FM_NAME:   return setStrField(fmd->name,LEN_FLIGHT_MODE_NAME,t,d,len);
    case FM_SWITCH: if(t!=T_I16||len!=2)return NACK_BAD_TYPE; fmd->swtch=ue3xSwFromWire(rdI16(d)); storageDirty(EE_MODEL); return 0;   // ue3x-arena
    case FM_FADEIN: if(t!=T_U16||len!=2)return NACK_BAD_TYPE; fmd->fadeIn=(uint8_t)(d[0]|(d[1]<<8)); storageDirty(EE_MODEL); return 0;
    case FM_FADEOUT:if(t!=T_U16||len!=2)return NACK_BAD_TYPE; fmd->fadeOut=(uint8_t)(d[0]|(d[1]<<8)); storageDirty(EE_MODEL); return 0;
    default: {
      // s34 (ADR-0036): a GVar's value in this flight mode, EdgeTX's own encoding — a value within the GVar's
      // min..max, or (not FM0) GVAR_MAX+1+n = "use flight mode n" (n skips this mode). Written straight into the
      // live model (C2: the radio stays the truth; never through the model-file push), then the app re-reads.
      uint8_t sub=(uint8_t)subOf(id,CFG_FM_BASE); uint8_t gv=(uint8_t)(sub-FM_GV0);
      if (sub<FM_GV0 || gv>=MAX_GVARS) return NACK_UNKNOWN_FIELD;
      if (t!=T_I16||len!=2) return NACK_BAD_TYPE;
      int16_t v=rdI16(d);
      if (v > GVAR_MAX) { if (i==0 || v > GVAR_MAX + MAX_FLIGHT_MODES - 1) return NACK_OUT_OF_RANGE; }
      else if (v < GVAR_MIN + ue3xGvar(gv)->min || v > GVAR_MAX - ue3xGvar(gv)->max) return NACK_OUT_OF_RANGE;   // ue3x-arena
      gvar_t* cell=ue3xFmGvarW((uint8_t)i,gv); if(!cell) return NACK_OUT_OF_RANGE; *cell=v; storageDirty(EE_MODEL); return 0; } } }   // ue3x-arena

// ---- Telemetry sensors (TelemetrySensor) ----
static size_t teGet(uint16_t id, uint8_t* out){ uint16_t i=itemOf(id,CFG_TELEM_BASE); if(i>=MAX_TELEMETRY_SENSORS) return 0; TelemetrySensor* s=&g_model.telemetrySensors[i];
  switch(subOf(id,CFG_TELEM_BASE)){
    case TE_LABEL:return vStr(id,s->label,TELEM_LABEL_LEN,out);
    case TE_UNIT: return vU16(id,(uint16_t)s->unit,out);
    case TE_PREC: return vEnum(id,(uint8_t)s->prec,out);
    default: return 0; } }
static uint8_t teSet(uint16_t id, uint8_t t, const uint8_t* d, uint8_t len){ uint16_t i=itemOf(id,CFG_TELEM_BASE); if(i>=MAX_TELEMETRY_SENSORS) return NACK_UNKNOWN_FIELD; TelemetrySensor* s=&g_model.telemetrySensors[i];
  switch(subOf(id,CFG_TELEM_BASE)){
    case TE_LABEL:return setStrField(s->label,TELEM_LABEL_LEN,t,d,len);
    case TE_UNIT: if(t!=T_U16||len!=2)return NACK_BAD_TYPE; if((d[0]|(d[1]<<8))>UNIT_TEXT)return NACK_OUT_OF_RANGE;   // ue3x-sec (S-22): a unit a sensor can have
      if(s->unit!=(uint8_t)(d[0]|(d[1]<<8))) telemetryItems[i].clear();   // R-COMPANION-GAPS (c): as the sensor menu (:196)
      s->unit=(uint8_t)(d[0]|(d[1]<<8)); storageDirty(EE_MODEL); return 0;   // ue3x-sec
    case TE_PREC: if(t!=T_ENUM||len!=1)return NACK_BAD_TYPE; if(d[0]>2)return NACK_OUT_OF_RANGE;
      if(s->prec!=d[0]) telemetryItems[i].clear();   // R-COMPANION-GAPS (c): as the sensor menu (:205)
      s->prec=d[0]; storageDirty(EE_MODEL); return 0;
    default: return NACK_UNKNOWN_FIELD; } }

// ---- Row summaries (T_STR shown on LINK rows in the parent list) ------------
static char* appendStr(char* p, const char* s) { while (*s) *p++ = *s++; return p; }
static char* appendInt(char* p, int v) {
  if (v < 0) { *p++ = '-'; v = -v; }
  char tmp[8]; int n = 0; if (v == 0) tmp[n++] = '0';
  while (v > 0) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
  while (n > 0) *p++ = tmp[--n];
  return p;
}
static const char* const OPTS_TMRMODE_S[] = { "OFF","ON","Strt","THs","TH%","THt" };

// Output channel list-row summary: "<min> <max>" plus a reverse marker.
static size_t outputRowSummary(uint16_t id, uint8_t* out) {
  uint8_t ch = (uint8_t)(id - CFG_OUTROW_BASE);
  if (ch >= OUT_CHANNELS) return 0;
  LimitData* ld = &g_model.limitData[ch];
  char s[32]; char* p = s;
  if (ld->revert) p = appendStr(p, "\xE2\x86\x94 ");           // ↔ reversed
  p = appendInt(p, (ue3xLimitToLegacy(ld->min) - 1000) / 10); *p++ = ' ';   // ue3x-arena
  p = appendInt(p, (ue3xLimitToLegacy(ld->max) + 1000) / 10);   // ue3x-arena
  return cfgValuePayload(id, T_STR, (const uint8_t*)s, (uint8_t)(p - s), out);
}

// Timer list-row summary: "OFF" or "<mode> MM:SS".
static size_t timerRowSummary(uint16_t id, uint8_t* out) {
  uint8_t k = (uint8_t)(id - CFG_TMRROW_BASE);
  if (k >= NUM_TIMERS) return 0;
  TimerData* t = &g_model.timers[k];
  char s[24]; char* p = s;
  uint8_t m = (uint8_t)(t->mode & 0x07); if (m > 5) m = 0;
  if (m == 0) { p = appendStr(p, "OFF"); }
  else {
    p = appendStr(p, OPTS_TMRMODE_S[m]); *p++ = ' ';
    int sec = (int)t->start; int mm = sec / 60, ss = sec % 60;
    p = appendInt(p, mm); *p++ = ':'; if (ss < 10) *p++ = '0'; p = appendInt(p, ss);
  }
  return cfgValuePayload(id, T_STR, (const uint8_t*)s, (uint8_t)(p - s), out);
}

// Section list-row summary (Trims / Throttle / Other): empty for now.
static size_t sectionRowSummary(uint16_t id, uint8_t* out) {
  return cfgValuePayload(id, T_STR, (const uint8_t*)"", 0, out);
}

// Generic per-item list-row summary: prefer the item's trimmed name, else a
// short "<tag><n>" placeholder. Keeps the list readable at a glance.
static size_t itemSummaryName(uint16_t id, uint8_t item, const char* name, uint8_t cap,
                              const char* tag, uint8_t* out) {
  char s[24]; char* p = s;
  char tmp[24]; size_t n = strTrim(name, cap, tmp);
  if (n > 0) { for (size_t i=0;i<n;++i) *p++ = tmp[i]; }
  else { p = appendStr(p, tag); p = appendInt(p, item + 1); }
  return cfgValuePayload(id, T_STR, (const uint8_t*)s, (uint8_t)(p - s), out);
}
// EdgeTX-style mix/input LINE blob (docs/14): raw values the app formats itself via
// its NameProvider (keeps source/switch/curve naming on the app). Layout:
//   {i16 src, i16 weight, i8 mplex(-1 n/a), i16 swtch, i16 curve, u8 active, u8 nameLen, name}
static size_t lineBlobPayload(uint16_t id, int16_t src, int16_t weight, int8_t mplex,
                              int16_t swtch, int16_t curve, uint8_t active,
                              const char* name, uint8_t nameCap, uint8_t* out) {
  uint8_t b[32]; size_t o=0;
  b[o++]=(uint8_t)(src&0xFF); b[o++]=(uint8_t)((src>>8)&0xFF);
  b[o++]=(uint8_t)(weight&0xFF); b[o++]=(uint8_t)((weight>>8)&0xFF);
  b[o++]=(uint8_t)mplex;
  b[o++]=(uint8_t)(swtch&0xFF); b[o++]=(uint8_t)((swtch>>8)&0xFF);
  b[o++]=(uint8_t)(curve&0xFF); b[o++]=(uint8_t)((curve>>8)&0xFF);
  b[o++]=active?1:0;
  char tmp[24]; size_t n=strTrim(name,nameCap,tmp); if(n>16)n=16;
  b[o++]=(uint8_t)n; for(size_t i=0;i<n;++i) b[o++]=(uint8_t)tmp[i];
  return cfgValuePayload(id, T_STR, b, (uint8_t)o, out);
}

static size_t subsystemSummary(uint16_t id, uint8_t* out) {
  if (id >= CFG_TELEM_BASE) { uint16_t i=itemOf(id,CFG_TELEM_BASE); if(i>=MAX_TELEMETRY_SENSORS)return 0; return itemSummaryName(id,(uint8_t)i,g_model.telemetrySensors[i].label,TELEM_LABEL_LEN,"Sensor ",out); }
  if (id >= CFG_FM_BASE)   { uint16_t i=itemOf(id,CFG_FM_BASE);   if(i>=MAX_FLIGHT_MODES)return 0;     return itemSummaryName(id,(uint8_t)i,ue3xFm((uint8_t)i)->name,LEN_FLIGHT_MODE_NAME,"FM",out); }   // ue3x-arena
  if (id >= CFG_GVAR_BASE) { uint16_t i=itemOf(id,CFG_GVAR_BASE); if(i>=MAX_GVARS)return 0;            return itemSummaryName(id,(uint8_t)i,ue3xGvar((uint8_t)i)->name,LEN_GVAR_NAME,"GV",out); }   // ue3x-arena
  if (id >= CFG_SF_BASE)   { uint16_t i=itemOf(id,CFG_SF_BASE);   if(i>=MAX_SPECIAL_FUNCTIONS)return 0; char s[8];char*p=s;p=appendStr(p,"SF");p=appendInt(p,i+1);return cfgValuePayload(id,T_STR,(const uint8_t*)s,(uint8_t)(p-s),out); }
  if (id >= CFG_LS_BASE)   { uint16_t i=itemOf(id,CFG_LS_BASE);   if(i>=MAX_LOGICAL_SWITCHES)return 0;  char s[8];char*p=s;p=appendStr(p,"L");p=appendInt(p,i+1);return cfgValuePayload(id,T_STR,(const uint8_t*)s,(uint8_t)(p-s),out); }
  if (id >= CFG_CURVE_BASE){ uint16_t i=itemOf(id,CFG_CURVE_BASE);if(i>=MAX_CURVES)return 0;            return itemSummaryName(id,(uint8_t)i,ue3xCurve((uint8_t)i)->name,LEN_CURVE_NAME,"CV",out); }   // ue3x-arena
  if (id >= CFG_MIX_BASE)  { uint16_t i=itemOf(id,CFG_MIX_BASE);  if(i>=MAX_MIXERS)return 0;  MixData* m=ue3xMix((uint8_t)i);   // ue3x-arena
    return lineBlobPayload(id,(int16_t)ue3xSrcToWire(m->srcRaw),(int16_t)sourceNumValToLuaInt(ue3xVosToRaw(m->weight)),(int8_t)m->mltpx,   // ue3x-arena
                           (int16_t)ue3xSwToWire(m->swtch),(int16_t)ue3xCurveValToRaw(m->curve),isMixActive((uint8_t)i),m->name,LEN_EXPOMIX_NAME,out); }   // ue3x-arena
  if (id >= CFG_INPUT_BASE){ uint16_t i=itemOf(id,CFG_INPUT_BASE);if(i>=MAX_EXPOS)return 0;  ExpoData* e=ue3xExpo((uint8_t)i);   // ue3x-arena
    return lineBlobPayload(id,(int16_t)ue3xSrcToWire(e->srcRaw),(int16_t)sourceNumValToLuaInt(ue3xVosToRaw(e->weight)),(int8_t)-1,   // ue3x-arena
                           (int16_t)ue3xSwToWire(e->swtch),(int16_t)ue3xCurveValToRaw(e->curve),isExpoActive((uint8_t)i),e->name,LEN_EXPOMIX_NAME,out); }   // ue3x-arena
  return 0;
}

static uint16_t baseOf(uint16_t id) {
  if(id>=CFG_TELEM_BASE)return CFG_TELEM_BASE; if(id>=CFG_FM_BASE)return CFG_FM_BASE;
  if(id>=CFG_GVAR_BASE)return CFG_GVAR_BASE;   if(id>=CFG_SF_BASE)return CFG_SF_BASE;
  if(id>=CFG_LS_BASE)return CFG_LS_BASE;       if(id>=CFG_CURVE_BASE)return CFG_CURVE_BASE;
  if(id>=CFG_MIX_BASE)return CFG_MIX_BASE;     return CFG_INPUT_BASE;
}
static size_t subsystemGet(uint16_t id, uint8_t* out) {
  uint16_t b = baseOf(id);
  if (subOf(id,b)==SUB_SUMMARY) return subsystemSummary(id,out);
  switch(b){ case CFG_TELEM_BASE:return teGet(id,out); case CFG_FM_BASE:return fmGet(id,out);
    case CFG_GVAR_BASE:return gvGet(id,out); case CFG_SF_BASE:return sfGet(id,out);
    case CFG_LS_BASE:return lsGet(id,out); case CFG_CURVE_BASE:return cvGet(id,out);
    case CFG_MIX_BASE:return mxGet(id,out); default:return inGet(id,out); } }
static uint8_t subsystemSet(uint16_t id, uint8_t t, const uint8_t* d, uint8_t len) {
  uint16_t b = baseOf(id);
  if (subOf(id,b)==SUB_SUMMARY) return NACK_UNKNOWN_FIELD;   // list rows are read-only
  switch(b){ case CFG_TELEM_BASE:return teSet(id,t,d,len); case CFG_FM_BASE:return fmSet(id,t,d,len);
    case CFG_GVAR_BASE:return gvSet(id,t,d,len); case CFG_SF_BASE:return sfSet(id,t,d,len);
    case CFG_LS_BASE:return lsSet(id,t,d,len); case CFG_CURVE_BASE:return cvSet(id,t,d,len);
    case CFG_MIX_BASE:return mxSet(id,t,d,len); default:return inSet(id,t,d,len); } }

// Returns payload length (into out, cap 4+MAX), or 0 if the field is unknown.
// ---- Set 3c: per-module RF config (g_model.moduleData[m]). Module type reuses EdgeTX's own
// enum_ModuleType table, so the option list + raw values are exactly this build's (no #if drift). ----
extern const YamlIdStr enum_ModuleType[];
extern const YamlIdStr enum_Functions[];   // s30: this build's SF YAML names (MSG_RADIO_INFO)
static uint8_t ueModTypeCount() { uint8_t n = 0; while (enum_ModuleType[n].str) n++; return n; }
static uint8_t ueModTypeIndexOf(uint8_t type) { for (uint8_t i = 0; enum_ModuleType[i].str; i++) if ((uint8_t)enum_ModuleType[i].id == type) return i; return 0; }
static const char* s_modTypeOpts[25];
static uint8_t ueModTypeReal() { uint8_t n = ueModTypeCount(); return n > 24 ? 24 : n; }   // the real types listed
#if defined(UE_BAYLINK)
// s64 (ADR-0064 decision 9, owner 2026-11-13): "UE-BLE" is one more entry after the last real type in the EXTERNAL
// module's list. It is a view of the radio-wide route, never stored: the model file stays External Off. Shown when
// the route is the bay and this model's External RF is Off. Picking it (or Off where it was shown) changes the route,
// applied by ueRouteTick after the write's ACK has gone out (the radio owns /UE/LINK.TXT).
static uint8_t  s_routeReq = 0xFF;    // route asked through the list, not applied yet
static uint32_t s_routeReqAt = 0;
static bool ueBleShown()
{
  ueRouteLoad();
  uint8_t r = s_routeReq != 0xFF ? s_routeReq : s_route;
  return r == UE_ROUTE_BAY && g_model.moduleData[EXTERNAL_MODULE].type == MODULE_TYPE_NONE;
}
#endif
static uint8_t ueModTypeOpts(uint8_t m)
{
  uint8_t n = ueModTypeReal();
  for (uint8_t i = 0; i < n; i++) s_modTypeOpts[i] = enum_ModuleType[i].str;
#if defined(UE_BAYLINK)
  if (m == EXTERNAL_MODULE) s_modTypeOpts[n++] = "UE-BLE";
#else
  (void)m;
#endif
  return n;
}
// s31 (ADR-0034) model trainer mode: the options are exactly the modes THIS radio offers (EdgeTX's own
// isTrainerModeAvailable + STR_VTRAINERMODES labels), plus the model's current mode so it always shows.
static const char* s_trnModeOpts[TRAINER_MODE_MAX() + 1];
static uint8_t s_trnModeIds[TRAINER_MODE_MAX() + 1];
static uint8_t ueTrnModeOpts() {
  uint8_t n = 0;
  for (int m = TRAINER_MODE_MIN(); m <= TRAINER_MODE_MAX(); ++m)
    if (m == g_model.trainerData.mode || isTrainerModeAvailable(m)) { s_trnModeIds[n] = (uint8_t)m; s_trnModeOpts[n] = STR_VTRAINERMODES[m]; n++; }
  return n;
}
static uint8_t ueTrnModeIndexOf(uint8_t mode) { for (uint8_t i = 0; i <= TRAINER_MODE_MAX(); i++) if (s_trnModeIds[i] == mode) return i; return 0; }
static const char* const OPTS_PPMPOL[] = { "Negative", "Positive" };
// s32 (ADR-0035) pre-flight switch checks. EdgeTX keeps 2 bits per switch in g_model.switchWarning: 0 = no check,
// 1 = up, 2 = middle, 3 = down; 2-position switches never use "middle". The app sees an option index.
static const char* const OPTS_SWW3[] = { "No check", "Up", "Middle", "Down" };
static const char* const OPTS_SWW2[] = { "No check", "Up", "Down" };
static int8_t uePreSwitch(uint8_t row) {   // row-th switch that may carry a warning -> switch index, or -1
  uint8_t n = 0;
  for (uint8_t i = 0; i < switchGetMaxAllSwitches(); i++) if (SWITCH_WARNING_ALLOWED(i)) { if (n == row) return (int8_t)i; n++; }
  return -1;
}
static uint8_t ueSwwIndex(uint8_t sw, uint8_t state) { return IS_CONFIG_3POS(sw) ? state : (uint8_t)(state == 3 ? 2 : (state ? 1 : 0)); }
static uint8_t ueSwwState(uint8_t sw, uint8_t idx) { return IS_CONFIG_3POS(sw) ? idx : (uint8_t)(idx == 2 ? 3 : idx); }
// s33 pots/sliders: Manual keeps the positions saved with "Use current positions"; Auto saves them when the model is
// saved (EdgeTX storage_common). Rows exist only for flex inputs configured as a pot/slider (IS_POT_SLIDER_AVAILABLE).
static const char* const OPTS_POTWARN[] = { "Off", "Manual", "Auto" };
static int8_t uePrePot(uint8_t row) {
  uint8_t n = 0, max = adcGetMaxInputs(ADC_INPUT_FLEX);
  for (uint8_t i = 0; i < max && i < MAX_POTS; i++) if (IS_POT_SLIDER_AVAILABLE(i)) { if (n == row) return (int8_t)i; n++; }
  return -1;
}
// s36 (ADR-0038) vario: source options = "None" + sensors with a m/s or ft/s unit (EdgeTX isVarioSensorAvailable).
#if defined(VARIO)
static char s_varLbl[16][TELEM_LABEL_LEN + 1];
static const char* s_varOpts[17];
static uint8_t s_varIds[17];
static uint8_t ueVarioOpts() {
  uint8_t n = 0; s_varOpts[n] = "None"; s_varIds[n++] = 0;
  for (uint8_t i = 0; i < MAX_TELEMETRY_SENSORS && n < 17; i++) {
    if (!(isVarioSensorAvailable(i + 1) || g_model.varioData.source == i + 1)) continue;
    char* d = s_varLbl[n - 1]; uint8_t k = 0;
    for (; k < TELEM_LABEL_LEN && g_model.telemetrySensors[i].label[k]; k++) d[k] = g_model.telemetrySensors[i].label[k];
    d[k] = 0; s_varOpts[n] = d; s_varIds[n++] = (uint8_t)(i + 1);
  }
  return n;
}
static uint8_t ueVarioIndexOf(uint8_t src) { uint8_t n = ueVarioOpts(); for (uint8_t i = 0; i < n; i++) if (s_varIds[i] == src) return i; return 0; }
#endif
static const char* const OPTS_VARCTONE[] = { "Tone", "Silent" };
static uint8_t uePreSwitchCount() { uint8_t n = 0; for (uint8_t i = 0; i < switchGetMaxAllSwitches(); i++) if (SWITCH_WARNING_ALLOWED(i)) n++; return n; }
static const char* const OPTS_FAILSAFE[] = { "Not set", "Hold", "Custom", "No pulses", "Receiver" };  // FailsafeModes 0..4

static size_t modGet(uint16_t id, uint8_t* out) {
  uint8_t m = (uint8_t)((id - CFG_MOD_BASE) >> 4); if (m >= NUM_MODULES) return 0;
  ModuleData* md = &g_model.moduleData[m];
  switch (id & 0x0F) {
    case MOD_TYPE:    { uint8_t b = ueModTypeIndexOf(md->type);
#if defined(UE_BAYLINK)
      if (m == EXTERNAL_MODULE && ueBleShown()) b = ueModTypeReal();   // s64: UE-BLE
#endif
      return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case MOD_CHANNELS:{ uint16_t v = (uint16_t)(md->channelsCount + 8); uint8_t b[2] = {(uint8_t)(v & 0xFF),(uint8_t)(v >> 8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case MOD_CHSTART: { uint16_t v = (uint16_t)md->channelsStart; uint8_t b[2] = {(uint8_t)(v & 0xFF),(uint8_t)(v >> 8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case MOD_FAILSAFE:{ uint8_t b = (uint8_t)md->failsafeMode; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    default: return 0; } }
static uint8_t modSet(uint16_t id, uint8_t t, const uint8_t* d, uint8_t len) {
  uint8_t m = (uint8_t)((id - CFG_MOD_BASE) >> 4); if (m >= NUM_MODULES) return NACK_UNKNOWN_FIELD;
  ModuleData* md = &g_model.moduleData[m];
  switch (id & 0x0F) {
    case MOD_TYPE:    { if (t != T_ENUM || len != 1) return NACK_BAD_TYPE;
#if defined(UE_BAYLINK)
      if (m == EXTERNAL_MODULE) {   // s64: UE-BLE turns the bay route on; Off where UE-BLE was shown turns it off
        bool shown = ueBleShown();
        if (d[0] == ueModTypeReal()) {
          if (md->type != MODULE_TYPE_NONE) { md->type = MODULE_TYPE_NONE; storageDirty(EE_MODEL); }
          s_routeReq = UE_ROUTE_BAY; s_routeReqAt = 0;
          return 0;
        }
        if (d[0] == 0 && shown) { s_routeReq = UE_ROUTE_USB; s_routeReqAt = 0; return 0; }
      }
#endif
      if (d[0] >= ueModTypeReal()) return NACK_OUT_OF_RANGE;   // ue3x-sec
      { int ty = enum_ModuleType[d[0]].id;   // ue3x-sec (S-22): only a type this radio offers in that bay, as its own menu does
        if (ty != MODULE_TYPE_NONE && !(m == INTERNAL_MODULE ? isInternalModuleAvailable(ty) : isExternalModuleAvailable(ty))) return NACK_OUT_OF_RANGE; }   // ue3x-sec
      if (md->type != (uint8_t)enum_ModuleType[d[0]].id) setModuleType(m, (uint8_t)enum_ModuleType[d[0]].id);   // R-COMPANION-GAPS (b): as the menu (defaults for the new type)
      storageDirty(EE_MODEL); return 0; }   // ue3x-sec
    case MOD_CHANNELS:{ if (t != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v = d[0]|(d[1]<<8); if (v < 8 || v > 16) return NACK_OUT_OF_RANGE;   // ue3x-sec
      if (!ue3xsec::channelRangeOk(md->channelsStart, v, MAX_OUTPUT_CHANNELS)) return NACK_OUT_OF_RANGE;   // ue3x-sec (S-22): start + count stay inside the channels
      md->channelsCount = (int8_t)((int)v - 8); if (md->type == MODULE_TYPE_PPM) setDefaultPpmFrameLength(m);   // R-COMPANION-GAPS (b): as the menu
      storageDirty(EE_MODEL); return 0; }   // ue3x-sec
    case MOD_CHSTART: { if (t != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v = d[0]|(d[1]<<8); if (v > 24) return NACK_OUT_OF_RANGE;   // ue3x-sec
      if (!ue3xsec::channelRangeOk(v, (unsigned)(md->channelsCount + 8), MAX_OUTPUT_CHANNELS)) return NACK_OUT_OF_RANGE;   // ue3x-sec (S-22)
      md->channelsStart = (uint8_t)v; storageDirty(EE_MODEL); return 0; }   // ue3x-sec
    case MOD_FAILSAFE:{ if (t != T_ENUM || len != 1) return NACK_BAD_TYPE; if (d[0] > 4) return NACK_OUT_OF_RANGE; md->failsafeMode = d[0]; storageDirty(EE_MODEL); return 0; }
    default: return NACK_UNKNOWN_FIELD; } }

// R-COMPANION-GAPS (F): an id that uecfg::areaOf gives to an area is answered by that area's hook only (ue_cfg_core.h);
// unanswered = NACK_UNKNOWN_FIELD. It never reaches the trainer or telemetry branches below.
static uecfg::Area ueCfgArea(uint16_t id) { return uecfg::areaOf(id, NUM_MODULES, MAX_TELEMETRY_SENSORS); }
#if defined(SIMU)
static UeCfgAreaHooks UE_CFG_AREAS[uecfg::AREA_RESERVED] = {   // native tests may swap a hook in (ueTestSetAreaHooks)
#else
static const UeCfgAreaHooks UE_CFG_AREAS[uecfg::AREA_RESERVED] = {   // index = uecfg::Area; AREA_CORE has none
#endif
  { nullptr, nullptr, nullptr },
  { ueCfgChecklistGet, ueCfgChecklistSet, ueCfgChecklistRow },
  { ueCfgFailsafeGet,  ueCfgFailsafeSet,  ueCfgFailsafeRow },
  { ueCfgModuleGet,    ueCfgModuleSet,    ueCfgModuleRow },
  { ueCfgSensorsGet,   ueCfgSensorsSet,   ueCfgSensorsRow },
  { ueCfgRadioGet,     ueCfgRadioSet,     ueCfgRadioRow },
  { ueCfgHwGet,        ueCfgHwSet,        ueCfgHwRow },
  { ueCfgPortsGet,     ueCfgPortsSet,     ueCfgPortsRow },
};
static size_t ueCfgAreaGet(uecfg::Area a, uint16_t id, uint8_t* out) {
  size_t n = 0;
  return (a < uecfg::AREA_RESERVED && UE_CFG_AREAS[a].get(id, out, n)) ? n : 0;   // AREA_RESERVED: no owner yet
}
static uint8_t ueCfgAreaSet(uecfg::Area a, uint16_t id, uint8_t type, const uint8_t* data, uint8_t len) {
  uint8_t nack = NACK_UNKNOWN_FIELD;
  return (a < uecfg::AREA_RESERVED && UE_CFG_AREAS[a].set(id, type, data, len, nack)) ? nack : (uint8_t)NACK_UNKNOWN_FIELD;
}

static size_t cfgGet(uint16_t id, uint8_t* out) {
  switch (id) {
    case CFG_MODEL_NAME: {
      // Trim trailing spaces/nulls for display.
      uint8_t n = 0;
      char tmp[LEN_MODEL_NAME];
      for (uint8_t i = 0; i < LEN_MODEL_NAME; ++i) tmp[i] = g_model.header.name[i];
      n = LEN_MODEL_NAME;
      while (n > 0 && (tmp[n-1] == ' ' || tmp[n-1] == '\0')) n--;
      return cfgValuePayload(id, T_STR, (const uint8_t*)tmp, n, out);
    }
    case CFG_TIMER1_START: {
      uint16_t v = (uint16_t)g_model.timers[0].start;   // seconds
      uint8_t b[2] = { (uint8_t)(v & 0xFF), (uint8_t)(v >> 8) };
      return cfgValuePayload(id, T_U16, b, 2, out);
    }
    case CFG_THR_REVERSED:  { uint8_t b = g_model.throttleReversed ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_THR_TRIM:      { uint8_t b = g_model.thrTrim ? 1 : 0;          return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_EXTENDED_TRIMS:{ uint8_t b = g_model.extendedTrims ? 1 : 0;    return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_TRIM_INC:      { uint8_t b = (uint8_t)(g_model.trimInc + 2);   return cfgValuePayload(id, T_ENUM, &b, 1, out); } // trimInc is -2..2 -> 0..4
    case CFG_DISPLAY_TRIMS: { uint8_t b = (uint8_t)g_model.displayTrims;    return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_TIMER1_MODE:   { uint8_t b = (uint8_t)(g_model.timers[0].mode & 0x07); if (b>5) b=0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_TIMER1_PERSIST:{ uint8_t b = (uint8_t)g_model.timers[0].persistent; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_TIMER1_MINBEEP:{ uint8_t b = g_model.timers[0].minuteBeep ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_TIMER2_MODE:   { uint8_t b = (uint8_t)(g_model.timers[1].mode & 0x07); if (b>5) b=0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_TIMER2_START:  { uint16_t v=(uint16_t)g_model.timers[1].start; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case CFG_TIMER3_MODE:   { uint8_t b = (uint8_t)(g_model.timers[2].mode & 0x07); if (b>5) b=0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_TIMER3_START:  { uint16_t v=(uint16_t)g_model.timers[2].start; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case CFG_THR_WARNING:   { uint8_t b = g_model.disableThrottleWarning ? 0 : 1; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_JITTER_FILTER: { uint8_t b = (uint8_t)g_model.jitterFilter; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    // ---- Radio (g_eeGeneral) scalars — PRD-radio-settings Set 2 (direct raw fields) ----
    case CFG_GEN_BL_MODE:    { uint8_t b = (uint8_t)g_eeGeneral.backlightMode; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_GEN_BL_BRIGHT:  { uint16_t v=(uint16_t)g_eeGeneral.backlightBright; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case CFG_GEN_KEYS_BL:    { uint8_t b = g_eeGeneral.keysBacklight ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_GEN_INACTIVITY: { uint16_t v=(uint16_t)g_eeGeneral.inactivityTimer; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case CFG_GEN_STICK_MODE: { uint8_t b = (uint8_t)g_eeGeneral.stickMode; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_GEN_TIMEZONE:   { int16_t v=(int16_t)g_eeGeneral.timezone; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)((v>>8)&0xFF)}; return cfgValuePayload(id, T_I16, b, 2, out); }
    case CFG_GEN_ADJUST_RTC: { uint8_t b = g_eeGeneral.adjustRTC ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_GEN_UNITS:      { uint8_t b = g_eeGeneral.imperial ? 1 : 0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_GEN_TRN_MODE:   { uint8_t b = (uint8_t)g_model.trainerData.mode; if (b > 9) b = 0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    // s31 (ADR-0034) model trainer — friendly units (see protocol.h)
    case CFG_MTRN_MODE:    { ueTrnModeOpts(); uint8_t b = ueTrnModeIndexOf(g_model.trainerData.mode); return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_MTRN_CHSTART: { uint16_t v = (uint16_t)(g_model.trainerData.channelsStart + 1); uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case CFG_MTRN_CHCOUNT: { uint16_t v = (uint16_t)(8 + g_model.trainerData.channelsCount); uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case CFG_MTRN_FRAME:   { uint16_t v = (uint16_t)(22500 + 500 * g_model.trainerData.frameLength); uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case CFG_MTRN_DELAY:   { uint16_t v = (uint16_t)(300 + 50 * g_model.trainerData.delay); uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case CFG_MTRN_POL:     { uint8_t b = g_model.trainerData.pulsePol ? 1 : 0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_PRE_THRCUST:  { uint8_t b = g_model.enableCustomThrottleWarning ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }   // s32
    case CFG_TEL_WARN:     return vU16(id, (uint16_t)(g_model.rfAlarms.warning < 0 ? 0 : g_model.rfAlarms.warning), out);    // s35
    case CFG_TEL_CRIT:     return vU16(id, (uint16_t)(g_model.rfAlarms.critical < 0 ? 0 : g_model.rfAlarms.critical), out);
    case CFG_TEL_NOALARM:  return vBool(id, g_model.disableTelemetryWarning, out);
    case CFG_USE_GF:       return vBool(id, !g_model.noGlobalFunctions, out);   // s36
#if defined(UE_AUXLINK)
    case CFG_GEN_AUX1_MODE: { if (!ueAux1Exists()) return 0; uint8_t b = ueAux1ModeValue(); return cfgValuePayload(id, T_ENUM, &b, 1, out); }   // s59
#endif
#if defined(VARIO)
    case CFG_VAR_SOURCE:   return vEnum(id, ueVarioIndexOf(g_model.varioData.source), out);
    case CFG_VAR_MIN:      return vI16(id, (int16_t)(-10 + g_model.varioData.min), out);
    case CFG_VAR_MAX:      return vI16(id, (int16_t)(10 + g_model.varioData.max), out);
    case CFG_VAR_CMIN:     return vI16(id, (int16_t)(-5 + g_model.varioData.centerMin), out);
    case CFG_VAR_CMAX:     return vI16(id, (int16_t)(5 + g_model.varioData.centerMax), out);
    case CFG_VAR_CTONE:    return vEnum(id, g_model.varioData.centerSilent, out);
#endif
    case CFG_PRE_POTMODE:  { uint8_t b = (uint8_t)g_model.potsWarnMode; if (b > POTS_WARN_AUTO) b = 0; return cfgValuePayload(id, T_ENUM, &b, 1, out); }   // s33
    case CFG_PRE_THRPOS:   { int16_t v = g_model.customThrottleWarningPosition; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)((uint16_t)v>>8)}; return cfgValuePayload(id, T_I16, b, 2, out); }
    case CFG_GEN_GPS_FORMAT: { uint8_t b = (uint8_t)g_eeGeneral.gpsFormat; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_GEN_USB_MODE:   { uint8_t b = (uint8_t)g_eeGeneral.USBMode; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_GEN_JACK_MODE:  { uint8_t b = (uint8_t)g_eeGeneral.jackMode; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_GEN_COUNTRY:    { uint8_t b = (uint8_t)g_eeGeneral.countryCode; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_GEN_BATT_WARN:  { uint16_t v=(uint16_t)g_eeGeneral.vBatWarn; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case CFG_GEN_SILENT_BOOT:{ uint8_t b = g_eeGeneral.dontPlayHello ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_GEN_AUDIO_MUTE: { uint8_t b = g_eeGeneral.audioMuteEnable ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_GEN_RTC_WARN:   { uint8_t b = g_eeGeneral.disableRtcWarning ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
#if defined(RTCLOCK)
    case CFG_GEN_RTC_NOW:    { struct gtm t; gettime(&t); char c[ueclock::LEN];   // R-RADIO-CLOCK
      ueclock::format(ueclock::Fields{t.tm_year + TM_YEAR_BASE, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec}, c);
      return cfgValuePayload(id, T_STR, (const uint8_t*)c, ueclock::LEN, out); }
#endif
    case CFG_GEN_VOLUME:     { uint16_t v=(uint16_t)(g_eeGeneral.speakerVolume + VOLUME_LEVEL_DEF); uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case CFG_GEN_PITCH:      { uint16_t v=(uint16_t)g_eeGeneral.speakerPitch; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
    case CFG_GEN_BEEP_VOL:   { int16_t v=(int16_t)g_eeGeneral.beepVolume; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)((v>>8)&0xFF)}; return cfgValuePayload(id, T_I16, b, 2, out); }
    case CFG_GEN_WAV_VOL:    { int16_t v=(int16_t)g_eeGeneral.wavVolume; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)((v>>8)&0xFF)}; return cfgValuePayload(id, T_I16, b, 2, out); }
    case CFG_GEN_BEEP_MODE:  { uint8_t b = (uint8_t)(g_eeGeneral.beepMode + 2); return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_GEN_HAPTIC_MODE:{ uint8_t b = (uint8_t)(g_eeGeneral.hapticMode + 2); return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_GEN_HAPTIC_STR: { int16_t v=(int16_t)g_eeGeneral.hapticStrength; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)((v>>8)&0xFF)}; return cfgValuePayload(id, T_I16, b, 2, out); }
    case CFG_GEN_HAPTIC_LEN: { int16_t v=(int16_t)g_eeGeneral.hapticLength; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)((v>>8)&0xFF)}; return cfgValuePayload(id, T_I16, b, 2, out); }
    case CFG_GEN_BEEP_LEN:   { int16_t v=(int16_t)g_eeGeneral.beepLength; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)((v>>8)&0xFF)}; return cfgValuePayload(id, T_I16, b, 2, out); }
    // Hardware / connectivity / warnings — Set 3
#if !defined(COLORLCD)
    case CFG_GEN_CONTRAST:   { uint16_t v=(uint16_t)g_eeGeneral.contrast; uint8_t b[2]={(uint8_t)(v&0xFF),(uint8_t)(v>>8)}; return cfgValuePayload(id, T_U16, b, 2, out); }
#endif  // COLORLCD radios have no LCD contrast setting
    case CFG_GEN_BT_MODE:    { uint8_t b = (uint8_t)g_eeGeneral.bluetoothMode; return cfgValuePayload(id, T_ENUM, &b, 1, out); }
    case CFG_GEN_FAI:        { uint8_t b = g_eeGeneral.fai ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_GEN_WARN_MEM:   { uint8_t b = g_eeGeneral.disableMemoryWarning ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_GEN_WARN_ALARM: { uint8_t b = g_eeGeneral.disableAlarmWarning ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_GEN_WARN_RSSI:  { uint8_t b = g_eeGeneral.disableRssiPoweroffAlarm ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    case CFG_GEN_ALARMS_FLASH:{ uint8_t b = g_eeGeneral.alarmsFlash ? 1 : 0; return cfgValuePayload(id, T_BOOL, &b, 1, out); }
    default:
      if (uecfg::Area a = ueCfgArea(id)) return ueCfgAreaGet(a, id, out);   // R-COMPANION-GAPS (F)
      if (id >= CFG_SWNAME_BASE && id < CFG_SWNAME_BASE + MAX_SWITCHES) {   // Set 3b: switch custom name
        uint16_t i = id - CFG_SWNAME_BASE; if (i >= switchGetMaxSwitches()) return 0;
        return vStr(id, g_eeGeneral.switchConfig[i].name, LEN_SWITCH_NAME, out);
      }
      if (id >= CFG_MOD_BASE && id < CFG_MOD_BASE + (NUM_MODULES << 4)) return modGet(id, out);  // Set 3c
      if (id >= CFG_PRE_POT_BASE && id < CFG_PRE_POT_BASE + MAX_POTS) {   // s33 pot/slider check on/off
        uint8_t i = (uint8_t)(id - CFG_PRE_POT_BASE); uint8_t b = (g_model.potsWarnEnabled & (1 << i)) ? 1 : 0;
        return cfgValuePayload(id, T_BOOL, &b, 1, out);
      }
      if (id >= CFG_PRE_SW_BASE && id < CFG_PRE_SW_BASE + 64) {   // s32 pre-flight switch position
        uint8_t sw = (uint8_t)(id - CFG_PRE_SW_BASE); if (sw >= switchGetMaxAllSwitches() || !SWITCH_WARNING_ALLOWED(sw)) return 0;
        uint8_t b = ueSwwIndex(sw, g_model.getSwitchWarning(sw)); return cfgValuePayload(id, T_ENUM, &b, 1, out);
      }
      if (id >= CFG_TRN_BASE)     return cfgGetTrainer(id, out);   // Set 5 trainer (0xC000 — above CFG_INPUT)
      if (id >= CFG_INPUT_BASE)   return subsystemGet(id, out);
      if (id >= CFG_SECROW_BASE) return sectionRowSummary(id, out);
      if (id >= CFG_TMRROW_BASE)  return timerRowSummary(id, out);
      if (id >= CFG_TMR_BASE)     return cfgGetTimer(id, out);
      if (id >= CFG_OUTROW_BASE)  return outputRowSummary(id, out);
      if (id >= CFG_OUT_BASE)     return cfgGetOutput(id, out);
      return 0;
  }
}

// Validating setter. Returns 0 on success, else a NackReason.
static uint8_t cfgSet(uint16_t id, uint8_t type, const uint8_t* data, uint8_t len) {
  switch (id) {
    case CFG_MODEL_NAME: {
      if (type != T_STR) return NACK_BAD_TYPE;
      if (len > LEN_MODEL_NAME) return NACK_BAD_LENGTH;
      for (uint8_t i = 0; i < LEN_MODEL_NAME; ++i)
        g_model.header.name[i] = (i < len) ? (char)data[i] : ' ';
      storageDirty(EE_MODEL);
      return 0;
    }
    case CFG_TIMER1_START: {
      if (type != T_U16) return NACK_BAD_TYPE;
      if (len != 2) return NACK_BAD_LENGTH;
      uint16_t v = (uint16_t)(data[0] | (data[1] << 8));
      if (v > 3600) return NACK_OUT_OF_RANGE;   // clamp to <= 1 hour for the MVP
      g_model.timers[0].start = v;
      storageDirty(EE_MODEL);
      return 0;
    }
    case CFG_THR_REVERSED:   { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_model.throttleReversed = data[0] ? 1 : 0; storageDirty(EE_MODEL); return 0; }
    case CFG_THR_TRIM:       { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_model.thrTrim = data[0] ? 1 : 0; storageDirty(EE_MODEL); return 0; }
    case CFG_EXTENDED_TRIMS: { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_model.extendedTrims = data[0] ? 1 : 0; storageDirty(EE_MODEL); return 0; }
    case CFG_TRIM_INC:       { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 4) return NACK_OUT_OF_RANGE; g_model.trimInc = (int8_t)data[0] - 2; storageDirty(EE_MODEL); return 0; }
    case CFG_DISPLAY_TRIMS:  { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 2) return NACK_OUT_OF_RANGE; g_model.displayTrims = data[0]; storageDirty(EE_MODEL); return 0; }
    case CFG_TIMER1_MODE:    { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 5) return NACK_OUT_OF_RANGE; g_model.timers[0].mode = data[0]; storageDirty(EE_MODEL); return 0; }
    case CFG_TIMER1_PERSIST: { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 2) return NACK_OUT_OF_RANGE; g_model.timers[0].persistent = data[0]; storageDirty(EE_MODEL); return 0; }
    case CFG_TIMER1_MINBEEP: { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_model.timers[0].minuteBeep = data[0] ? 1 : 0; storageDirty(EE_MODEL); return 0; }
    case CFG_TIMER2_MODE:    { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 5) return NACK_OUT_OF_RANGE; g_model.timers[1].mode = data[0]; storageDirty(EE_MODEL); return 0; }
    case CFG_TIMER2_START:   { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v=data[0]|(data[1]<<8); if (v>3600) return NACK_OUT_OF_RANGE; g_model.timers[1].start=v; storageDirty(EE_MODEL); return 0; }
    case CFG_TIMER3_MODE:    { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 5) return NACK_OUT_OF_RANGE; g_model.timers[2].mode = data[0]; storageDirty(EE_MODEL); return 0; }
    case CFG_TIMER3_START:   { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v=data[0]|(data[1]<<8); if (v>3600) return NACK_OUT_OF_RANGE; g_model.timers[2].start=v; storageDirty(EE_MODEL); return 0; }
    case CFG_THR_WARNING:    { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_model.disableThrottleWarning = data[0] ? 0 : 1; storageDirty(EE_MODEL); return 0; }
    case CFG_JITTER_FILTER:  { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 2) return NACK_OUT_OF_RANGE; g_model.jitterFilter = data[0]; storageDirty(EE_MODEL); return 0; }
    // ---- Radio (g_eeGeneral) scalars — PRD-radio-settings Set 2. Validate, write raw, EE_GENERAL dirty. ----
    case CFG_GEN_BL_MODE:    { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 4) return NACK_OUT_OF_RANGE; g_eeGeneral.backlightMode = data[0]; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_BL_BRIGHT:  { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v=data[0]|(data[1]<<8); if (v > 100) return NACK_OUT_OF_RANGE; g_eeGeneral.backlightBright = (uint8_t)v; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_KEYS_BL:    { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_eeGeneral.keysBacklight = data[0] ? 1 : 0; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_INACTIVITY: { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v=data[0]|(data[1]<<8); if (v > 250) return NACK_OUT_OF_RANGE; g_eeGeneral.inactivityTimer = (uint8_t)v; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_STICK_MODE: { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 3) return NACK_OUT_OF_RANGE; g_eeGeneral.stickMode = data[0]; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_TIMEZONE:   { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v=(int16_t)(data[0]|(data[1]<<8)); if (v < -16 || v > 15) return NACK_OUT_OF_RANGE; g_eeGeneral.timezone = (int8_t)v; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_ADJUST_RTC: { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_eeGeneral.adjustRTC = data[0] ? 1 : 0; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_UNITS:      { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 1) return NACK_OUT_OF_RANGE; g_eeGeneral.imperial = data[0]; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_TRN_MODE:   { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 9) return NACK_OUT_OF_RANGE;   // ue3x-sec
      if (!isTrainerModeAvailable(data[0]) && data[0] != g_model.trainerData.mode) return NACK_OUT_OF_RANGE;   // ue3x-sec (S-22): as CFG_MTRN_MODE
      g_model.trainerData.mode = data[0]; storageDirty(EE_MODEL); return 0; }   // ue3x-sec
    // s31 (ADR-0034) model trainer. The mode is applied by EdgeTX's own checkTrainerSettings() in the main loop.
    case CFG_MTRN_MODE: {
      if (type != T_ENUM || len != 1) return NACK_BAD_TYPE;
      uint8_t n = ueTrnModeOpts(); if (data[0] >= n) return NACK_OUT_OF_RANGE;
      uint8_t m = s_trnModeIds[data[0]];
      if (!isTrainerModeAvailable(m) && m != g_model.trainerData.mode) return NACK_OUT_OF_RANGE;
      g_model.trainerData.mode = m;
#if defined(BLUETOOTH)
      bluetooth.state = BLUETOOTH_STATE_OFF; bluetooth.distantAddr[0] = '\0';   // as EdgeTX's model-setup row does
#endif
      storageDirty(EE_MODEL); return 0; }
    case CFG_MTRN_CHSTART: { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v = data[0]|(data[1]<<8);
      if (v < 1 || v > (uint16_t)(32 - 8 - g_model.trainerData.channelsCount + 1)) return NACK_OUT_OF_RANGE;
      g_model.trainerData.channelsStart = (uint8_t)(v - 1); storageDirty(EE_MODEL); return 0; }
    case CFG_MTRN_CHCOUNT: { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; int v = (int)(data[0]|(data[1]<<8)) - 8;
      if (v < -4 || v > MAX_TRAINER_CHANNELS_M8 || v > 32 - 8 - g_model.trainerData.channelsStart) return NACK_OUT_OF_RANGE;
      g_model.trainerData.channelsCount = (int8_t)v; setDefaultPpmFrameLengthTrainer(); storageDirty(EE_MODEL); return 0; }
    case CFG_MTRN_FRAME: { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; int v = (int)(data[0]|(data[1]<<8));
      if (v < 12500 || v > 40000 || (v - 22500) % 500) return NACK_OUT_OF_RANGE;
      g_model.trainerData.frameLength = (int8_t)((v - 22500) / 500); storageDirty(EE_MODEL); return 0; }
    case CFG_MTRN_DELAY: { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; int v = (int)(data[0]|(data[1]<<8));
      if (v < 100 || v > 800 || (v - 300) % 50) return NACK_OUT_OF_RANGE;
      g_model.trainerData.delay = (int8_t)((v - 300) / 50); storageDirty(EE_MODEL); return 0; }
    // s32 (ADR-0035) pre-flight checks
    case CFG_PRE_SETALL:  {   // EdgeTX's long-ENTER: checked switches take their current positions; s33: so do checked pots (Manual)
      setAllPreflightSwitchStates();
      if (g_model.potsWarnMode == POTS_WARN_MANUAL)
        for (uint8_t i = 0; i < adcGetMaxInputs(ADC_INPUT_FLEX) && i < MAX_POTS; i++)
          if (g_model.potsWarnEnabled & (1 << i)) SAVE_POT_POSITION(i);
      storageDirty(EE_MODEL); return 0; }
    // s35 (ADR-0037) telemetry alarms — EdgeTX's editNumberField range 0..100 (the radio's own rxStat.max caps it)
    case CFG_TEL_WARN: case CFG_TEL_CRIT: {
      if (type != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v = data[0]|(data[1]<<8); if (v > 100) return NACK_OUT_OF_RANGE;
      if (id == CFG_TEL_WARN) g_model.rfAlarms.warning = (int8_t)v; else g_model.rfAlarms.critical = (int8_t)v;
      storageDirty(EE_MODEL); return 0; }
    case CFG_TEL_NOALARM: { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_model.disableTelemetryWarning = data[0] ? 1 : 0; storageDirty(EE_MODEL); return 0; }
    case CFG_USE_GF:      { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_model.noGlobalFunctions = data[0] ? 0 : 1; storageDirty(EE_MODEL); return 0; }   // s36
#if defined(UE_AUXLINK)
    case CFG_GEN_AUX1_MODE: { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; return ueAux1ModeSet(data[0]); }   // s59
#endif
#if defined(VARIO)
    // s36 (ADR-0038) vario — EdgeTX's own ranges (model_telemetry.cpp), friendly units on the wire
    case CFG_VAR_SOURCE: { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; uint8_t n = ueVarioOpts(); if (data[0] >= n) return NACK_OUT_OF_RANGE;
                           g_model.varioData.source = s_varIds[data[0]]; storageDirty(EE_MODEL); return 0; }
    case CFG_VAR_MIN:  { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v = rdI16(data); if (v < -17 || v > -3) return NACK_OUT_OF_RANGE; g_model.varioData.min = (int8_t)(v + 10); storageDirty(EE_MODEL); return 0; }
    case CFG_VAR_MAX:  { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v = rdI16(data); if (v < 3 || v > 17) return NACK_OUT_OF_RANGE; g_model.varioData.max = (int8_t)(v - 10); storageDirty(EE_MODEL); return 0; }
    case CFG_VAR_CMIN: { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t r = (int16_t)(rdI16(data) + 5);
                         if (r < -16 || r > 5 + min<int8_t>(10, g_model.varioData.centerMax + 5)) return NACK_OUT_OF_RANGE; g_model.varioData.centerMin = (int8_t)r; storageDirty(EE_MODEL); return 0; }
    case CFG_VAR_CMAX: { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t r = (int16_t)(rdI16(data) - 5);
                         if (r > 15 || r < -5 + max<int8_t>(-10, g_model.varioData.centerMin - 5)) return NACK_OUT_OF_RANGE; g_model.varioData.centerMax = (int8_t)r; storageDirty(EE_MODEL); return 0; }
    case CFG_VAR_CTONE:{ if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 1) return NACK_OUT_OF_RANGE; g_model.varioData.centerSilent = data[0]; storageDirty(EE_MODEL); return 0; }
#endif
    case CFG_PRE_POTMODE: { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > POTS_WARN_AUTO) return NACK_OUT_OF_RANGE;
                            g_model.potsWarnMode = data[0]; storageDirty(EE_MODEL); return 0; }
    case CFG_PRE_THRCUST: { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_model.enableCustomThrottleWarning = data[0] ? 1 : 0; storageDirty(EE_MODEL); return 0; }
    case CFG_PRE_THRPOS:  { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v = rdI16(data); if (v < -100 || v > 100) return NACK_OUT_OF_RANGE;
                            g_model.customThrottleWarningPosition = (int8_t)v; storageDirty(EE_MODEL); return 0; }
    case CFG_MTRN_POL: { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 1) return NACK_OUT_OF_RANGE;
      g_model.trainerData.pulsePol = data[0] ? 1 : 0; storageDirty(EE_MODEL); return 0; }
    case CFG_GEN_TRN_CALIB:  { memcpy(g_eeGeneral.trainer.calib, trainerInput, sizeof(g_eeGeneral.trainer.calib)); storageDirty(EE_GENERAL); return 0; }  // EdgeTX "Cal": snapshot live trainer input as centre
    case CFG_GEN_GPS_FORMAT: { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 1) return NACK_OUT_OF_RANGE; g_eeGeneral.gpsFormat = data[0]; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_USB_MODE:   { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 3) return NACK_OUT_OF_RANGE; g_eeGeneral.USBMode = data[0]; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_JACK_MODE:  { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 2) return NACK_OUT_OF_RANGE; g_eeGeneral.jackMode = data[0]; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_COUNTRY:    { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 2) return NACK_OUT_OF_RANGE; g_eeGeneral.countryCode = data[0]; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_BATT_WARN:  { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v=data[0]|(data[1]<<8); if (v < 40 || v > 120) return NACK_OUT_OF_RANGE; g_eeGeneral.vBatWarn = (uint8_t)v; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_SILENT_BOOT:{ if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_eeGeneral.dontPlayHello = data[0] ? 1 : 0; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_AUDIO_MUTE: { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_eeGeneral.audioMuteEnable = data[0] ? 1 : 0; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_RTC_WARN:   { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_eeGeneral.disableRtcWarning = data[0] ? 1 : 0; storageDirty(EE_GENERAL); return 0; }
#if defined(RTCLOCK)
    // R-RADIO-CLOCK: EdgeTX Radio Setup's Date/Time, for radios whose companion firmware has no menu. Same calls as
    // the CLI's `set rtc` (cli.cpp): the RTC chip and the running g_rtcTime. Not a model setting: allowed while live.
    case CFG_GEN_RTC_NOW:    { if (type != T_STR) return NACK_BAD_TYPE; ueclock::Fields f;
      if (!ueclock::parse(data, len, f)) return len == ueclock::LEN ? NACK_OUT_OF_RANGE : NACK_BAD_LENGTH;
      struct gtm t = {}; t.tm_year = f.year - TM_YEAR_BASE; t.tm_mon = f.mon - 1; t.tm_mday = f.day;
      t.tm_hour = f.hour; t.tm_min = f.min; t.tm_sec = f.sec;
      g_rtcTime = gmktime(&t); rtcSetTime(&t); return 0; }
#endif
    case CFG_GEN_VOLUME:     { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v=data[0]|(data[1]<<8); if (v > VOLUME_LEVEL_MAX) return NACK_OUT_OF_RANGE; g_eeGeneral.speakerVolume = (int8_t)((int)v - VOLUME_LEVEL_DEF); storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_PITCH:      { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v=data[0]|(data[1]<<8); if (v > 20) return NACK_OUT_OF_RANGE; g_eeGeneral.speakerPitch = (uint8_t)v; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_BEEP_VOL:   { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v=(int16_t)(data[0]|(data[1]<<8)); if (v < -2 || v > 2) return NACK_OUT_OF_RANGE; g_eeGeneral.beepVolume = (int8_t)v; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_WAV_VOL:    { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v=(int16_t)(data[0]|(data[1]<<8)); if (v < -2 || v > 2) return NACK_OUT_OF_RANGE; g_eeGeneral.wavVolume = (int8_t)v; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_BEEP_MODE:  { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 3) return NACK_OUT_OF_RANGE; g_eeGeneral.beepMode = (int8_t)((int)data[0] - 2); storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_HAPTIC_MODE:{ if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 3) return NACK_OUT_OF_RANGE; g_eeGeneral.hapticMode = (int8_t)((int)data[0] - 2); storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_HAPTIC_STR: { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v=(int16_t)(data[0]|(data[1]<<8)); if (v < -2 || v > 2) return NACK_OUT_OF_RANGE; g_eeGeneral.hapticStrength = (int8_t)v; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_HAPTIC_LEN: { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v=(int16_t)(data[0]|(data[1]<<8)); if (v < -2 || v > 2) return NACK_OUT_OF_RANGE; g_eeGeneral.hapticLength = (int8_t)v; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_BEEP_LEN:   { if (type != T_I16 || len != 2) return NACK_BAD_TYPE; int16_t v=(int16_t)(data[0]|(data[1]<<8)); if (v < -2 || v > 2) return NACK_OUT_OF_RANGE; g_eeGeneral.beepLength = (int8_t)v; storageDirty(EE_GENERAL); return 0; }
    // Hardware / connectivity / warnings — Set 3
#if !defined(COLORLCD)
    case CFG_GEN_CONTRAST:   { if (type != T_U16 || len != 2) return NACK_BAD_TYPE; uint16_t v=data[0]|(data[1]<<8); if (v < LCD_CONTRAST_MIN || v > LCD_CONTRAST_MAX) return NACK_OUT_OF_RANGE; g_eeGeneral.contrast = (uint8_t)v; storageDirty(EE_GENERAL); return 0; }
#endif  // COLORLCD radios have no LCD contrast setting
    case CFG_GEN_BT_MODE:    { if (type != T_ENUM || len != 1) return NACK_BAD_TYPE; if (data[0] > 2) return NACK_OUT_OF_RANGE; g_eeGeneral.bluetoothMode = data[0]; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_FAI:        { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_eeGeneral.fai = data[0] ? 1 : 0; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_WARN_MEM:   { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_eeGeneral.disableMemoryWarning = data[0] ? 1 : 0; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_WARN_ALARM: { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_eeGeneral.disableAlarmWarning = data[0] ? 1 : 0; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_WARN_RSSI:  { if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_eeGeneral.disableRssiPoweroffAlarm = data[0] ? 1 : 0; storageDirty(EE_GENERAL); return 0; }
    case CFG_GEN_ALARMS_FLASH:{ if (type != T_BOOL || len != 1) return NACK_BAD_TYPE; g_eeGeneral.alarmsFlash = data[0] ? 1 : 0; storageDirty(EE_GENERAL); return 0; }
    default:
      if (uecfg::Area a = ueCfgArea(id)) return ueCfgAreaSet(a, id, type, data, len);   // R-COMPANION-GAPS (F)
      if (id >= CFG_SWNAME_BASE && id < CFG_SWNAME_BASE + MAX_SWITCHES) {   // Set 3b: switch custom name
        uint16_t i = id - CFG_SWNAME_BASE; if (i >= switchGetMaxSwitches()) return NACK_UNKNOWN_FIELD;
        uint8_t rc = setStrField(g_eeGeneral.switchConfig[i].name, LEN_SWITCH_NAME, type, data, len);
        if (!rc) storageDirty(EE_GENERAL);
        return rc;
      }
      if (id >= CFG_MOD_BASE && id < CFG_MOD_BASE + (NUM_MODULES << 4)) return modSet(id, type, data, len);  // Set 3c
      if (id >= CFG_PRE_POT_BASE && id < CFG_PRE_POT_BASE + MAX_POTS) {   // s33 pot/slider check on/off
        uint8_t i = (uint8_t)(id - CFG_PRE_POT_BASE);
        if (i >= adcGetMaxInputs(ADC_INPUT_FLEX) || !IS_POT_SLIDER_AVAILABLE(i)) return NACK_UNKNOWN_FIELD;
        if (type != T_BOOL || len != 1) return NACK_BAD_TYPE;
        if (data[0]) g_model.potsWarnEnabled |= (potwarnen_t)(1 << i); else g_model.potsWarnEnabled &= (potwarnen_t)~(1 << i);
        storageDirty(EE_MODEL); return 0;
      }
      if (id >= CFG_PRE_SW_BASE && id < CFG_PRE_SW_BASE + 64) {   // s32 pre-flight switch position
        uint8_t sw = (uint8_t)(id - CFG_PRE_SW_BASE);
        if (sw >= switchGetMaxAllSwitches() || !SWITCH_WARNING_ALLOWED(sw)) return NACK_UNKNOWN_FIELD;
        if (type != T_ENUM || len != 1) return NACK_BAD_TYPE;
        if (data[0] > (IS_CONFIG_3POS(sw) ? 3 : 2)) return NACK_OUT_OF_RANGE;
        g_model.setSwitchWarning(sw, ueSwwState(sw, data[0])); storageDirty(EE_MODEL); return 0;
      }
      if (id >= CFG_TRN_BASE)     return cfgSetTrainer(id, type, data, len);   // Set 5 trainer (above CFG_INPUT)
      if (id >= CFG_INPUT_BASE)   return subsystemSet(id, type, data, len);
      if (id >= CFG_SECROW_BASE) return NACK_UNKNOWN_FIELD;      // link rows are read-only
      if (id >= CFG_TMRROW_BASE)  return NACK_UNKNOWN_FIELD;
      if (id >= CFG_TMR_BASE)     return cfgSetTimer(id, type, data, len);
      if (id >= CFG_OUTROW_BASE)  return NACK_UNKNOWN_FIELD;
      if (id >= CFG_OUT_BASE)     return cfgSetOutput(id, type, data, len);
      return NACK_UNKNOWN_FIELD;
  }
}

// ---- Row model (docs/10) ---------------------------------------------------
// A page is a list of rows; each row is a FIELD (editable) or a LINK (opens a
// target page). The radio emits only currently-visible rows (server-side
// isVisible, mirroring EdgeTX colorlcd). buildRowDesc serializes one row;
// pageRow(page, idx) yields the idx-th row with its visibility. (struct RowDef: ue_cfg_core.h)

static const char* const OPTS_TRIMINC[]     = { "Expo","ExFine","Fine","Medium","Coarse" };
static const char* const OPTS_DISPTRIM[]    = { "No","Change","Yes" };
static const char* const OPTS_TMRMODE[]      = { "OFF","ON","Strt","THs","TH%","THt" };
static const char* const OPTS_PERSIST[]     = { "OFF","Flight","Manual" };
static const char* const OPTS_FILTER[]      = { "Global","Off","On" };
static const char* const OPTS_SUBTRIMMODE[] = { "Center","Symmetric" };
static const char* const OPTS_COUNTDOWN[]   = { "Silent","Beeps","Voice","Haptic" };
static const char* const OPTS_TIMERDIR[]    = { "Remain","Elapsed" };
// Set 5 Trainer (radio trainer page): per-stick multiplex mode. Replicates EdgeTX STR_TRNMODE
// (radio/src/gui/colorlcd/radio/radio_trainer.cpp). Module mode (master/slave/jack) lives on the
// MODEL trainer page in EdgeTX and is not shown here; CFG_GEN_TRN_MODE stays defined for that future page.
static const char* const OPTS_TRNMUX[]       = { "Off","+=","Replace" };
// Radio-settings enums (PRD-radio-settings Set 2). Labels are cosmetic — the WRITTEN value is the index,
// which maps to g_eeGeneral's raw enum, so a mislabel is display-only, never corruption.
static const char* const OPTS_BLMODE[]      = { "Off","Keys","Sticks","All","On" };
static const char* const OPTS_STICKMODE[]   = { "Mode 1","Mode 2","Mode 3","Mode 4" };
static const char* const OPTS_UNITS[]       = { "Metric","Imperial" };
static const char* const OPTS_GPSFMT[]      = { "DMS","NMEA" };
static const char* const OPTS_USBMODE[]     = { "Ask","Joystick","Storage","Serial" };
static const char* const OPTS_JACKMODE[]    = { "Ask","Audio","Trainer" };
static const char* const OPTS_COUNTRY[]     = { "America","Japan","Europe" };
static const char* const OPTS_BEEPMODE[]    = { "Quiet","Alarms","No keys","All" };  // BeeperMode -2..1 → idx 0..3
static const char* const OPTS_BTMODE[]       = { "Off","Telemetry","Trainer" };        // BluetoothModes 0..2
#ifndef VOLUME_LEVEL_DEF
#define VOLUME_LEVEL_DEF 12   // universal EdgeTX default; the X7/Pocket target board.h doesn't define it
#endif
#ifndef LCD_CONTRAST_MIN
#define LCD_CONTRAST_MIN 0
#endif
#ifndef LCD_CONTRAST_MAX
#define LCD_CONTRAST_MAX 45
#endif

static void putStr(uint8_t* p, size_t& o, const char* s) {
  uint8_t n = 0; while (s[n]) n++;
  p[o++] = n; for (uint8_t i = 0; i < n; ++i) p[o++] = (uint8_t)s[i];
}
static void putI32(uint8_t* p, size_t& o, int32_t v) {
  p[o++] = v & 0xFF; p[o++] = (v >> 8) & 0xFF; p[o++] = (v >> 16) & 0xFF; p[o++] = (v >> 24) & 0xFF;
}

// Serialize one row to a FIELD_DESC payload (v2 layout, docs/10). Returns length.
static size_t buildRowDesc(uint16_t page, const RowDef& r, uint8_t* p) {
  size_t o = 0;
  p[o++] = r.id & 0xFF;  p[o++] = r.id >> 8;
  p[o++] = page & 0xFF;  p[o++] = page >> 8;
  p[o++] = r.kind; p[o++] = r.type; p[o++] = r.icon;
  putI32(p, o, r.vmin); putI32(p, o, r.vmax); putI32(p, o, r.vstep);
  putStr(p, o, r.label); putStr(p, o, r.unit ? r.unit : "");
  // s70: the caller's buffer is MAX_PAYLOAD bytes; only the options that fit are sent (with room left for the 3-byte
  // tail), so no row can write past it. Today's longest rows, the module Type list (~307 bytes with UE-BLE) and the SF
  // Function list (~293-327 bytes), fit with room to spare; the count below says how many were sent.
  size_t nAt = o++; uint8_t nOpt = 0;
  for (; nOpt < r.optCount; ++nOpt) {
    if (o + 1 + strlen(r.opts[nOpt]) + 3 > MAX_PAYLOAD) { TRACE("UE describe: row %u options cut at %u", (unsigned)r.id, (unsigned)nOpt); break; }
    putStr(p, o, r.opts[nOpt]);
  }
  p[nAt] = nOpt;
  if (r.kind == ROW_LINK || r.kind == ROW_LINE) { p[o++] = r.target & 0xFF; p[o++] = r.target >> 8; }
  if (r.type == T_REF) p[o++] = r.refDomain;
  return o;
}

void mkField(RowDef& r, uint16_t id, uint8_t type, int32_t mn, int32_t mx,
                    int32_t st, const char* label, const char* unit,
                    const char* const* opts, uint8_t nopt, uint8_t icon) {
  r.id=id; r.kind=ROW_FIELD; r.type=type; r.icon=icon; r.vmin=mn; r.vmax=mx; r.vstep=st;
  r.label=label; r.unit=unit; r.opts=opts; r.optCount=nopt; r.target=0; r.visible=true; r.refDomain=0;
}
void mkRef(RowDef& r, uint16_t id, uint8_t domain, int32_t mn, int32_t mx,
                  const char* label, uint8_t icon) {
  r.id=id; r.kind=ROW_FIELD; r.type=T_REF; r.icon=icon; r.vmin=mn; r.vmax=mx; r.vstep=1;
  r.label=label; r.unit=""; r.opts=nullptr; r.optCount=0; r.target=0; r.visible=true; r.refDomain=domain;
}
void mkLink(RowDef& r, uint16_t id, uint16_t target, const char* label, uint8_t icon) {
  r.id=id; r.kind=ROW_LINK; r.type=T_LINK; r.icon=icon; r.vmin=0; r.vmax=0; r.vstep=0;
  r.label=label; r.unit=""; r.opts=nullptr; r.optCount=0; r.target=target; r.visible=true; r.refDomain=0;
}
// Channel/input group header (docs/14): group index in vmin; the app names it.
static const uint16_t CFG_HDR_BASE = 0x0F00;   // pseudo-ids; cfgGet returns 0 (skips value phase)
static void mkHeader(RowDef& r, uint16_t group, const char* label, uint8_t icon) {
  r.id=(uint16_t)(CFG_HDR_BASE+group); r.kind=ROW_HEADER; r.type=T_U8; r.icon=icon;
  r.vmin=group; r.vmax=group; r.vstep=0; r.label=label?label:""; r.unit="";
  r.opts=nullptr; r.optCount=0; r.target=0; r.visible=true; r.refDomain=0;
}
// EdgeTX-style mix/input line (docs/14): value blob formatted app-side.
static void mkLine(RowDef& r, uint16_t id, uint16_t target, uint16_t group, uint8_t icon) {
  r.id=id; r.kind=ROW_LINE; r.type=T_LINK; r.icon=icon; r.vmin=group; r.vmax=group; r.vstep=0;
  r.label=""; r.unit=""; r.opts=nullptr; r.optCount=0; r.target=target; r.visible=true; r.refDomain=0;
}
static const char* chLabel(uint8_t ch1, char* buf) {
  int i=0; buf[i++]='C'; buf[i++]='H';
  if (ch1>=10) buf[i++]=(char)('0'+ch1/10);
  buf[i++]=(char)('0'+ch1%10); buf[i]=0; return buf;
}
// "<prefix> <n>" into buf (n already 1-based).
static const char* numLabel(const char* prefix, uint16_t n, char* buf) {
  int i=0; while (prefix[i]) { buf[i]=prefix[i]; i++; } buf[i++]=' ';
  if (n>=100){ buf[i++]=(char)('0'+n/100); n%=100; buf[i++]=(char)('0'+n/10); buf[i++]=(char)('0'+n%10); }
  else if (n>=10){ buf[i++]=(char)('0'+n/10); buf[i++]=(char)('0'+n%10); }
  else buf[i++]=(char)('0'+n);
  buf[i]=0; return buf;
}
// R-COMPANION-GAPS (c): sensor i's own Unit / Precision rows, shown as EdgeTX's sensor menu shows them.
static bool ueTeCoreVisible(uint16_t i, uint8_t sub) {
  const TelemetrySensor& s = g_model.telemetrySensors[i];
  return uesensors::visible(sub, uesensors::View{ s.type == TELEM_TYPE_CALCULATED, (uint8_t)s.formula, (uint8_t)s.unit });
}
// Build a detail-page field row for a per-item subsystem. Returns false past end.
static bool itemDetailRow(uint16_t base, uint16_t page, uint16_t detailBase, uint16_t idx, RowDef& r, char* buf = nullptr) {
  uint16_t i = (uint16_t)(page - detailBase);
  uint16_t b = (uint16_t)(base + i * ITEM_STRIDE);
  static const char* const OPTS_MULT_[]   = { "Add","Multiply","Replace" };
  static const char* const OPTS_CVTYPE_[]  = { "Standard","Custom" };
  static const char* const OPTS_GVPREC_[] = { "0.","0.0" };
  static const char* const OPTS_GVUNIT_[] = { "—","%" };
  if (base == CFG_INPUT_BASE) switch(idx){
    case 0: mkField(r,b|IN_NAME,  T_STR,0,LEN_EXPOMIX_NAME,1,"Name","",nullptr,0,IC_INPUTS); return true;
    case 1: mkRef(r,b|IN_SRC,   DOM_SOURCE,0,2047,"Source",IC_NONE); return true;
    case 2: mkField(r,b|IN_WEIGHT,T_I16,-100,100,1,"Weight","%",nullptr,0,IC_NONE); return true;
    case 3: mkField(r,b|IN_OFFSET,T_I16,-100,100,1,"Offset","%",nullptr,0,IC_NONE); return true;
    case 4: mkRef(r,b|IN_SWITCH,DOM_SWITCH,-300,300,"Switch",IC_NONE); return true;
    case 5: mkRef(r,b|IN_CURVE, DOM_CURVE,-32,32,"Curve",IC_CURVES); return true;
    default: return false; }
  if (base == CFG_MIX_BASE) switch(idx){
    case 0: mkField(r,b|MX_NAME,  T_STR,0,LEN_EXPOMIX_NAME,1,"Name","",nullptr,0,IC_MIXER); return true;
    case 1: mkField(r,b|MX_DESTCH,T_U16,1,OUT_CHANNELS,1,"Dest ch","",nullptr,0,IC_NONE); return true;
    case 2: mkRef(r,b|MX_SRC,   DOM_SOURCE,0,2047,"Source",IC_NONE); return true;
    case 3: mkField(r,b|MX_WEIGHT,T_I16,MIX_WEIGHT_MIN,MIX_WEIGHT_MAX,1,"Weight","%",nullptr,0,IC_NONE); return true;
    case 4: mkField(r,b|MX_OFFSET,T_I16,MIX_OFFSET_MIN,MIX_OFFSET_MAX,1,"Offset","%",nullptr,0,IC_NONE); return true;
    case 5: mkField(r,b|MX_MULT,  T_ENUM,0,2,1,"Multiplex","",OPTS_MULT_,3,IC_NONE); return true;
    case 6: mkRef(r,b|MX_SWITCH,DOM_SWITCH,-300,300,"Switch",IC_NONE); return true;
    case 7: mkRef(r,b|MX_CURVE, DOM_CURVE,-32,32,"Curve",IC_CURVES); return true;
    default: return false; }
  if (base == CFG_CURVE_BASE) {
    switch(idx){
      case 0: mkField(r,b|CV_NAME,  T_STR,0,LEN_CURVE_NAME,1,"Name","",nullptr,0,IC_CURVES); return true;
      case 1: mkField(r,b|CV_TYPE,  T_ENUM,0,1,1,"Type","",OPTS_CVTYPE_,2,IC_NONE); return true;
      case 2: mkField(r,b|CV_SMOOTH,T_BOOL,0,1,1,"Smooth","",nullptr,0,IC_NONE); return true;
      case 3: mkField(r,b|CV_POINTS,T_I16,3,17,1,"Points","",nullptr,0,IC_NONE); return true;
    }
    // Point Y-value rows (docs/13): one per point, up to the curve's point count.
    uint8_t pt = (uint8_t)(idx - 4);
    if (pt < ue3xCurvePoints((uint8_t)i)) {   // ue3x-arena
      static char lbl[8];  // single-threaded describe: one row built at a time
      char* p = lbl; p = appendStr(p, "Pt "); p = appendInt(p, pt+1); *p = 0;
      mkField(r, (uint16_t)(b|(CV_PT0+pt)), T_I16, -100, 100, 1, lbl, "", nullptr, 0, IC_NONE);
      return true;
    }
    return false;
  }
  if (base == CFG_LS_BASE) switch(idx){
    case 0: mkField(r,b|LS_FUNC,    T_I16,0,60,1,"Function (raw)","",nullptr,0,IC_LS); return true;
    case 1: mkField(r,b|LS_V1,      T_I16,-1024,1024,1,"V1 (raw)","",nullptr,0,IC_NONE); return true;
    case 2: mkField(r,b|LS_V2,      T_I16,-1024,1024,1,"V2 (raw)","",nullptr,0,IC_NONE); return true;
    case 3: mkField(r,b|LS_V3,      T_I16,-1024,1024,1,"V3 (raw)","",nullptr,0,IC_NONE); return true;
    case 4: mkRef(r,b|LS_AND,DOM_SWITCH,-300,300,"AND switch",IC_NONE); return true;
    case 5: mkField(r,b|LS_DELAY,   T_U16,0,250,1,"Delay","",nullptr,0,IC_NONE); return true;
    case 6: mkField(r,b|LS_DURATION,T_U16,0,250,1,"Duration","",nullptr,0,IC_NONE); return true;
    default: return false; }
  if (base == CFG_SF_BASE) {
    // EdgeTX-parity Special Functions (docs/32). Function names mirror the Functions enum
    // (dataconstants.h) with the SAME #if guards, so option index == compiled enum value.
    static const char* const OPTS_SF_FUNC[] = {
      "Override","Trainer","Inst Trim","Reset","Set Timer","Adjust GV","Volume","Set Failsafe",
      "Range Check","Bind","Play Sound","Play Track","Play Value","Lua Script","Bg Music",
      "Bg Music Pause","Vario","Haptic","SD Logs","Backlight","Screenshot","Racing Mode",
#if defined(COLORLCD) || defined(CFN_ONLY)
      "No Touch",
#endif
      "Set Main Screen","Audio Amp Off","RGB Led",
#if defined(VIDEO_SWITCH) || defined(CFN_ONLY)
      "LCD to Video",
#endif
#if defined(FUNCTION_SWITCHES) || defined(CFN_ONLY)
      "Push Switch",
#endif
      "No Keys","Test",
    };
    static_assert(sizeof(OPTS_SF_FUNC)/sizeof(OPTS_SF_FUNC[0]) == FUNC_MAX+1,
                  "OPTS_SF_FUNC out of sync with Functions enum");
    // Spot-check a few anchors so any silent reordering upstream is caught at compile time.
    static_assert(FUNC_PLAY_SOUND==10 && FUNC_HAPTIC==17 && FUNC_RESET==3, "Functions enum drift");
    static const char* const OPTS_SF_SOUND[] = {   // TR_FUNCSOUNDS (audio.h AU_SPECIAL_SOUND_*)
      "Beep1","Beep2","Beep3","Warn1","Warn2","Cheep","Ratata","Tick","Siren","Ring",
      "SciFi","Robot","Chirp","Tada","Crickt","AlmClk" };
    static const char* const OPTS_SF_RESET[]  = { "Timer1","Timer2","Timer3","Flight","Telemetry","Trims" };
    static const char* const OPTS_SF_MODULE[] = { "Internal","External" };

    uint8_t func = (uint8_t)customFnAddress((uint8_t)i)->func;   // ue3x-arena
    SfParamKind k = sfParamKind(func);
    // Build the row order for this function: Switch, Function, [param rows], [Repeat], Enabled.
    uint8_t subs[8]; uint8_t n=0;
    subs[n++]=SF_SWITCH; subs[n++]=SF_FUNC;
    if (k==SFP_CHVAL||k==SFP_TIMERVAL||k==SFP_GVAR) { subs[n++]=SF_PARAM2; subs[n++]=SF_PARAM; }
    else if (k!=SFP_NONE) { subs[n++]=SF_PARAM; }
    if (HAS_REPEAT_PARAM(func)) subs[n++]=SF_REPEAT;
    subs[n++]=SF_ENABLE;
    if (idx>=n) return false;
    switch(subs[idx]){
      case SF_SWITCH: mkRef(r,b|SF_SWITCH,DOM_SWITCH,-300,300,"Switch",IC_SF); return true;
      case SF_FUNC:   mkField(r,b|SF_FUNC,T_ENUM,0,FUNC_MAX,1,"Function","",OPTS_SF_FUNC,(uint8_t)(FUNC_MAX+1),IC_SF); return true;
      // Repeat: EdgeTX renders -1="!1x", 0="1x", 1..60="Ns". unit "@rpt" tells the app to label it so
      // (docs/40) — otherwise a raw signed spinner reads as "negative"/"2" instead of "!1x"/"2s".
      case SF_REPEAT: mkField(r,b|SF_REPEAT,T_I16,-1,60,1,"Repeat","@rpt",nullptr,0,IC_NONE); return true;
      case SF_ENABLE: mkField(r,b|SF_ENABLE,T_BOOL,0,1,1,"Enabled","",nullptr,0,IC_NONE); return true;
      case SF_PARAM2:
        if (k==SFP_CHVAL)        mkField(r,b|SF_PARAM2,T_I16,0,MAX_OUTPUT_CHANNELS-1,1,"Channel","",nullptr,0,IC_NONE);
        else if (k==SFP_TIMERVAL)mkField(r,b|SF_PARAM2,T_I16,0,2,1,"Timer","",nullptr,0,IC_NONE);
        else if (k==SFP_GVAR)    mkField(r,b|SF_PARAM2,T_I16,0,MAX_GVARS-1,1,"Global var","",nullptr,0,IC_NONE);
        else return false;
        return true;
      case SF_PARAM:
        switch(k){
          case SFP_SOUND:  mkField(r,b|SF_PARAM,T_ENUM,0,15,1,"Sound","",OPTS_SF_SOUND,16,IC_NONE); return true;
          case SFP_SOURCE: mkRef(r,b|SF_PARAM,DOM_SOURCE,0,2047,"Source",IC_NONE); return true;
          case SFP_FILE:   mkField(r,b|SF_PARAM,T_STR,0,LEN_FUNCTION_NAME,1,"File","",nullptr,0,IC_NONE); return true;
          case SFP_HAPTIC: mkField(r,b|SF_PARAM,T_I16,0,3,1,"Strength","",nullptr,0,IC_NONE); return true;
          case SFP_SCREEN: mkField(r,b|SF_PARAM,T_I16,0,4,1,"Screen","",nullptr,0,IC_NONE); return true;
          case SFP_RESET:  mkField(r,b|SF_PARAM,T_ENUM,0,5,1,"Reset","",OPTS_SF_RESET,6,IC_NONE); return true;
          case SFP_MODULE: mkField(r,b|SF_PARAM,T_ENUM,0,1,1,"Module","",OPTS_SF_MODULE,2,IC_NONE); return true;
          case SFP_CHVAL:  mkField(r,b|SF_PARAM,T_I16,-125,125,1,"Value","",nullptr,0,IC_NONE); return true;
          case SFP_TIMERVAL: mkField(r,b|SF_PARAM,T_I16,0,32767,1,"Value","s",nullptr,0,IC_NONE); return true;
          case SFP_GVAR:   mkField(r,b|SF_PARAM,T_I16,-1024,1024,1,"Value","",nullptr,0,IC_NONE); return true;
          default: return false;
        }
    }
    return false;
  }
  if (base == CFG_GVAR_BASE) switch(idx){
    case 0: mkField(r,b|GV_NAME, T_STR,0,LEN_GVAR_NAME,1,"Name","",nullptr,0,IC_GVARS); return true;
    case 1: mkField(r,b|GV_MIN,  T_I16,-1024,1024,1,"Min","",nullptr,0,IC_NONE); return true;
    case 2: mkField(r,b|GV_MAX,  T_I16,-1024,1024,1,"Max","",nullptr,0,IC_NONE); return true;
    case 3: mkField(r,b|GV_POPUP,T_BOOL,0,1,1,"Popup","",nullptr,0,IC_NONE); return true;
    case 4: mkField(r,b|GV_PREC, T_ENUM,0,1,1,"Precision","",OPTS_GVPREC_,2,IC_NONE); return true;
    case 5: mkField(r,b|GV_UNIT, T_ENUM,0,1,1,"Unit","",OPTS_GVUNIT_,2,IC_NONE); return true;
    default: return false; }
  if (base == CFG_FM_BASE) switch(idx){
    case 0: mkField(r,b|FM_NAME,   T_STR,0,LEN_FLIGHT_MODE_NAME,1,"Name","",nullptr,0,IC_FLIGHTMODES); return true;
    case 1: mkRef(r,b|FM_SWITCH,DOM_SWITCH,-300,300,"Switch",IC_NONE); return true;
    case 2: mkField(r,b|FM_FADEIN, T_U16,0,250,1,"Fade in","",nullptr,0,IC_NONE); return true;
    case 3: mkField(r,b|FM_FADEOUT,T_U16,0,250,1,"Fade out","",nullptr,0,IC_NONE); return true;
    default: return false; }
  if (base == CFG_TELEM_BASE) switch(idx){
    case 0: mkField(r,b|TE_LABEL,T_STR,0,TELEM_LABEL_LEN,1,"Label","",nullptr,0,IC_TELEM); return true;
    // R-COMPANION-GAPS (c): Unit / Precision shown when EdgeTX's sensor menu shows them (uesensors::visible)
    case 1: mkField(r,b|TE_UNIT, T_U16,0,60,1,"Unit (raw)","",nullptr,0,IC_NONE); r.visible=ueTeCoreVisible(i,TE_UNIT); return true;
    case 2: mkField(r,b|TE_PREC, T_ENUM,0,2,1,"Precision","",nullptr,0,IC_NONE); r.visible=ueTeCoreVisible(i,TE_PREC); return true;
    default: return UE_CFG_AREAS[uecfg::AREA_SENSORS].row(page, (uint16_t)(idx - 3), r, buf); }   // R-COMPANION-GAPS (c) tail (buf: pageRow's)
  return false;
}

// ---- EdgeTX-style grouped Mixes/Inputs (docs/14) ---------------------------
// The list is a virtual sequence: a HEADER before the first line of each channel/
// input group, then a LINE per used item (items are packed + group-sorted). We map
// a linear row index onto that sequence (O(n), n small, paced).
static bool mixRowAt(uint16_t idx, RowDef& r, char* buf) {
  uint8_t used = getMixCount(); uint16_t row = 0; int prevCh = -1;
  for (uint8_t i = 0; i < used; ++i) {
    uint8_t ch = ue3xMix(i)->destCh;   // ue3x-arena
    if ((int)ch != prevCh) {
      if (row == idx) { chLabel((uint8_t)(ch+1), buf); mkHeader(r, ch, buf, IC_MIXER); return true; }
      row++; prevCh = ch;
    }
    if (row == idx) { mkLine(r,(uint16_t)(CFG_MIX_BASE+i*ITEM_STRIDE+SUB_SUMMARY),
                              (uint16_t)(PAGE_MIX_BASE+i), ch, IC_MIXER); return true; }
    row++;
  }
  return false;
}
static bool inputRowAt(uint16_t idx, RowDef& r, char* buf) {
  uint8_t used = listUsedExpos(); uint16_t row = 0; int prevIn = -1;
  for (uint8_t i = 0; i < used; ++i) {
    uint8_t in = ue3xExpo(i)->chn;   // ue3x-arena
    if ((int)in != prevIn) {
      if (row == idx) { size_t n=strTrim(ue3xInputName(in),LEN_INPUT_NAME,buf);   // ue3x-arena
        buf[n]=0;   // ue3x-sec (S-29): strTrim() ends nothing; a full-length name ran on into the stack
        if(!n){char*p=buf;p=appendStr(p,"In");p=appendInt(p,in+1);*p=0;} mkHeader(r,in,buf,IC_INPUTS); return true; }
      row++; prevIn = in;
    }
    if (row == idx) { mkLine(r,(uint16_t)(CFG_INPUT_BASE+i*ITEM_STRIDE+SUB_SUMMARY),
                             (uint16_t)(PAGE_INPUT_BASE+i), in, IC_INPUTS); return true; }
    row++;
  }
  return false;
}

static bool uePeerSensorOps();   // R-COMPANION-GAPS (c), below s_peerCaps
// Fill r with the idx-th row of `page` (buf holds any generated label). Returns
// false when idx is past the last row. Sets r.visible (server-side conditional).
static bool pageRow(uint16_t page, uint16_t idx, RowDef& r, char* buf) {
  // per-item subsystem detail pages (docs/11)
  if (page >= PAGE_INPUT_BASE && page < PAGE_INPUT_BASE + MAX_EXPOS)            return itemDetailRow(CFG_INPUT_BASE, page, PAGE_INPUT_BASE, idx, r);
  if (page >= PAGE_MIX_BASE   && page < PAGE_MIX_BASE   + MAX_MIXERS)           return itemDetailRow(CFG_MIX_BASE,   page, PAGE_MIX_BASE,   idx, r);
  if (page >= PAGE_CURVE_BASE && page < PAGE_CURVE_BASE + MAX_CURVES)           return itemDetailRow(CFG_CURVE_BASE, page, PAGE_CURVE_BASE, idx, r);
  if (page >= PAGE_LS_BASE    && page < PAGE_LS_BASE    + MAX_LOGICAL_SWITCHES) return itemDetailRow(CFG_LS_BASE,    page, PAGE_LS_BASE,    idx, r);
  if (page >= PAGE_SF_BASE    && page < PAGE_SF_BASE    + MAX_SPECIAL_FUNCTIONS)return itemDetailRow(CFG_SF_BASE,    page, PAGE_SF_BASE,    idx, r);
  if (page >= PAGE_GVAR_BASE  && page < PAGE_GVAR_BASE  + MAX_GVARS)            return itemDetailRow(CFG_GVAR_BASE,  page, PAGE_GVAR_BASE,  idx, r);
  if (page >= PAGE_FM_BASE    && page < PAGE_FM_BASE    + MAX_FLIGHT_MODES)     return itemDetailRow(CFG_FM_BASE,    page, PAGE_FM_BASE,    idx, r);
  if (page >= PAGE_TELEM_BASE && page < PAGE_TELEM_BASE + MAX_TELEMETRY_SENSORS)return itemDetailRow(CFG_TELEM_BASE, page, PAGE_TELEM_BASE, idx, r, buf);

  if (page >= PAGE_OUT_BASE && page < PAGE_OUT_BASE + OUT_CHANNELS) {
    uint8_t ch = (uint8_t)(page - PAGE_OUT_BASE);
    uint16_t b = (uint16_t)(CFG_OUT_BASE | (ch << 4));
    switch (idx) {
      case 0: mkField(r, b|OUT_NAME,       T_STR,  0, LEN_CHANNEL_NAME, 1, "Name", "", nullptr,0, IC_CHANNEL); return true;
      case 1: mkField(r, b|OUT_SUBTRIM,    T_I16, -100,100,1, "Subtrim", "", nullptr,0, IC_NONE); return true;
      case 2: mkField(r, b|OUT_MIN,        T_I16, -150,0,1,   "Min", "%", nullptr,0, IC_NONE); return true;
      case 3: mkField(r, b|OUT_MAX,        T_I16, 0,150,1,    "Max", "%", nullptr,0, IC_NONE); return true;
      case 4: mkField(r, b|OUT_REVERSE,    T_BOOL, 0,1,1,     "Inverted", "", nullptr,0, IC_NONE); return true;
      case 5: mkField(r, b|OUT_CURVE,      T_I16, -MAX_CURVES,MAX_CURVES,1, "Curve", "", nullptr,0, IC_CURVES); return true;
      case 6: mkField(r, b|OUT_PPMCENTER,  T_I16, 1000,2000,1,"PPM center", "us", nullptr,0, IC_NONE); return true;
      case 7: mkField(r, b|OUT_SUBTRIMMODE,T_ENUM, 0,1,1,     "Subtrim mode", "", OPTS_SUBTRIMMODE,2, IC_NONE); return true;
      default: return false;
    }
  }
  if (page >= PAGE_TIMER_BASE && page < PAGE_TIMER_BASE + NUM_TIMERS) {
    uint8_t k = (uint8_t)(page - PAGE_TIMER_BASE);
    uint16_t b = (uint16_t)(CFG_TMR_BASE | (k << 4));
    bool on = (g_model.timers[k].mode & 0x07) != 0;
    switch (idx) {
      case 0: mkField(r, b|TMR_NAME,     T_STR, 0, LEN_TIMER_NAME, 1, "Name", "", nullptr,0, IC_TIMERS); return true;
      case 1: mkField(r, b|TMR_MODE,     T_ENUM, 0,5,1, "Mode", "", OPTS_TMRMODE,6, IC_NONE); return true;
      // s31 (ADR-0034): EdgeTX's timer switch — the timer counts only while it's on (Strt: it starts the timer).
      case 2: mkRef(r, b|TMR_SWITCH, DOM_SWITCH, SWSRC_FIRST_IN_MIXES, SWSRC_LAST_IN_MIXES, "Switch", IC_NONE); r.visible=on; return true;
      case 3: mkField(r, b|TMR_START,    T_U16, 0,3600,5, "Start", "s", nullptr,0, IC_NONE); r.visible=on; return true;
      case 4: mkField(r, b|TMR_MINBEEP,  T_BOOL, 0,1,1, "Minute beep", "", nullptr,0, IC_NONE); r.visible=on; return true;
      case 5: mkField(r, b|TMR_COUNTDOWN,T_ENUM, 0,3,1, "Countdown", "", OPTS_COUNTDOWN,4, IC_NONE); r.visible=on; return true;
      case 6: mkField(r, b|TMR_PERSIST,  T_ENUM, 0,2,1, "Persistent", "", OPTS_PERSIST,3, IC_NONE); r.visible=on; return true;
      case 7: mkField(r, b|TMR_DIR,      T_ENUM, 0,1,1, "Direction", "", OPTS_TIMERDIR,2, IC_NONE); r.visible=on; return true;
      default: return false;
    }
  }
  // Set 3c — per-module RF detail: type / RX channels / channel start / failsafe (+ app-side Bind/Range).
  if (page >= PAGE_MOD_BASE && page < PAGE_MOD_BASE + NUM_MODULES) {
    uint8_t m = (uint8_t)(page - PAGE_MOD_BASE);
    uint16_t b = (uint16_t)(CFG_MOD_BASE | (m << 4));
    uint8_t nType = ueModTypeOpts(m);
    switch (idx) {
      case 0: mkField(r, b|MOD_TYPE,     T_ENUM, 0, nType-1, 1, "Type", "", s_modTypeOpts, nType, IC_GENERAL); return true;
      case 1: mkField(r, b|MOD_CHANNELS, T_U16, 8,16,1, "RX channels", "", nullptr,0, IC_NONE); return true;
      case 2: mkField(r, b|MOD_CHSTART,  T_U16, 0,24,1, "First channel", "", nullptr,0, IC_NONE); return true;
      case 3: mkField(r, b|MOD_FAILSAFE, T_ENUM, 0,4,1, "Failsafe", "", OPTS_FAILSAFE,5, IC_NONE); return true;
      default: return UE_CFG_AREAS[uecfg::AREA_MODULE].row(page, (uint16_t)(idx - 4), r, buf);   // R-COMPANION-GAPS (b) tail
    }
  }
  switch (page) {
    case PAGE_MODEL_SETUP:
      switch (idx) {
        case 0: mkField(r, CFG_MODEL_NAME, T_STR, 0, LEN_MODEL_NAME, 1, "Model name", "", nullptr,0, IC_GENERAL); return true;
        case 1: mkLink(r, CFG_TMRROW_BASE+0, PAGE_TIMER_BASE+0, "Timer 1", IC_TIMERS); return true;
        case 2: mkLink(r, CFG_TMRROW_BASE+1, PAGE_TIMER_BASE+1, "Timer 2", IC_TIMERS); return true;
        case 3: mkLink(r, CFG_TMRROW_BASE+2, PAGE_TIMER_BASE+2, "Timer 3", IC_TIMERS); return true;
        case 4: mkLink(r, CFG_SECROW_BASE+SEC_TRIMS,    PAGE_TRIMS,    "Trims", IC_TRIMS); return true;
        case 5: mkLink(r, CFG_SECROW_BASE+SEC_THROTTLE, PAGE_THROTTLE, "Throttle", IC_THROTTLE); return true;
        case 6: mkLink(r, CFG_SECROW_BASE+SEC_PREFLIGHT, PAGE_PREFLIGHT, "Pre-flight checks", IC_GENERAL); return true;   // s32
        case 7: mkLink(r, CFG_SECROW_BASE+SEC_OTHER,    PAGE_OTHER,    "Other", IC_GENERAL); return true;
        case 8: mkLink(r, CFG_SECROW_BASE+SEC_RF_INT, PAGE_MOD_BASE+0, "Internal RF", IC_GENERAL); return true;
        case 9: mkLink(r, CFG_SECROW_BASE+SEC_RF_EXT, PAGE_MOD_BASE+1, "External RF", IC_GENERAL); return true;
        case 10: mkLink(r, CFG_SECROW_BASE+SEC_TRAINER, PAGE_MTRAINER, "Trainer", IC_GENERAL); return true;   // s31
        default: return UE_CFG_AREAS[uecfg::AREA_CHECKLIST].row(page, (uint16_t)(idx - 11), r, buf);   // R-COMPANION-GAPS (a) tail
      }
    case PAGE_OUTPUTS:
      if (idx >= OUT_CHANNELS) return false;
      mkLink(r, (uint16_t)(CFG_OUTROW_BASE+idx), (uint16_t)(PAGE_OUT_BASE+idx),
             chLabel((uint8_t)(idx+1), buf), IC_CHANNEL);
      return true;
    case PAGE_TELEM_ALARMS: {   // s35 (ADR-0037): labelled for the link in use (RSSI dB / RQly % ...), like EdgeTX
      static char lowL[24], critL[24];
      rxStatStruct* rx = getRxStatLabels();
      *appendStr(appendStr(lowL, rx->label), " low alarm") = '\0';          // appendStr doesn't terminate
      *appendStr(appendStr(critL, rx->label), " critical alarm") = '\0';
      switch (idx) {
        case 0: mkField(r, CFG_TEL_WARN, T_U16, 0, 100, 1, lowL,  rx->unit, nullptr,0, IC_TELEM); return true;
        case 1: mkField(r, CFG_TEL_CRIT, T_U16, 0, 100, 1, critL, rx->unit, nullptr,0, IC_NONE); return true;
        case 2: mkField(r, CFG_TEL_NOALARM, T_BOOL, 0,1,1, "Disable telemetry alarms", "", nullptr,0, IC_NONE); return true;
#if defined(VARIO)
        // s36 (ADR-0038): EdgeTX MODEL › TELEMETRY › Vario. Range/centre rows only once a source is chosen.
        case 3: { uint8_t n = ueVarioOpts(); mkField(r, CFG_VAR_SOURCE, T_ENUM, 0, n - 1, 1, "Vario source", "", s_varOpts, n, IC_TELEM); return true; }
        case 4: mkField(r, CFG_VAR_MIN,  T_I16, -17, -3, 1, "Vario range low",  "m/s", nullptr,0, IC_NONE); r.visible = g_model.varioData.source != 0; return true;
        case 5: mkField(r, CFG_VAR_MAX,  T_I16,   3, 17, 1, "Vario range high", "m/s", nullptr,0, IC_NONE); r.visible = g_model.varioData.source != 0; return true;
        case 6: mkField(r, CFG_VAR_CMIN, T_I16, -21, 10, 1, "Vario centre low",  "dm/s", nullptr,0, IC_NONE); r.visible = g_model.varioData.source != 0; return true;
        case 7: mkField(r, CFG_VAR_CMAX, T_I16, -10, 20, 1, "Vario centre high", "dm/s", nullptr,0, IC_NONE); r.visible = g_model.varioData.source != 0; return true;
        case 8: mkField(r, CFG_VAR_CTONE, T_ENUM, 0,1,1, "Vario centre", "", OPTS_VARCTONE, 2, IC_NONE); r.visible = g_model.varioData.source != 0; return true;
#endif
        default: return false;
      }
    }
    case PAGE_PREFLIGHT: {  // s32 (ADR-0035): EdgeTX MODEL SETUP › Pre-start checks — throttle, then each switch
      bool thrWarn = !g_model.disableThrottleWarning;
      switch (idx) {
        case 0: mkField(r, CFG_THR_WARNING, T_BOOL, 0,1,1, "Throttle warning", "", nullptr,0, IC_THROTTLE); return true;
        case 1: mkField(r, CFG_PRE_THRCUST, T_BOOL, 0,1,1, "Custom throttle position", "", nullptr,0, IC_NONE); r.visible=thrWarn; return true;
        case 2: mkField(r, CFG_PRE_THRPOS,  T_I16, -100,100,1, "Throttle position", "%", nullptr,0, IC_NONE);
                r.visible = thrWarn && g_model.enableCustomThrottleWarning; return true;
        default: {
          uint8_t nSw = uePreSwitchCount();
          if (idx >= 3 + nSw) {   // s33: pots & sliders after the switches
            uint8_t k = (uint8_t)(idx - 3 - nSw);
            if (k == 0) { mkField(r, CFG_PRE_POTMODE, T_ENUM, 0, 2, 1, "Pots & sliders", "", OPTS_POTWARN, 3, IC_NONE); return true; }
            int8_t p = uePrePot((uint8_t)(k - 1)); if (p < 0) return false;
            mkField(r, (uint16_t)(CFG_PRE_POT_BASE + p), T_BOOL, 0, 1, 1,
                    getAnalogShortLabel(adcGetInputOffset(ADC_INPUT_FLEX) + p), "", nullptr, 0, IC_NONE);
            r.visible = g_model.potsWarnMode != POTS_WARN_OFF; return true;
          }
          int8_t sw = uePreSwitch((uint8_t)(idx - 3)); if (sw < 0) return false;
          bool three = IS_CONFIG_3POS(sw);
          mkField(r, (uint16_t)(CFG_PRE_SW_BASE + sw), T_ENUM, 0, three ? 3 : 2, 1, switchGetDefaultName(sw), "",
                  three ? OPTS_SWW3 : OPTS_SWW2, three ? 4 : 3, IC_NONE);
          return true;
        }
      }
    }
    case PAGE_MTRAINER: {   // s31 (ADR-0034): EdgeTX MODEL SETUP › Trainer. Slave PPM rows only in Slave/Jack.
      bool slave = g_model.trainerData.mode == TRAINER_MODE_SLAVE;
      uint8_t n = ueTrnModeOpts();
      switch (idx) {
        case 0: mkField(r, CFG_MTRN_MODE,    T_ENUM, 0, n-1, 1, "Mode", "", s_trnModeOpts, n, IC_GENERAL); return true;
        case 1: mkField(r, CFG_MTRN_CHSTART, T_U16, 1, 25, 1, "First channel", "", nullptr,0, IC_NONE); r.visible=slave; return true;
        case 2: mkField(r, CFG_MTRN_CHCOUNT, T_U16, 4, 8 + MAX_TRAINER_CHANNELS_M8, 1, "Channels", "", nullptr,0, IC_NONE); r.visible=slave; return true;
        case 3: mkField(r, CFG_MTRN_FRAME,   T_U16, 12500, 40000, 500, "PPM frame", "us", nullptr,0, IC_NONE); r.visible=slave; return true;
        case 4: mkField(r, CFG_MTRN_DELAY,   T_U16, 100, 800, 50, "PPM delay", "us", nullptr,0, IC_NONE); r.visible=slave; return true;
        case 5: mkField(r, CFG_MTRN_POL,     T_ENUM, 0, 1, 1, "Polarity", "", OPTS_PPMPOL, 2, IC_NONE); r.visible=slave; return true;
        default: return false;
      }
    }
    case PAGE_TRIMS:
      switch (idx) {
        case 0: mkField(r, CFG_TRIM_INC,      T_ENUM, 0,4,1, "Trim increment", "", OPTS_TRIMINC,5, IC_NONE); return true;
        case 1: mkField(r, CFG_DISPLAY_TRIMS, T_ENUM, 0,2,1, "Display trims", "", OPTS_DISPTRIM,3, IC_NONE); return true;
        case 2: mkField(r, CFG_EXTENDED_TRIMS,T_BOOL, 0,1,1, "Extended trims", "", nullptr,0, IC_NONE); return true;
        default: return false;
      }
    case PAGE_THROTTLE:
      switch (idx) {
        case 0: mkField(r, CFG_THR_REVERSED, T_BOOL, 0,1,1, "Reversed", "", nullptr,0, IC_THROTTLE); return true;
        case 1: mkField(r, CFG_THR_TRIM,     T_BOOL, 0,1,1, "Trim", "", nullptr,0, IC_NONE); return true;
        default: return false;
      }
    case PAGE_OTHER:
      switch (idx) {
        case 0: mkField(r, CFG_JITTER_FILTER, T_ENUM, 0,2,1, "ADC jitter filter", "", OPTS_FILTER,3, IC_NONE); return true;
        case 1: mkField(r, CFG_USE_GF, T_BOOL, 0,1,1, "Use global functions", "", nullptr,0, IC_NONE); return true;   // s36
        default: return false;
      }
    // Radio Setup (g_eeGeneral scalars) — PRD-radio-settings Set 2. Direct raw fields; typed writes.
    case PAGE_RADIO_SETUP:
      switch (idx) {
        case 0:  mkField(r, CFG_GEN_BL_MODE,    T_ENUM, 0,4,1, "Backlight mode", "",  OPTS_BLMODE,5,    IC_GENERAL); return true;
        case 1:  mkField(r, CFG_GEN_BL_BRIGHT,  T_U16,  0,100,5,"Brightness",     "",  nullptr,0,        IC_NONE);    return true;
        case 2:  mkField(r, CFG_GEN_KEYS_BL,    T_BOOL, 0,1,1,  "Keys backlight", "",  nullptr,0,        IC_NONE);    return true;
        case 3:  mkField(r, CFG_GEN_INACTIVITY, T_U16,  0,250,1,"Inactivity",     "min",nullptr,0,       IC_NONE);    return true;
        case 4:  mkField(r, CFG_GEN_STICK_MODE, T_ENUM, 0,3,1,  "Stick mode",     "",  OPTS_STICKMODE,4, IC_NONE);    return true;
        case 5:  mkField(r, CFG_GEN_TIMEZONE,   T_I16, -16,15,1,"Timezone",       "h", nullptr,0,        IC_NONE);    return true;
        case 6:  mkField(r, CFG_GEN_ADJUST_RTC, T_BOOL, 0,1,1,  "Adjust RTC (GPS)","", nullptr,0,        IC_NONE);    return true;
        case 7:  mkField(r, CFG_GEN_UNITS,      T_ENUM, 0,1,1,  "Units",          "",  OPTS_UNITS,2,     IC_NONE);    return true;
        case 8:  mkField(r, CFG_GEN_GPS_FORMAT, T_ENUM, 0,1,1,  "GPS format",     "",  OPTS_GPSFMT,2,    IC_NONE);    return true;
        case 9:  mkField(r, CFG_GEN_BATT_WARN,  T_U16,  40,120,1,"Battery low",   "dV",nullptr,0,        IC_NONE);    return true;
        case 10: mkField(r, CFG_GEN_USB_MODE,   T_ENUM, 0,3,1,  "USB mode",       "",  OPTS_USBMODE,4,   IC_NONE);    return true;
        case 11: mkField(r, CFG_GEN_JACK_MODE,  T_ENUM, 0,2,1,  "Jack mode",      "",  OPTS_JACKMODE,3,  IC_NONE);    return true;
        case 12: mkField(r, CFG_GEN_COUNTRY,    T_ENUM, 0,2,1,  "Country",        "",  OPTS_COUNTRY,3,   IC_NONE);    return true;
        case 13: mkField(r, CFG_GEN_AUDIO_MUTE, T_BOOL, 0,1,1,  "Auto audio mute","",  nullptr,0,        IC_NONE);    return true;
        case 14: mkField(r, CFG_GEN_SILENT_BOOT,T_BOOL, 0,1,1,  "Silent boot",    "",  nullptr,0,        IC_NONE);    return true;
        case 15: mkField(r, CFG_GEN_RTC_WARN,   T_BOOL, 0,1,1,  "Disable RTC warn","", nullptr,0,        IC_NONE);    return true;
        // Sound "feel" (Set 2b — CUST-transformed fields, converted in cfgGet/cfgSet)
        case 16: mkField(r, CFG_GEN_VOLUME,     T_U16,  0,VOLUME_LEVEL_MAX,1,"Volume","",  nullptr,0,    IC_NONE);   return true;
        case 17: mkField(r, CFG_GEN_PITCH,      T_U16,  0,20,1, "Speaker pitch",  "",  nullptr,0,        IC_NONE);   return true;
        case 18: mkField(r, CFG_GEN_BEEP_MODE,  T_ENUM, 0,3,1,  "Beeps",          "",  OPTS_BEEPMODE,4,  IC_NONE);   return true;
        case 19: mkField(r, CFG_GEN_BEEP_VOL,   T_I16, -2,2,1,  "Beep volume",    "",  nullptr,0,        IC_NONE);   return true;
        case 20: mkField(r, CFG_GEN_BEEP_LEN,   T_I16, -2,2,1,  "Beep length",    "",  nullptr,0,        IC_NONE);   return true;
        case 21: mkField(r, CFG_GEN_WAV_VOL,    T_I16, -2,2,1,  "Wav volume",     "",  nullptr,0,        IC_NONE);   return true;
        case 22: mkField(r, CFG_GEN_HAPTIC_MODE,T_ENUM, 0,3,1,  "Haptic",         "",  OPTS_BEEPMODE,4,  IC_NONE);   return true;
        case 23: mkField(r, CFG_GEN_HAPTIC_STR, T_I16, -2,2,1,  "Haptic strength","",  nullptr,0,        IC_NONE);   return true;
        case 24: mkField(r, CFG_GEN_HAPTIC_LEN, T_I16, -2,2,1,  "Haptic length",  "",  nullptr,0,        IC_NONE);   return true;
#if defined(RTCLOCK)
        case 25: mkField(r, CFG_GEN_RTC_NOW,    T_STR,  0,ueclock::LEN,1,"Date & time","",  nullptr,0,    IC_NONE);   return true;   // R-RADIO-CLOCK
        default: return UE_CFG_AREAS[uecfg::AREA_RADIO].row(page, (uint16_t)(idx - 26), r, buf);   // R-COMPANION-GAPS (d) tail
#else
        default: return UE_CFG_AREAS[uecfg::AREA_RADIO].row(page, (uint16_t)(idx - 25), r, buf);   // R-COMPANION-GAPS (d) tail
#endif
      }
    // Hardware / connectivity / warnings — Set 3.
    case PAGE_RADIO_HW:
      switch (idx) {
        case 0: mkField(r, CFG_GEN_CONTRAST,    T_U16, LCD_CONTRAST_MIN,LCD_CONTRAST_MAX,1,"LCD contrast","", nullptr,0, IC_GENERAL); return true;
        case 1: mkField(r, CFG_GEN_BT_MODE,     T_ENUM, 0,2,1,  "Bluetooth",         "", OPTS_BTMODE,3,  IC_NONE); return true;
        case 2: mkField(r, CFG_GEN_ALARMS_FLASH,T_BOOL, 0,1,1,  "Alarms flash",      "", nullptr,0,      IC_NONE); return true;
        case 3: mkField(r, CFG_GEN_FAI,         T_BOOL, 0,1,1,  "FAI mode",          "", nullptr,0,      IC_NONE); return true;
        case 4: mkField(r, CFG_GEN_WARN_MEM,    T_BOOL, 0,1,1,  "Disable memory warn","",nullptr,0,      IC_NONE); return true;
        case 5: mkField(r, CFG_GEN_WARN_ALARM,  T_BOOL, 0,1,1,  "Disable alarm warn","", nullptr,0,      IC_NONE); return true;
        case 6: mkField(r, CFG_GEN_WARN_RSSI,   T_BOOL, 0,1,1,  "Disable RSSI-off warn","",nullptr,0,    IC_NONE); return true;
        default: return UE_CFG_AREAS[uecfg::AREA_RADIO].row(page, (uint16_t)(idx - 7), r, buf);   // R-COMPANION-GAPS (d) tail
      }
    // Switch naming (Set 3b): one editable 3-char name row per physical switch (label = default name).
    case PAGE_RADIO_SWITCHES:
      if (idx >= switchGetMaxSwitches()) return false;   // no area tail here: a 1.8.1 app draws every row as a name box (plan §8)
      mkField(r, (uint16_t)(CFG_SWNAME_BASE + idx), T_STR, 0, LEN_SWITCH_NAME, 1,
              switchGetDefaultName(idx), "", nullptr, 0, IC_NONE);
      return true;

    case PAGE_RADIO_TRAINER: {   // Set 5: EdgeTX radio trainer page — per-stick [mode|source|weight] table
      // Replicates radio/src/gui/colorlcd/radio/radio_trainer.cpp: one row per main stick, labelled by the
      // stick's control (Ail/Ele/Thr/Rud, stick-mode aware), each carrying the multiplex mode, the source
      // trainer channel (CH1..CH4) and the student weight. Module mode (master/slave/jack) is the MODEL
      // trainer page in EdgeTX, not shown here. Calibration is an action button added app-side.
      uint8_t nSticks = adcGetMaxInputs(ADC_INPUT_MAIN); if (nSticks > 4) nSticks = 4;   // trainer.mix[4]
      if (idx >= nSticks) return false;
      uint8_t ch = inputMappingChannelOrder(idx);              // display order -> mix[] index
      uint16_t fid = (uint16_t)(CFG_TRN_BASE | (ch << 4));     // base id; app derives |TRN_{MUX,SRC,WEIGHT}
      const char* lbl = getMainControlLabel(ch);               // "Ail"/"Ele"/"Thr"/"Rud"
      // ROW_TRN: opts = multiplex modes (Off/+=/Replace); vmin..vmax = source-channel range (0..3 = CH1..CH4).
      mkField(r, fid, T_ENUM, 0, 3, 1, lbl ? lbl : "", "%", OPTS_TRNMUX, 3, IC_NONE);
      r.kind = ROW_TRN;
      return true;
    }
    // ---- per-item list pages (docs/11): one LINK row per item ----
    // Inputs/Mixes are channel/input-grouped EdgeTX-style (docs/14): interleaved
    // HEADER + LINE rows, used items only.
    // R-COMPANION-GAPS (F): pages owned whole by one area (empty until its batch; not in MSG_GET_PAGES)
    case PAGE_FAILSAFE:      return UE_CFG_AREAS[uecfg::AREA_FAILSAFE].row(page, idx, r, buf);   // (a)
    case PAGE_RADIO_ANALOGS: return UE_CFG_AREAS[uecfg::AREA_HW].row(page, idx, r, buf);         // (e)
    case PAGE_RADIO_PORTS:   return UE_CFG_AREAS[uecfg::AREA_PORTS].row(page, idx, r, buf);      // (f)
    case PAGE_INPUTS: return inputRowAt(idx, r, buf);
    case PAGE_MIXES:  return mixRowAt(idx, r, buf);
    case PAGE_CURVES: if (idx>=MAX_CURVES) return false;
      mkLink(r,(uint16_t)(CFG_CURVE_BASE+idx*ITEM_STRIDE+SUB_SUMMARY),(uint16_t)(PAGE_CURVE_BASE+idx),numLabel("Curve",idx+1,buf),IC_CURVES); return true;
    case PAGE_LS: if (idx>=MAX_LOGICAL_SWITCHES) return false;
      mkLink(r,(uint16_t)(CFG_LS_BASE+idx*ITEM_STRIDE+SUB_SUMMARY),(uint16_t)(PAGE_LS_BASE+idx),numLabel("LS",idx+1,buf),IC_LS); return true;
    case PAGE_SF: if (idx>=MAX_SPECIAL_FUNCTIONS) return false;
      mkLink(r,(uint16_t)(CFG_SF_BASE+idx*ITEM_STRIDE+SUB_SUMMARY),(uint16_t)(PAGE_SF_BASE+idx),numLabel("SF",idx+1,buf),IC_SF); return true;
    case PAGE_GVARS: if (idx>=MAX_GVARS) return false;
      mkLink(r,(uint16_t)(CFG_GVAR_BASE+idx*ITEM_STRIDE+SUB_SUMMARY),(uint16_t)(PAGE_GVAR_BASE+idx),numLabel("GVar",idx+1,buf),IC_GVARS); return true;
    case PAGE_FMODES: if (idx>=MAX_FLIGHT_MODES) return false;
      mkLink(r,(uint16_t)(CFG_FM_BASE+idx*ITEM_STRIDE+SUB_SUMMARY),(uint16_t)(PAGE_FM_BASE+idx),numLabel("FM",idx+1,buf),IC_FLIGHTMODES); return true;
    case PAGE_TELEM: if (idx>=MAX_TELEMETRY_SENSORS) return false;
      mkLink(r,(uint16_t)(CFG_TELEM_BASE+idx*ITEM_STRIDE+SUB_SUMMARY),(uint16_t)(PAGE_TELEM_BASE+idx),numLabel("Sensor",idx+1,buf),IC_TELEM);
      r.visible = g_model.telemetrySensors[idx].isAvailable() || !uePeerSensorOps();   // R-COMPANION-GAPS (c): EdgeTX lists used slots
      return true;
    default: return false;
  }
}

// A write is "structural" if it changes which rows are visible; the app then
// re-describes the page. Timer mode toggles its detail rows + summary.
static bool writeIsStructural(uint16_t id) {
  if (id >= CFG_TMR_BASE && id < CFG_TMRROW_BASE) return (uint8_t)(id & 0x0F) == TMR_MODE;
  // R-COMPANION-GAPS (F): the module type and protocol decide which RF rows exist (batch b describes them per type)
  // R-COMPANION-GAPS (a): the failsafe mode shows / hides the "Failsafe values" link (Custom)
  if (id >= CFG_MOD_BASE && id < CFG_MOD_BASE + (NUM_MODULES << 4)) return (uint8_t)(id & 0x0F) == MOD_TYPE || (uint8_t)(id & 0x0F) == MOD_PROTO || (uint8_t)(id & 0x0F) == MOD_FAILSAFE || (uint8_t)(id & 0x0F) == MOD_SUBTYPE || (uint8_t)(id & 0x0F) == MOD_POWER;
  if (id == CFG_MTRN_MODE) return true;   // s31: Slave/Jack shows the PPM rows
  // R-COMPANION-GAPS (c): a sensor's type, formula and unit decide its rows (uesensors::visible / param)
  if (id >= CFG_TELEM_BASE && id < CFG_TELEM_BASE + MAX_TELEMETRY_SENSORS*ITEM_STRIDE) { uint8_t ts = subOf(id,CFG_TELEM_BASE); return ts == TE_TYPE || ts == TE_FORMULA || ts == TE_UNIT; }
  if (id == CFG_THR_WARNING || id == CFG_PRE_THRCUST || id == CFG_PRE_SETALL || id == CFG_PRE_POTMODE) return true;
  if (id == CFG_VAR_SOURCE) return true;   // s36: vario range rows appear with a source   // s32/s33: rows/values change
  // SF: changing the function changes which parameter rows exist -> re-describe the page.
  if (id >= CFG_SF_BASE && id < CFG_SF_BASE + MAX_SPECIAL_FUNCTIONS*ITEM_STRIDE)
    return subOf(id,CFG_SF_BASE) == SF_FUNC;
  return false;
}

// ---- ISR->main receive ring (SPSC, lock-free) ------------------------------
// s53 (ADR-0058): 2 KB, not 256 B. The companion only runs once per perMain (50 ms), so the ring is what the phone may
// send per tick: a 1.5 KB model-push window + 512 B for every other frame. Was one 112-B chunk per tick (12 KB = 5.6 s).
static const uint16_t RX_RING = 2048;
// R2 (LIFECYCLE-REVIEW-2026-12-10): at most this many bytes leave a receive buffer per companion tick, whatever the
// peer sends; the rest waits for the next tick (10 ms later) and a flooding peer costs a bounded slice of each pass.
static const uint16_t UE_RX_BUDGET = RX_RING;
static uint32_t s_rxBudgetHits = 0;   // ticks that ended a drain on the budget (Diag)
static volatile uint8_t  s_rx[RX_RING];
static volatile uint16_t s_rxHead = 0;   // written by ISR (producer)
static volatile uint16_t s_rxTail = 0;   // read by main (consumer)

// ---- Negotiated sub-mode state (docs/29) -----------------------------------
// Passive by default: in Serial mode we DO NOT steal RX. We install a wrapper that
// forwards every byte to whatever consumer EdgeTX already had (CLI / Lua / telemetry
// mirror), while ALSO feeding our own decoder so it can sniff for a companion HELLO.
// Only when a CRC-valid HELLO is decoded do we go "active": stop forwarding, consume.
// On transport-down we restore the prior consumer and Serial is stock again.
// Same (C++) linkage as usbSerialSetReceiveDataCb above — NOT extern "C" — so it matches the
// definition in usbd_cdc.cpp (which lives outside that file's extern "C" block).
extern void (*usbSerialGetReceiveDataCb(void))(uint8_t*, uint32_t);
static void (*s_prevRxCb)(uint8_t*, uint32_t) = nullptr;   // stock consumer to forward to
static volatile bool s_companionActive = false;            // set true once HELLO is sniffed
// Negotiated peer capabilities (docs/protocol/PROTOCOL-V4.md §3.1), from the app's HELLO. Feature
// emit is gated on the INTERSECTION of what this build supports and what the app advertised, so a
// v3 (no-caps) app still gets the legacy wire. This build's own advertised caps:
static const uint32_t UE_LOCAL_CAPS = CAP_STRUCTURED | CAP_AUDIO | CAP_TELEM_TYPED | CAP_MODEL_FILE | CAP_CALIB | CAP_PUSH_ACK
                                     | CAP_MODEL_EVENTS    // s50
                                     | CAP_SD_FILES        // s54
                                     | CAP_SF_SET          // s55
                                     | CAP_HW_NAMES        // s56
                                     | CAP_LIST_ON_CH      // s57
                                     | CAP_PUSH_WINDOW     // s53
                                     | CAP_FAST_STICKS     // s65
                                     | CAP_TRIMS           // s68
                                     | CAP_ALERTS          // ue3x-alerts
                                     | CAP_SENSOR_OPS      // R-COMPANION-GAPS (c)
                                     | CAP_RADIO_PAGES     // R-COMPANION-GAPS (e): PAGE_RADIO_ANALOGS (ue_cfg_hw.cpp); (f) PORTS
#if defined(UE_AUXLINK)
                                     | CAP_AUX_WINDOW      // s52: the AUX link's 2 KB RX buffer takes a 1.5 KB push window
#endif
                                     ;

static void emitMsg(uint8_t type, const uint8_t* payload, uint16_t len);   // fwd decl (defined below) — for ueCalTick

// ---- Calibration (PRD-radio-settings Set 4): drive EdgeTX's OWN adcCalib* routine from the phone. The
// app is a thin wizard; the cal math is EdgeTX's proven code, so stick response stays faithful. GATED on
// ATTACHED. START snapshots calib so CANCEL can restore it; STORE commits via EdgeTX. ----
static bool s_calActive = false;   // START..STORE/CANCEL: stream live analog for the wizard bars
static bool s_calMoving = false;   // after SET-MIDPOINT: track extremes each tick (adcCalibSetMinMax)
static CalibData s_calSnapshot[MAX_CALIB_ANALOG_INPUTS];
static uint8_t s_calLiveDiv = 0;

static uint8_t ueCalInputCount() {
  int n = (int)adcGetMaxInputs(ADC_INPUT_MAIN) + (int)adcGetMaxInputs(ADC_INPUT_FLEX);
  if (n > MAX_CALIB_ANALOG_INPUTS) n = MAX_CALIB_ANALOG_INPUTS;
  return (uint8_t)(n < 0 ? 0 : n);
}
// ue3x-sec (S-06): returns 0 or a NackReason. A session starts with START and only then are the other steps taken:
// without it CANCEL copied a snapshot that was never taken (all zeros) over the calibration, and MIDPOINT / STORE [ue3x-sec]
// worked on a radio nobody was calibrating. START is refused while the model may be live (S-02: a receiver linked, or [ue3x-sec]
// bind / range). The later steps are not tested again: calibrating moves the sticks. [ue3x-sec]
static uint8_t ueCalHandle(uint8_t op) {   // ue3x-sec
  if (op > 3) return NACK_OUT_OF_RANGE;                                  // ue3x-sec
  if (op == 0 && ueModelMayBeLive()) return NACK_UNSAFE;   // ue3x-sec
  if (op != 0 && !s_calActive) return NACK_PUSH_STATE;                   // ue3x-sec: no session (wrong sequence)
  switch (op) {
    case 0: memcpy(s_calSnapshot, g_eeGeneral.calib, sizeof(s_calSnapshot)); s_calActive = true; s_calMoving = false; break; // START
    case 1: adcCalibSetMidPoint(); s_calMoving = true; break;                                                                  // MIDPOINT
    case 2: s_calMoving = false; s_calActive = false; adcCalibStore(); break;                                                  // STORE
    case 3: s_calMoving = false; s_calActive = false; memcpy(g_eeGeneral.calib, s_calSnapshot, sizeof(s_calSnapshot)); break;  // CANCEL
    default: break;
  }
  return 0;   // ue3x-sec
}   // ue3x-sec
// ue3x-sec (S-06): the link went away in the middle of a calibration: back to the calibration it started from,
// instead of a half-moved one left in memory for the next settings save to write. [ue3x-sec]
static void ueCalAbort() {   // ue3x-sec
  if (!s_calActive) return;   // ue3x-sec
  s_calMoving = false; s_calActive = false;   // ue3x-sec
  memcpy(g_eeGeneral.calib, s_calSnapshot, sizeof(s_calSnapshot));   // ue3x-sec
}
// s58 (owner 2026-11-07, docs/analysis/CALIBRATION-PARITY-2026-11-07.md): a settings reset leaves a 6-pos switch
// uncalibrated (adcCalibDefaults writes mid = 1023 into its slot, so its step count byte is 0xFF) and the radio never
// reads its position until a calibration is stored: stock repairs it in that Store (disableUncalibratedXPots). At boot,
// give such a 6-pos the board's default steps the same way, only on boards that define XPOS_CALIB_DEFAULT (TX16S, F16,
// V16, Boxer); the pot type is never changed, boards without defaults stay as stock. Saved once (then it is calibrated);
// the calibration checksum covers the sticks only, so "calibration needed" is unchanged.
void ueXposDefaultsAtBoot()
{
#if defined(XPOS_CALIB_DEFAULT)
  bool changed = false;
  const uint8_t off = adcGetInputOffset(ADC_INPUT_FLEX), n = adcGetMaxInputs(ADC_INPUT_FLEX);
  for (uint8_t i = 0; i < n; i++) {
    if (!IS_POT_MULTIPOS(i)) continue;
    StepsCalibData* calib = (StepsCalibData*)&g_eeGeneral.calib[i + off];
    if (IS_MULTIPOS_CALIBRATED(calib)) continue;
    size_t index = 0;
    calib->count = XPOTS_MULTIPOS_COUNT - 1;
    for (const auto& value : XPOS_CALIB_DEFAULT) calib->steps[index++] = value;
    changed = true;
  }
  if (changed) storageDirty(EE_GENERAL);
#endif
}
static void ueCalTick() {   // called every 10ms while the companion link is active
  if (!s_calActive) return;
  if (s_calMoving) adcCalibSetMinMax();     // EdgeTX tracks the extremes as the user moves the sticks
  if (++s_calLiveDiv >= 5) {                // ~50ms: stream live raw analog for the wizard bars
    s_calLiveDiv = 0;
    uint8_t nc = ueCalInputCount();
    uint8_t p[1 + MAX_CALIB_ANALOG_INPUTS * 2]; size_t o = 0;
    p[o++] = nc;
    for (uint8_t i = 0; i < nc; ++i) { uint16_t v = getAnalogValue(i); p[o++] = (uint8_t)(v & 0xFF); p[o++] = (uint8_t)(v >> 8); }
    emitMsg(MSG_CAL_LIVE, p, (uint16_t)o);
  }
}
static uint32_t s_peerCaps = 0;                            // what the attached app advertised
static uint8_t  s_peerProto = 0;                           // app's PROTO_VERSION
static inline bool peerHasTypedTelem() { return (s_peerCaps & CAP_TELEM_TYPED) != 0; }
static bool uePeerSensorOps() { return (s_peerCaps & CAP_SENSOR_OPS) != 0; }   // R-COMPANION-GAPS (c): PAGE_TELEM lists used slots only
// Map an EdgeTX telemetry unit to a V2 ValueKind (docs/protocol §5). Everything that isn't a known
// compound/text/datetime/cells unit is a plain scalar (VK_I32) formatted by the app from unit+prec.
static inline uint8_t ueValueKind(uint8_t unit) {
  switch (unit) {
    case UNIT_GPS: case UNIT_GPS_LATITUDE: case UNIT_GPS_LONGITUDE: return VK_GPS;
    case UNIT_TEXT:     return VK_TEXT;
    case UNIT_DATETIME: return VK_DATETIME;
    case UNIT_CELLS:    return VK_CELLS;
    default:            return VK_I32;
  }
}

// ---- V2 BULK transfer: model-file pull (docs/protocol/PROTOCOL-V4.md §8-9) --------------------
// Streams the active model /MODELS/<curr>.yml to the app as the source of truth. Chunked across ticks
// (small SD reads, paced by the class-2 byte budget) so it never blocks the main context for long or
// starves live telemetry. Whole-file CRC32 goes in BULK_END; a mismatch → the app re-pulls.
static bool     s_bulkActive = false;
static FIL      s_bulkFile;
static uint16_t s_bulkXferId = 0;
static uint32_t s_bulkOffset = 0, s_bulkTotal = 0;
static uint32_t s_bulkEnd = 0;          // s77 (ADR-0069): the transfer stops here (= s_bulkTotal unless a range was asked)
static uint16_t s_bulkCrc = 0xFFFF;   // CRC16-CCITT over the whole transfer (the one checksum)
static uint8_t  s_bulkKind = 0;
static const uint16_t BULK_CHUNK = 256;              // per SD read
static const uint16_t BULK_BYTES_PER_TICK = 512;     // pacing cap (2 chunks/tick)

static void emitMsg(uint8_t type, const uint8_t* payload, uint16_t len);   // fwd decl (defined below)

static void ueStartModelPull(uint8_t which) {
  UE_CRUMB(40);   // about to touch SD (f_open) from the companion tick (menus task)
  if (s_bulkActive) { f_close(&s_bulkFile); s_bulkActive = false; }   // supersede any in-flight xfer
  char path[64];
  const char* fn;
  uint8_t kind;
  // Active model filename — portable across both storage backends (EdgeTX writeModel() does the same):
  //   colorlcd → named files (g_eeGeneral.currModelFilename); else → numbered "modelNN.yml".
  char fnbuf[MODELIDX_STRLEN + sizeof(MODEL_FILENAME_SUFFIX) + 2];
  if (which == BULK_RADIO_YAML) {
    // Radio-level settings file (read-only pull for the app's Radio Settings viewer / backup, ADR
    // PRD-radio-settings). RADIO_SETTINGS_YAML_PATH = "/RADIO/radio.yml".
    strncpy(path, RADIO_SETTINGS_YAML_PATH, sizeof(path) - 1); path[sizeof(path) - 1] = 0;
    fn = "radio.yml"; kind = BULK_RADIO_YAML;
    storageCheck(true);   // s36: flush ACKed radio-setting writes (global functions) before streaming, as s22 does for models
  } else {
#if defined(STORAGE_MODELSLIST)
    fn = g_eeGeneral.currModelFilename;
#else
    getModelNumberStr(g_eeGeneral.currModel, fnbuf);
    strcat(fnbuf, MODEL_FILENAME_SUFFIX);
    fn = fnbuf;
#endif
    if (!fn || !fn[0]) return;                        // no active model filename
    // A typed CONFIG_WRITE only marks the model dirty; EdgeTX writes it to SD 1-15 s later. Flush it now
    // so the file we stream reflects every edit already ACKed (Inputs Source/Switch edit → re-pull).
    storageCheck(true);
    getModelPath(path, fn);                           // "/MODELS/<file>.yml"
    kind = BULK_MODEL_YAML;
  }
  if (f_open(&s_bulkFile, path, FA_OPEN_EXISTING | FA_READ) != FR_OK) {
    uint8_t ab[3] = { (uint8_t)(s_bulkXferId & 0xFF), (uint8_t)(s_bulkXferId >> 8), 1 /*open failed*/ };
    emitMsg(MSG_BULK_ABORT, ab, sizeof(ab));
    return;
  }
  UE_CRUMB(41);   // f_open OK — SD read succeeded from the companion tick (menus task)
  s_bulkTotal  = (uint32_t)f_size(&s_bulkFile);
  s_bulkOffset = 0; s_bulkEnd = s_bulkTotal; s_bulkCrc = 0xFFFF; s_bulkKind = kind; s_bulkXferId++;
  s_bulkActive = true;
  // BULK_BEGIN {u16 xfer_id, u8 kind, u32 total_len, u8 nameLen, name}
  uint8_t p[2 + 1 + 4 + 1 + LEN_MODEL_FILENAME + 1]; size_t o = 0;
  p[o++] = s_bulkXferId & 0xFF; p[o++] = (s_bulkXferId >> 8) & 0xFF;
  p[o++] = s_bulkKind;
  p[o++] = s_bulkTotal & 0xFF; p[o++] = (s_bulkTotal>>8)&0xFF; p[o++] = (s_bulkTotal>>16)&0xFF; p[o++] = (s_bulkTotal>>24)&0xFF;
  uint8_t nl = 0; while (nl < LEN_MODEL_FILENAME && fn[nl]) nl++;
  p[o++] = nl; for (uint8_t k = 0; k < nl; ++k) p[o++] = (uint8_t)fn[k];
  emitMsg(MSG_BULK_BEGIN, p, (uint16_t)o);
}

// FL-1 (s12): stream an ARBITRARY SD file (e.g. a /LOGS/*.csv) to the app over the same paced BULK
// machinery as the model pull — reused verbatim (the tick reads whatever s_bulkFile is open). Read-only.
// s77 (ADR-0069): [ranged] = the app asked for [start, start + count) only (count 0 = to the end): a log copy over a
// lossy link (Baylink) pulls again just the pieces that didn't arrive. BULK_BEGIN then carries {u32 start, u32 count}
// after the name and BULK_END's CRC covers that range. Without a range every byte on the wire is as before s77.
static void ueStartFilePull(const char* path, const char* name, uint8_t kind, bool ranged = false,
                            uint32_t start = 0, uint32_t count = 0) {
  if (s_bulkActive) { f_close(&s_bulkFile); s_bulkActive = false; }
  if (f_open(&s_bulkFile, path, FA_OPEN_EXISTING | FA_READ) != FR_OK) {
    uint8_t ab[3] = { (uint8_t)(s_bulkXferId & 0xFF), (uint8_t)(s_bulkXferId >> 8), 1 /*open failed*/ };
    emitMsg(MSG_BULK_ABORT, ab, sizeof(ab)); return;
  }
  s_bulkTotal = (uint32_t)f_size(&s_bulkFile);
  if (start > s_bulkTotal) start = s_bulkTotal;
  if (count == 0 || count > s_bulkTotal - start) count = s_bulkTotal - start;
  if (ranged && start && f_lseek(&s_bulkFile, start) != FR_OK) {
    f_close(&s_bulkFile);
    uint8_t ab[3] = { (uint8_t)(s_bulkXferId & 0xFF), (uint8_t)(s_bulkXferId >> 8), 2 /*read error*/ };
    emitMsg(MSG_BULK_ABORT, ab, sizeof(ab)); return;
  }
  s_bulkOffset = ranged ? start : 0; s_bulkEnd = ranged ? start + count : s_bulkTotal;
  s_bulkCrc = 0xFFFF; s_bulkKind = kind; s_bulkXferId++; s_bulkActive = true;
  uint8_t p[2 + 1 + 4 + 1 + 64 + 8]; size_t o = 0;
  p[o++] = s_bulkXferId & 0xFF; p[o++] = (s_bulkXferId >> 8) & 0xFF;
  p[o++] = s_bulkKind;
  p[o++] = s_bulkTotal & 0xFF; p[o++] = (s_bulkTotal>>8)&0xFF; p[o++] = (s_bulkTotal>>16)&0xFF; p[o++] = (s_bulkTotal>>24)&0xFF;
  uint8_t nl = 0; while (nl < 48 && name[nl]) nl++;
  p[o++] = nl; for (uint8_t k = 0; k < nl; ++k) p[o++] = (uint8_t)name[k];
  if (ranged) {
    for (uint8_t k = 0; k < 4; ++k) p[o++] = (uint8_t)(start >> (8 * k));
    for (uint8_t k = 0; k < 4; ++k) p[o++] = (uint8_t)(count >> (8 * k));
  }
  emitMsg(MSG_BULK_BEGIN, p, (uint16_t)o);
}

// USB-interrupt context: keep it tiny — enqueue to our ring, and while we are NOT yet the
// owner of the link, also pass the bytes through to the stock consumer so plain Serial
// (CLI etc.) keeps working until the first CRC-valid companion frame arrives (onFrame: takeover).
extern "C" void ultraedgeCompanionRxCb(uint8_t* buf, uint32_t len)
{
  // Pass-through to the previously-installed consumer until we've taken over.
  if (!s_companionActive && s_prevRxCb) s_prevRxCb(buf, len);

  for (uint32_t i = 0; i < len; ++i) {
    uint16_t next = (uint16_t)((s_rxHead + 1) % RX_RING);
    if (next == s_rxTail) break;          // ring full: drop (never blocks the ISR)
    s_rx[s_rxHead] = buf[i];
    s_rxHead = next;
  }
}

// ---- module state (main context) -------------------------------------------
static Decoder     s_dec;
static LinkManager s_link(ROLE_RADIO);

// ---- V2 model PUSH: phone->radio whole-file write (Phase 3, docs/PRD-phase3-model-push) --------
// The app sends an edited model YAML back as one checksummed file. We stream it to a TEMP file,
// verify the whole-file CRC16 at END, keep the previous model as .bak, then atomically rename
// temp->live and reload so the edit takes effect. Any error/mismatch -> ACK(reason), original intact.
// All writes run in main context (via onFrame in the tick), same as the pull's SD reads.
static const char* const UE_PUSH_TMP = ".uepush.tmp";
static bool     s_pushActive = false;
#if defined(UE_AUXLINK)
static bool uePushOpen() { return s_pushActive; }   // s59: no AUX1 mode change while a model push is open
#endif
static FIL      s_pushFile;
static uint16_t s_pushXferId = 0;
static uint32_t s_pushOffset = 0, s_pushTotal = 0;
static uint16_t s_pushCrc = 0xFFFF, s_pushExpCrc = 0;
static uint32_t s_pushLastMs = 0;   // ue3x-sec (S-20): time of BEGIN or the last DATA; an idle push is dropped (uePushIdleTick)
static char     s_pushFn[LEN_MODEL_FILENAME + 1];
static bool     s_pushIsNew = false;   // ADR-0027: restore (write a NEW model) vs active-model save
// s54 (ADR-0059): a push of any SD file (kind BULK_SD_FILE): its full path, and a temp file in the same folder.
static bool     s_pushIsFile = false;
static char     s_pushPath[80];

// s54: the folders the app may write in. Never MODELS/ or RADIO/ (radio-owned: models change only through the model save
// above, radio settings only through typed writes), never a root itself, no "..", no backslash or drive letters.
static bool ueSdWritable(const char* p) {
  static const char* const ROOTS[] = { "/SOUNDS/", "/SCRIPTS/", "/WIDGETS/", "/IMAGES/", "/THEMES/", "/LOGS/" };
  if (!p || p[0] != '/' || strstr(p, "..") || strchr(p, '\\') || strchr(p, ':') || strstr(p, "//")) return false;
  size_t n = strlen(p); if (n < 2 || p[n - 1] == '/') return false;
  const char* base = strrchr(p, '/'); if (base && base[1] == '.') return false;   // our temp/backup names, "." and ".."
  for (const char* r : ROOTS) {
    size_t k = strlen(r); bool eq = n > k;
    for (size_t i = 0; eq && i < k; ++i) { char a = p[i], b = r[i]; if (a >= 'a' && a <= 'z') a -= 32; if (a != b) eq = false; }
    if (eq) {
      // the flight log EdgeTX is writing right now must not be replaced or deleted (FatFs has no file locking here)
      if (r == ROOTS[5] && g_oLogFile.obj.fs) return false;
      return true;
    }
  }
  return false;
}
// ue3x-sec (S-08): a path the app may read or list: from the card's root, never climbing ("..") and with no drive or
// backslash spelling. (What may be WRITTEN is the shorter list above.) [ue3x-sec]
static bool ueSdReadable(const char* p) {   // ue3x-sec
  return p && p[0] == '/' && !strstr(p, "..") && !strchr(p, '\\') && !strchr(p, ':');   // ue3x-sec
}   // ue3x-sec
// s54: true if [p] exists and is a folder (a file write must never land on a folder's name: f_rename moves folders too)
static bool ueIsDir(const char* p) { FILINFO fi; return f_stat(p, &fi) == FR_OK && (fi.fattrib & AM_DIR); }
// "<folder of s_pushPath>/.uepush.tmp"
static void ueFileTmpPath(char* out, size_t cap) {
  const char* slash = strrchr(s_pushPath, '/'); size_t d = slash ? (size_t)(slash - s_pushPath) : 0;
  if (d + 13 >= cap) d = 0;
  memcpy(out, s_pushPath, d); strcpy(out + d, "/.uepush.tmp");
}
// {u8 pathLen, path} at payload[off] -> NUL-terminated buf; returns the length, or -1 when missing / too long.
static int ueReadPath(const Message& m, uint16_t off, char* buf, uint8_t cap) {
  if ((uint32_t)off + 1 > m.len) return -1;
  uint8_t pl = m.payload[off];
  if (pl == 0 || pl >= cap || (uint32_t)off + 1 + pl > m.len) return -1;
  for (uint8_t i = 0; i < pl; ++i) { char c = (char)m.payload[off + 1 + i]; if (c == 0) return -1; buf[i] = c; }
  buf[pl] = 0; return pl;
}

#if !defined(STORAGE_MODELSLIST)
static int ueModelIdxFromName(const char* fn);   // defined with the mono model-ops below
static int ueNextFreeModelIdx();
void loadModelHeader(uint8_t id, ModelHeader* header);   // storage.h (fwd-declared to avoid include churn)
#endif

static void ueModelPushAck(uint16_t xfer, uint8_t status) {
  uint8_t p[3] = { (uint8_t)(xfer & 0xFF), (uint8_t)(xfer >> 8), status };
  emitMsg(MSG_MODEL_PUSH_ACK, p, sizeof(p));
}
// ADR-0032 (s29): per-chunk DATA ACK {u16 xfer, u8 status=0, u8 0xDA, u32 bytesWritten}. The phone sends the next
// chunk only after this, so the 256-B RX ring can never overflow (it did whenever an SD write stalled the task →
// "push out of sequence"). 0xDA can't be a restore-ACK filename length (<= LEN_MODEL_FILENAME).
static bool s_pushAckDue = false;   // s53: a DATA ACK is owed at the end of this tick's RX drain
static void ueModelPushDataAck(uint16_t xfer, uint32_t written) {
  uint8_t p[8] = { (uint8_t)(xfer & 0xFF), (uint8_t)(xfer >> 8), 0, 0xDA,
                   (uint8_t)written, (uint8_t)(written >> 8), (uint8_t)(written >> 16), (uint8_t)(written >> 24) };
  emitMsg(MSG_MODEL_PUSH_ACK, p, sizeof(p));
}
// ADR-0027: a restore's success ACK carries the final filename the radio chose, so the app can reconcile
// when the requested slot was taken and a fresh one was used: {u16 xfer, u8 status, u8 nameLen, name}.
// R-COMPANION-GAPS Q1: a committed save of the active model, with flags (PUSH_ACK_*) after a 0 name length. An app
// that predates it reads a plain success (name length 0 = no name).
static void ueModelPushAckFlags(uint16_t xfer, uint8_t flags) {
  uint8_t p[5] = { (uint8_t)(xfer & 0xFF), (uint8_t)(xfer >> 8), 0, 0, flags };
  emitMsg(MSG_MODEL_PUSH_ACK, p, sizeof(p));
}
static void ueModelPushAckNamed(uint16_t xfer, uint8_t status, const char* fn) {
  uint8_t p[4 + LEN_MODEL_FILENAME + 1];
  p[0] = (uint8_t)(xfer & 0xFF); p[1] = (uint8_t)(xfer >> 8); p[2] = status;
  uint8_t nl = 0; if (fn) while (fn[nl] && nl < LEN_MODEL_FILENAME) nl++;
  p[3] = nl; for (uint8_t i = 0; i < nl; ++i) p[4 + i] = (uint8_t)fn[i];
  emitMsg(MSG_MODEL_PUSH_ACK, p, (uint16_t)(4 + nl));
}

// ADR-0027: choose the restore target filename — the requested name if that slot is free, else the next
// free slot. Never overwrites an existing model. Writes "" to [out] if no free slot exists.
static void ueChooseRestoreTarget(const char* reqName, char* out) {
  out[0] = 0;
#if defined(STORAGE_MODELSLIST)
  char path[64]; FILINFO fno;
  getModelPath(path, reqName);
  if (f_stat(path, &fno) != FR_OK) {                        // requested slot free -> use it
    uint8_t i = 0; for (; i < LEN_MODEL_FILENAME && reqName[i]; ++i) out[i] = reqName[i]; out[i] = 0; return;
  }
  char cand[LEN_MODEL_FILENAME + 1]; strcpy(cand, MODEL_FILENAME_PATTERN);   // taken -> next free modelNN.yml
  if (findNextFileIndex(cand, LEN_MODEL_FILENAME, MODELS_PATH)) strcpy(out, cand);
#else
  int reqIdx = ueModelIdxFromName(reqName);
  int idx = (reqIdx >= 0 && !modelExists((uint8_t)reqIdx)) ? reqIdx : ueNextFreeModelIdx();
  if (idx < 0) return;
  char numstr[MODELIDX_STRLEN]; getModelNumberStr((uint8_t)idx, numstr);
  uint8_t i = 0; for (; numstr[i]; ++i) out[i] = numstr[i];
  const char* suf = MODEL_FILENAME_SUFFIX; uint8_t j = 0; for (; suf[j]; ++j) out[i + j] = suf[j]; out[i + j] = 0;
#endif
}

// Abandon an in-flight push and discard the temp file — the live model is never touched here.
static void ueModelPushDiscard() {
  if (s_pushActive) { f_close(&s_pushFile); s_pushActive = false; }
  char tmpPath[96];
  if (s_pushIsFile) ueFileTmpPath(tmpPath, sizeof(tmpPath)); else getModelPath(tmpPath, UE_PUSH_TMP);
  f_unlink(tmpPath);
}

// Resolve the active model filename (portable across storage backends; mirrors ueStartModelPull).
static const char* ueActiveModelFn(char* fnbuf) {
#if defined(STORAGE_MODELSLIST)
  return g_eeGeneral.currModelFilename;
#else
  getModelNumberStr(g_eeGeneral.currModel, fnbuf);
  strcat(fnbuf, MODEL_FILENAME_SUFFIX);
  return fnbuf;
#endif
}

static void ueModelPushBegin(const Message& m) {
  // {u16 xfer_id, u8 kind, u32 total_len, u16 crc16, u8 nameLen, name}
  if (m.len < 10) return;
  uint16_t xfer = (uint16_t)(m.payload[0] | (m.payload[1] << 8));
  uint8_t  kind = m.payload[2];
  uint32_t total = (uint32_t)m.payload[3] | ((uint32_t)m.payload[4]<<8) | ((uint32_t)m.payload[5]<<16) | ((uint32_t)m.payload[6]<<24);
  uint16_t expcrc = (uint16_t)(m.payload[7] | (m.payload[8] << 8));
  if (!s_link.companionInputAllowed()) { ueModelPushAck(xfer, NACK_NOT_ATTACHED); return; }
  if (kind != BULK_MODEL_YAML && kind != BULK_MODEL_NEW && kind != BULK_SD_FILE) { ueModelPushAck(xfer, NACK_PUSH_STATE); return; }
  // ue3x-sec (S-20): the announced length has a limit (DATA past it is refused below), so a push cannot fill the card
  if (!ue3xsec::pushSizeOk(total, kind != BULK_SD_FILE)) { ueModelPushAck(xfer, NACK_OUT_OF_RANGE); return; }   // ue3x-sec
  // ue3x-sec (S-02): a whole-model save of the active model is taken while live too (owner 2026-11-21, as the live [ue3x-sec]
  // product and the radio's own menus: the reload keeps the flight state, s68). [ue3x-sec]
  if (s_pushActive) ueModelPushDiscard();                                                     // supersede
  s_pushLastMs = time_get_ms();   // ue3x-sec (S-20)
  if (kind == BULK_SD_FILE) {
    // s54 (ADR-0059): any file in a writable folder; streamed into "<folder>/.uepush.tmp", swapped in at END.
    char path[80]; if (ueReadPath(m, 9, path, sizeof(path)) < 0) { ueModelPushAck(xfer, NACK_PUSH_STATE); return; }
    if (!ueSdWritable(path) || ueIsDir(path)) { ueModelPushAck(xfer, NACK_SD_PATH); return; }
    if (ue3xsec::isScriptPath(path) && ueModelMayBeLive()) { ueModelPushAck(xfer, NACK_UNSAFE); return; }   // ue3x-sec (S-14)
    strcpy(s_pushPath, path); s_pushIsFile = true; s_pushIsNew = false;
    char tmp[96]; ueFileTmpPath(tmp, sizeof(tmp));
    FRESULT r = f_open(&s_pushFile, tmp, FA_CREATE_ALWAYS | FA_WRITE);
    if (r != FR_OK) { s_pushIsFile = false; ueModelPushAck(xfer, r == FR_NO_PATH ? NACK_NOT_FOUND : NACK_PUSH_IO); return; }
    s_pushXferId = xfer; s_pushTotal = total; s_pushExpCrc = expcrc;
    s_pushOffset = 0; s_pushCrc = 0xFFFF; s_pushActive = true;
    ueModelPushAck(xfer, 0);
    return;
  }
  s_pushIsFile = false;
  // Read the app-supplied filename (BULK_MODEL_YAML: must equal the active model; BULK_MODEL_NEW: desired slot).
  uint8_t nl = m.payload[9];
  if (nl == 0 || (uint32_t)(10 + nl) > m.len || nl > LEN_MODEL_FILENAME) { ueModelPushAck(xfer, NACK_PUSH_STATE); return; }
  char reqName[LEN_MODEL_FILENAME + 1];
  for (uint8_t i = 0; i < nl; ++i) reqName[i] = (char)m.payload[10 + i];
  reqName[nl] = 0;
  if (kind == BULK_MODEL_YAML) {
    // Active-model save (ADR-0013): refuse unless the named file is STILL the active model, so a model
    // switch on the radio between pull and save can never overwrite the wrong model. (Unchanged.)
    char fnbuf[MODELIDX_STRLEN + sizeof(MODEL_FILENAME_SUFFIX) + 2];
    const char* fn = ueActiveModelFn(fnbuf);
    if (!fn || !fn[0]) { ueModelPushAck(xfer, NACK_PUSH_STATE); return; }
    if (strlen(fn) != nl || memcmp(fn, reqName, nl) != 0) { ueModelPushAck(xfer, NACK_PUSH_MODEL); return; }
    uint8_t i = 0; for (; i < LEN_MODEL_FILENAME && fn[i]; ++i) s_pushFn[i] = fn[i];
    s_pushFn[i] = 0;
    s_pushIsNew = false;
  } else {
    // ue3x-sec (S-16): the name becomes a path under /MODELS and a line of labels.yml: letters, digits, _ and -, then .yml
    if (!ue3xsec::restoreNameOk(reqName, nl, LEN_MODEL_FILENAME)) { ueModelPushAck(xfer, NACK_SD_PATH); return; }   // ue3x-sec
    // ADR-0027 restore: write a NEW model to the requested slot if free, else the next free slot.
    ueChooseRestoreTarget(reqName, s_pushFn);
    if (!s_pushFn[0]) { ueModelPushAck(xfer, NACK_PUSH_IO); return; }   // no free slot
    s_pushIsNew = true;
  }
  char tmpPath[64]; getModelPath(tmpPath, UE_PUSH_TMP);
  if (f_open(&s_pushFile, tmpPath, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) { ueModelPushAck(xfer, NACK_PUSH_IO); return; }
  s_pushXferId = xfer; s_pushTotal = total; s_pushExpCrc = expcrc;
  s_pushOffset = 0; s_pushCrc = 0xFFFF; s_pushActive = true;
  ueModelPushAck(xfer, 0);   // BEGIN accepted; app may stream DATA
}

static void ueModelPushData(const Message& m) {
  // {u16 xfer_id, u32 offset, u16 len, bytes[len]}
  if (m.len < 8) return;
  uint16_t xfer = (uint16_t)(m.payload[0] | (m.payload[1] << 8));
  uint32_t off  = (uint32_t)m.payload[2] | ((uint32_t)m.payload[3]<<8) | ((uint32_t)m.payload[4]<<16) | ((uint32_t)m.payload[5]<<24);
  uint16_t len  = (uint16_t)(m.payload[6] | (m.payload[7] << 8));
  if (!s_pushActive || xfer != s_pushXferId) { ueModelPushAck(xfer, NACK_PUSH_STATE); return; }
  // ADR-0032/0058: the phone resent chunks we already wrote (an ACK was lost) — confirm again, don't write twice.
  if (len > 0 && off + len <= s_pushOffset) { s_pushAckDue = true; return; }
  if (off != s_pushOffset || (uint32_t)(8 + len) > m.len) { ueModelPushDiscard(); ueModelPushAck(xfer, NACK_PUSH_STATE); return; }
  // ue3x-sec (S-20): never more than BEGIN announced (and BEGIN's length has a limit)
  if (len > s_pushTotal - s_pushOffset) { ueModelPushDiscard(); ueModelPushAck(xfer, NACK_PUSH_STATE); return; }   // ue3x-sec
  s_pushLastMs = time_get_ms();   // ue3x-sec (S-20)
  const uint8_t* d = m.payload + 8;
  UINT bw = 0;
  if (f_write(&s_pushFile, d, len, &bw) != FR_OK || bw != len) { ueModelPushDiscard(); ueModelPushAck(xfer, NACK_PUSH_IO); return; }
  s_pushCrc = crc16_update(s_pushCrc, d, len);
  s_pushOffset += len;
  s_pushAckDue = true;   // s53: one cumulative ACK after the ring is drained (ueModelPushFlushAck), not one per chunk
}

// s53 (ADR-0058): called once per tick after the RX drain. A windowed phone lands ~13 chunks per tick; one ACK for all of
// them keeps the radio's USB TX (512 B on STM32F2 / QX7, shared with telemetry) from filling with ACKs.
// ue3x-sec (S-20): a push with no DATA for 5 s is given up, on every transport. An open push holds things back (the
// USB take-over from AUX, trim ops, the AUX1 mode): a peer that opened one and went silent held them for good. [ue3x-sec]
static void uePushIdleTick() {   // ue3x-sec
  if (!s_pushActive || !ue3xsec::pushTimedOut(time_get_ms(), s_pushLastMs)) return;   // ue3x-sec
  uint16_t xfer = s_pushXferId;   // ue3x-sec
  ueModelPushDiscard();   // ue3x-sec
  s_pushIsFile = false;   // ue3x-sec
  ueModelPushAck(xfer, NACK_PUSH_STATE);   // ue3x-sec
}   // ue3x-sec
static void ueModelPushFlushAck() {
  if (!s_pushAckDue) return;
  s_pushAckDue = false;
  if (s_pushActive) ueModelPushDataAck(s_pushXferId, s_pushOffset);
}

// s68 (ADR-0066): trims and GVar values are C2 (ADR-0014): the pilot changes them on the radio, in flight too, and the
// radio's RAM is their truth. The app's model file holds the values of its last pull, so the reload after an app save
// used to put trims (and GVar values) set on the radio since then back to the old ones. The VALUES are kept across the
// reload (all flight modes); a trim's mode, the GVar definitions and everything else come from the file. Trims move in
// the mixer task (checkTrims); the copy and the write-back run inside the reload's mixer hold (below), so no trim step
// can land on the half-loaded model: a step pressed during the hold is processed after it, on the kept value.
static uetrims::LiveValues<MAX_FLIGHT_MODES, MAX_TRIMS, MAX_GVARS> s_c2Live;   // 270 B on 9 FMs x 6 trims x 9 GVars
static_assert(uetrims::OP_RESET == TRIM_RESET && uetrims::OP_TRIMS_TO_SUBTRIMS == TRIMS_TO_SUBTRIMS &&
              uetrims::OP_TRIM_TO_SUBTRIM == TRIM_TO_SUBTRIM && uetrims::OP_STICK_TO_SUBTRIM == STICK_TO_SUBTRIM, "s68 ops");
static_assert(uetrims::R_BAD_LENGTH == NACK_BAD_LENGTH && uetrims::R_OUT_OF_RANGE == NACK_OUT_OF_RANGE &&
              uetrims::R_NOT_ATTACHED == NACK_NOT_ATTACHED && uetrims::R_PUSH_STATE == NACK_PUSH_STATE, "s68 NACKs");
static ue3xsec::LiveRfKeep<ModelData> s_rfKeep;   // R-COMPANION-GAPS Q1 (ue3x_sec.h)
static void ueC2Keep() {      // inside the reload hold
  s_c2Live.take(Ue3xFmViews().p());   // ue3x-arena
}
static void ueC2Restore() {   // inside the reload hold
  bool changed = s_c2Live.putBack(Ue3xFmViews().p());   // ue3x-arena
  if (changed) storageDirty(EE_MODEL);   // the file on the SD card has the app's values: EdgeTX writes the live ones back
}

// s68 (ADR-0066, owner 2026-11-14 "fix it in s68 now"): the same reload used to reset the flight, because postModelLoad
// runs flightReset (timers, telemetry, logical switches, the ONE switch, throttle trace, silence period), resets every
// special function's state, reloads the model's scripts, AUDIO_FLUSHes and puts function switches to their start
// positions. An edit in the radio's own menus does none of that. With ueKeepFlightState set, postModelLoad skips those
// (storage_common.cpp, s68); everything else it does (data fix-ups, curves, mixer line sort, audio file scan, failsafe
// send) still runs. Their runtime state is copied before the load and put back after it, inside the reload hold (the
// mixer can't touch it then). Then, per item, what EdgeTX's menus reset when a definition changes (ue_trims.h):
// timer start value -> timerReset; LS function changed/removed -> that LS's model-load state; SF function
// changed/removed -> its active/last-run state cleared; sensor meaning changed/removed -> its value, min and max cleared.
// The copy (~2.9 KB on mono, lswFm + one SF context + the definition keys) is malloc'ed for the reload only; without
// the memory the reload resets the flight exactly as before s68.
extern bool ueKeepFlightState;
extern bool ueReloadModelScripts;
uint32_t ueLswStateSize();
void ueLswStateSave(void* dst);
void ueLswStateRestore(const void* src);
void ueLswStateResetOne(uint8_t idx);
struct UeFlightDefs {
  tmrstart_t tmrStart[TIMERS];
  uint8_t lsFunc[MAX_LOGICAL_SWITCHES];
  uint8_t sfFunc[MAX_SPECIAL_FUNCTIONS];
  uetrims::SensorKey sensor[MAX_TELEMETRY_SENSORS];
  uint16_t scripts;   // checksum over what LUA_LOAD_MODEL_SCRIPTS loads: mix scripts, telemetry screens, script SFs
};
struct UeFlightKeep {
  UeFlightDefs before, after;
  CustomFunctionsContext fn;
  uint8_t lsw[4];     // ueLswStateSize() bytes, allocated past the end
};
static void ueFlightDefsTake(UeFlightDefs& d) {
  for (uint8_t i = 0; i < TIMERS; ++i) d.tmrStart[i] = g_model.timers[i].start;
  for (uint8_t i = 0; i < MAX_LOGICAL_SWITCHES; ++i) d.lsFunc[i] = lswAddress(i)->func;   // ue3x-arena
  uint16_t c = 0xFFFF;
  for (uint8_t i = 0; i < MAX_SPECIAL_FUNCTIONS; ++i) {
    const CustomFunctionData cf = *customFnAddress(i);   // ue3x-arena (a copy: the stand-in past the end is shared)
    d.sfFunc[i] = CFN_SWITCH(&cf) ? CFN_FUNC(&cf) : 0xFF;   // no switch = an empty line (EdgeTX's "removed")
    if (CFN_FUNC(&cf) == FUNC_PLAY_SCRIPT || CFN_FUNC(&cf) == FUNC_RGB_LED) { c = uetrims::crcAdd(c, &i, 1); c = uetrims::crcAdd(c, &cf, sizeof(cf)); }
  }
  for (uint8_t i = 0; i < MAX_TELEMETRY_SENSORS; ++i) {
    const TelemetrySensor& t = g_model.telemetrySensors[i];
    d.sensor[i] = uetrims::sensorKey(t.type == TELEM_TYPE_CALCULATED, t.id, t.instance, t.subId, t.unit, t.prec);
  }
#if defined(PCBHORUS) || defined(PCBTARANIS) || defined(PCBPL18) || defined(PCBST16) || defined(PCBC14)
  c = uetrims::crcAdd(c, g_model.scriptsData, sizeof(g_model.scriptsData));
#endif
#if !defined(COLORLCD)
  c = uetrims::crcAdd(c, &g_model.screensType, sizeof(g_model.screensType));
  c = uetrims::crcAdd(c, g_model.screens, sizeof(g_model.screens));
#endif
  d.scripts = c;
}
static UeFlightKeep* ueFlightKeepAlloc() {   // before the hold: malloc never runs with the mixer held
  return (UeFlightKeep*)malloc(sizeof(UeFlightKeep) + ueLswStateSize());
}
static void ueFlightKeepTake(UeFlightKeep* k) {   // inside the hold, before readModel
  if (!k) return;
  ueFlightDefsTake(k->before);
  k->fn = modelFunctionsContext;
  ueLswStateSave(k->lsw);
}
// Inside the hold, after readModel, before postModelLoad. Sets ueKeepFlightState for postModelLoad (cleared by the caller).
static void ueFlightKeepPut(UeFlightKeep* k) {
  if (!k) { ueKeepFlightState = false; ueReloadModelScripts = true; return; }   // no memory: EdgeTX's reset, as before
  ueFlightDefsTake(k->after);
  const UeFlightDefs& b = k->before; const UeFlightDefs& a = k->after;
  modelFunctionsContext = k->fn;
  ueLswStateRestore(k->lsw);
  uetrims::forChanged(b.lsFunc, a.lsFunc, MAX_LOGICAL_SWITCHES, [](uint16_t i) { ueLswStateResetOne((uint8_t)i); });
  uetrims::forChanged(b.sfFunc, a.sfFunc, MAX_SPECIAL_FUNCTIONS, [](uint16_t i) {
    modelFunctionsContext.activeSwitches &= ~((MASK_CFN_TYPE)1 << i);
    modelFunctionsContext.activeUISwitches &= ~((MASK_CFN_TYPE)1 << i);
    modelFunctionsContext.lastFunctionTime[i] = 0;
  });
  uetrims::forChanged(b.tmrStart, a.tmrStart, TIMERS, [](uint16_t i) { timerReset((uint8_t)i); });
  uetrims::forChanged(b.sensor, a.sensor, MAX_TELEMETRY_SENSORS, [](uint16_t i) { telemetryItems[i].clear(); });
  ueReloadModelScripts = a.scripts != b.scripts;
  ueKeepFlightState = true;
}

// s68 option b (owner 2026-11-14, "go with b"): the mixer task is held for the reload, from before readModel's memset
// until the model is parsed, the kept state is back and postModelLoad has fixed up the data, sorted the mix lines and
// rebuilt the curves (ueReloadHoldEnd, called by postModelLoad just before pulsesStart). Before s68 the mixer ran on the
// half-built model: getModuleType read type 0 (none) until moduleData was parsed, so pulsesSendNextFrame de-initialised
// the RF module and initialised it again, and channels were computed from a model with no mixes. Held, the mixer
// computes and sends nothing; the modules keep their state (drivers are only fed by the mixer, nothing de-inits on a
// missed frame) and the receivers keep the last frame. The slow, non-model work (audio file scan, bitmap, Lua) runs
// after the release.
// - Lock order: the hold is taken first, with no other lock held (FatFs, audio). Inside it the menus task takes FatFs
//   (readModel) and, on the no-memory reset path, the audio mutex (AUDIO_FLUSH). The only other mixerMutex takers are
//   the mixer task (whose locked section waits on nothing the menus task holds) and the timer task (try-lock only).
// - Watchdog: only the mixer task feeds it (WDG 500 ms). watchdogSuspend(500) = 5 s, as EdgeTX's preModelLoad does.
// - Bound: HOLD_CAP_MS (200 ms = EdgeTX's own model-load RF gap). Over it once, and every later app save this boot
//   stops the pulses the way EdgeTX's load does (pulsesStop + 200 ms; postModelLoad's pulsesStart restarts them); a file
//   over HOLD_MAX_FILE always does. Measured: /UE/SAVEHOLD.TXT (last, max, count, mode), rewritten after each save.
extern void watchdogSuspend(uint32_t timeout);
extern void pulsesStop();
extern void sleep_ms(uint32_t ms);
static uetrims::HoldStats s_hold;
static bool s_holdLocked = false, s_holdOpen = false, s_holdStopped = false, s_holdLogDue = false;
static uint32_t s_holdT0 = 0;
static void ueReloadHoldBegin(uint32_t fileBytes) {
  watchdogSuspend(500 /*5 s*/);   // the mixer task, the watchdog's only feeder, waits for this reload
  s_holdStopped = uetrims::reloadStopsPulses(s_hold, fileBytes);
  if (s_holdStopped) { pulsesStop(); sleep_ms(200); }   // EdgeTX preModelLoad's RF stop (power output drained)
  else { mixerTaskLock(); s_holdLocked = true; }
  s_holdOpen = true;
  s_holdT0 = time_get_ms();
}
void ueReloadHoldEnd() {   // storage_common.cpp postModelLoad (s68), and the reload itself as a backstop
  if (!s_holdOpen) return;
  s_holdOpen = false;
  uint32_t ms = time_get_ms() - s_holdT0;
  if (s_holdLocked) { s_holdLocked = false; mixerTaskUnlock(); }
  uetrims::holdRecord(s_hold, ms + (s_holdStopped ? 200 : 0), s_holdStopped);
  s_holdLogDue = true;
  TRACE("UE save reload: %s %u ms", s_holdStopped ? "pulses stopped" : "mixer held", (unsigned)ms);
}
static void ueHoldLogWrite() {   // menus task, after the ACK went out
  if (!s_holdLogDue) return;
  s_holdLogDue = false;
  char line[72]; uint8_t n = uetrims::holdLine(line, sizeof(line), s_hold);
  f_mkdir("/UE");
  FIL f; UINT bw;
  if (f_open(&f, "/UE/SAVEHOLD.TXT", FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) return;
  f_write(&f, line, n, &bw);
  f_close(&f);
}

// s68 (ADR-0066): MSG_TRIM_OP — EdgeTX's own trim commands. Called from the companion tick, which runs in the menus task
// (perMain), the task EdgeTX's Model Setup and Outputs menus call these from; copy*/moveTrimsToOffsets stop and restart
// the mixer themselves exactly as they do there. Returns 0 or a NackReason.
static uint8_t ueTrimOp(uint8_t op, uint8_t arg) {
  switch (op) {
    case TRIM_RESET:          // colorlcd model_setup.cpp trimsSetupLines "Reset" (B&W: long ENTER on E.Trims > Reset)
      for (uint8_t fmi = 0; fmi < getFlightModeCount(); fmi++) { auto& fm = *flightModeAddress(fmi); memclear(&fm.trim, sizeof(fm.trim)); }   // ue3x-arena
      storageDirty(EE_MODEL);
      AUDIO_WARNING1();
      return 0;
    case TRIMS_TO_SUBTRIMS:   // Outputs "Trims => Subtrims" (storageDirty + AUDIO_WARNING2 inside)
      moveTrimsToOffsets();
      return 0;
    case TRIM_TO_SUBTRIM:     // Outputs channel menu "Copy trim to subtrim" (channel checked by trimOpCheck)
      copyTrimsToOffset(arg);
      return 0;
    case STICK_TO_SUBTRIM:    // Outputs channel menu "Copy stick to subtrim"
      copySticksToOffset(arg);
      return 0;
  }
  return NACK_OUT_OF_RANGE;
}

static void ueModelPushEnd(const Message& m) {
  // {u16 xfer_id} -> verify whole-file CRC + length, then atomic swap (keep .bak) + reload.
  if (m.len < 2) return;
  uint16_t xfer = (uint16_t)(m.payload[0] | (m.payload[1] << 8));
  if (!s_pushActive || xfer != s_pushXferId) { ueModelPushAck(xfer, NACK_PUSH_STATE); return; }
  f_close(&s_pushFile); s_pushActive = false;
  if (s_pushIsFile) {
    // s54: verify, then swap: old file -> "<path>.uebak", temp -> path, drop the backup. Any failure restores the old file.
    s_pushIsFile = false;
    char tmp[96], bak[88]; ueFileTmpPath(tmp, sizeof(tmp));
    if (s_pushOffset != s_pushTotal || s_pushCrc != s_pushExpCrc) { f_unlink(tmp); ueModelPushAck(xfer, NACK_PUSH_CRC); return; }
    // logging started meanwhile, or a folder of that name appeared: never replace a folder
    if (!ueSdWritable(s_pushPath) || ueIsDir(s_pushPath)) { f_unlink(tmp); ueModelPushAck(xfer, NACK_SD_PATH); return; }
    if (ue3xsec::isScriptPath(s_pushPath) && ueModelMayBeLive()) { f_unlink(tmp); ueModelPushAck(xfer, NACK_UNSAFE); return; }   // ue3x-sec (S-14)
    strcpy(bak, s_pushPath); strcat(bak, ".uebak");
    f_unlink(bak);
    bool had = f_rename(s_pushPath, bak) == FR_OK;
    if (f_rename(tmp, s_pushPath) != FR_OK) {
      if (had) f_rename(bak, s_pushPath);
      f_unlink(tmp); ueModelPushAck(xfer, NACK_PUSH_IO); return;
    }
    if (had) f_unlink(bak);
    ueModelPushAck(xfer, 0);
    return;
  }
  char tmpPath[64], livePath[64], bakPath[80], bakfn[LEN_MODEL_FILENAME + 8];
  getModelPath(tmpPath, UE_PUSH_TMP);
  getModelPath(livePath, s_pushFn);
  if (s_pushOffset != s_pushTotal || s_pushCrc != s_pushExpCrc) {   // corrupt/incomplete -> discard, keep original
    f_unlink(tmpPath); ueModelPushAck(xfer, NACK_PUSH_CRC); return;
  }
  // s53 (ADR-0058): the pilot may have switched model on the radio while the file streamed in. Swapping and reloading now
  // would load the old file into the live g_model under the new model's name. Refuse: the live model stays untouched.
  if (!s_pushIsNew) {
    char afn[MODELIDX_STRLEN + sizeof(MODEL_FILENAME_SUFFIX) + 2]; const char* cur = ueActiveModelFn(afn);
    if (!cur || strcmp(cur, s_pushFn) != 0) { f_unlink(tmpPath); ueModelPushAck(xfer, NACK_PUSH_MODEL); return; }
  }
  if (s_pushIsNew) {
    // ADR-0027 restore: temp -> the chosen NEW file, then register WITHOUT activating (no .bak, no reload).
    if (f_rename(tmpPath, livePath) != FR_OK) { f_unlink(tmpPath); ueModelPushAck(xfer, NACK_PUSH_IO); return; }
#if defined(STORAGE_MODELSLIST)
    ModelCell* nc = modelslist.addModel(s_pushFn, false, nullptr);   // register the cell (filename only)
    if (!nc) { ueModelPushAck(xfer, NACK_PUSH_IO); return; }
    modelslabels.updateModelCell(nc);                               // read name/bitmap/labels/rf from the file
    storageDirty(EE_LABELS); storageCheck(true);                    // flush labels.yml via EdgeTX's own path
#else
    int idx = ueModelIdxFromName(s_pushFn);
    if (idx >= 0) loadModelHeader((uint8_t)idx, &modelHeaders[idx]); // refresh the model-select header cache
#endif
    ueModelPushAckNamed(xfer, 0, s_pushFn);                         // committed; tell the app the final filename
    return;
  }
  // Atomic swap: previous model -> <fn>.bak (replace old bak), temp -> live.
  uint8_t i = 0; for (; i < LEN_MODEL_FILENAME && s_pushFn[i]; ++i) bakfn[i] = s_pushFn[i];
  bakfn[i] = 0; strcat(bakfn, ".bak");
  getModelPath(bakPath, bakfn);
  // ue3x-sec (S-09): the model in use steps aside as "<fn>.prv" and becomes the backup only once the new file has
  // loaded. The last good "<fn>.bak" is not touched before that: a file that does not load used to take its place [ue3x-sec]
  // as soon as a second one was pushed. [ue3x-sec]
  char prvPath[80], prvfn[LEN_MODEL_FILENAME + 8];   // ue3x-sec
  strcpy(prvfn, s_pushFn); strcat(prvfn, ".prv");   // ue3x-sec
  getModelPath(prvPath, prvfn);   // ue3x-sec
  f_unlink(prvPath);   // ue3x-sec
  bool hadLive = f_rename(livePath, prvPath) == FR_OK;   // ue3x-sec
  if (f_rename(tmpPath, livePath) != FR_OK) {
    if (hadLive) f_rename(prvPath, livePath);     // swap failed -> restore original   // ue3x-sec
    f_unlink(tmpPath);
    ueModelPushAck(xfer, NACK_PUSH_IO); return;
  }
  // Reload the model live so the pushed edit takes effect immediately (same path EdgeTX uses).
  // s68 (ADR-0066): an app save of the ACTIVE model keeps the radio's live trim and GVar values (C2, ADR-0014): taken
  // here, after the whole file arrived, so a trim moved while it streamed in is kept too. Modes and settings come
  // from the file. Restore-to-radio (BULK_MODEL_NEW) returned above without a reload: a new model flies its own file.
  // The live flight state (timers, telemetry, logical switches, special functions) is kept the same way (below).
  // Option b: all of it with the mixer held (ueReloadHoldBegin/End above).
  UeFlightKeep* fk = ueFlightKeepAlloc();
  // R-COMPANION-GAPS Q1 (owner 2026-12-08): asked once, before the hold (which may stop the pulses for 200 ms)
  const bool rfLive = ueModelMayBeLive();
  ueReloadHoldBegin(s_pushTotal);
  ueC2Keep();
  s_rfKeep.take(g_model, rfLive);   // the radio's RF modules and failsafe, kept if the model may be live
  ueFlightKeepTake(fk);
  // ue3x-sec (S-09): the loader's answer decides. A file it cannot read, one that needs more model memory than the
  // radio has ("model too large"), one it stopped reading before the end, or one with nothing in it that it knows, [ue3x-sec]
  // is not flown in part: the previous file comes back, on the card and in memory. [ue3x-sec]
  bool pushBad = readModel(s_pushFn, (uint8_t*)&g_model, sizeof(g_model), MODELS_PATH) != nullptr   // ue3x-sec
                 || g_modelReadInfo.stoppedEarly || g_modelReadInfo.nothingRead;                      // ue3x-sec
  if (pushBad) {   // ue3x-sec
    f_unlink(livePath);   // ue3x-sec
    if (hadLive) f_rename(prvPath, livePath);   // ue3x-sec
    if (!hadLive || readModel(s_pushFn, (uint8_t*)&g_model, sizeof(g_model), MODELS_PATH) != nullptr) {   // ue3x-sec
      // no previous file to go back to either: a clean default model rather than the remains of two loads [ue3x-sec]
      memset(&g_model, 0, sizeof(g_model)); inputNameIndexReset(); modelArenaInit(); applyDefaultTemplate();   // ue3x-sec
    }   // ue3x-sec
  }   // ue3x-sec
  ueC2Restore();
  bool rfKept = false;
  if (pushBad) s_rfKeep.disarm();   // the previous model is back: its RF is the radio's own already
  else if ((rfKept = s_rfKeep.putBack(g_model))) storageDirty(EE_MODEL);   // the card gets the kept values too
  ueFlightKeepPut(fk);
  postModelLoad(false);              // releases the hold before its slow, non-model part (ueReloadHoldEnd)
  ueReloadHoldEnd();                 // backstop: never leave the mixer held
#if !defined(STORAGE_MODELSLIST)
  refreshCurrentModelHeader();       // R-MODELSYNC: the radio's own Model Select shows the pushed name at once (B&W)
#endif
  free(fk);
  ueKeepFlightState = false; ueReloadModelScripts = true;   // every other load (select, new, boot) resets as EdgeTX does
  if (pushBad) {                     // ue3x-sec (S-09): refused; the model before the push is the model again
    ueModelPushAck(xfer, NACK_PUSH_CRC);   // ue3x-sec
  } else {   // ue3x-sec
    if (hadLive) { f_unlink(bakPath); f_rename(prvPath, bakPath); }   // ue3x-sec: now the previous model is the backup
    if (rfKept) ueModelPushAckFlags(xfer, PUSH_ACK_KEPT_RF);   // committed, RF and failsafe kept (Q1)
    else ueModelPushAck(xfer, 0);      // committed   // ue3x-sec
  }   // ue3x-sec
  ueHoldLogWrite();
}

// Throttle-idle flight-safety check for model SELECT (defined in edgetx.cpp; no public header declares it).
bool isThrottleWarningAlertNeeded();

// ---- Set 6: model radio-ops — copy / delete / select (ADR-0025) -------------------------------------
// Addressed by FILENAME (the app has these from labels.yml). colorlcd uses the modelslist API; mono maps
// "modelNN.yml" -> index. Copy/delete change the model STORE, not live control output (select is separate,
// gated, and not in this build). All return 0 on success or a NackReason. Run from the companion tick
// (main-task context, per s14) — the same context EdgeTX's own model-select screen uses.
#if defined(STORAGE_MODELSLIST)
static ModelCell* ueFindModelCell(const char* fn) {
  for (auto* c : modelslabels.getAllModels())
    if (c && strncmp(c->modelFilename, fn, LEN_MODEL_FILENAME) == 0) return c;
  return nullptr;
}
static uint8_t ueModelCopy(const char* src) {
  ModelCell* c = ueFindModelCell(src);
  if (!c) return NACK_NOT_FOUND;
  storageFlushCurrentModel(); storageCheck(true);               // persist current before touching the SD
  char dup[LEN_MODEL_FILENAME + 1]; memcpy(dup, c->modelFilename, LEN_MODEL_FILENAME); dup[LEN_MODEL_FILENAME] = 0;
  if (!findNextFileIndex(dup, LEN_MODEL_FILENAME, MODELS_PATH)) return NACK_PUSH_IO;
  // sdCopyFile returns nullptr on SUCCESS (an error string on failure) — so a non-null result is the
  // failure case. The old `== nullptr` test was inverted and NACK'd every successful duplicate (field
  // report 2026-10-10 #5: NACK reason=7 although the file copied).
  if (sdCopyFile(c->modelFilename, MODELS_PATH, dup, MODELS_PATH) != nullptr) return NACK_PUSH_IO;
  ModelCell* nc = modelslist.addModel(dup, true, c);            // new cell, copies rf/header from c
  if (!nc) return NACK_PUSH_IO;
  for (const auto& lbl : modelslabels.getLabelsByModel(c)) modelslabels.addLabelToModel(lbl, nc);  // keep labels
  storageDirty(EE_LABELS); storageCheck(true);                  // flush labels.yml NOW via EdgeTX's own path (not direct save)
  return 0;
}
static uint8_t ueModelDelete(const char* name) {
  ModelCell* c = ueFindModelCell(name);
  if (!c) return NACK_NOT_FOUND;
  if (c == modelslist.getCurrentModel()) return NACK_ACTIVE;    // never delete the model in use
  if (modelslist.removeModel(c)) return NACK_PUSH_IO;           // removeModel returns FALSE on success, true on failure
  storageDirty(EE_LABELS); storageCheck(true);                  // flush labels.yml NOW via EdgeTX's own path (not direct save)
  return 0;
}
// SELECT (switch active model, colorlcd). Replicates the model-select screen's load sequence (model_select.cpp),
// start-up checks included (ue3x-alerts, owner decision Q2 2026-11-23): on 3.x the checks are the core's state
// machine, which never blocks, so loadModel(..., true) is safe from the companion tick. The RF stays off until the
// new model's checks pass; the app sees them in MSG_ALERTS. Refused only while the model may be live.   // ue3x-alerts
static uint8_t ueModelSelect(const char* name) {
  if (ueModelMayBeLive()) return NACK_UNSAFE;   // ue3x-sec (S-15)   // ue3x-alerts: the throttle test is the checks' own now
  ModelCell* model = ueFindModelCell(name);
  if (!model) return NACK_NOT_FOUND;
  if (model == modelslist.getCurrentModel()) return 0;          // already active — no-op
  storageFlushCurrentModel();
  storageCheck(true);
  memcpy(g_eeGeneral.currModelFilename, model->modelFilename, LEN_MODEL_FILENAME);
  MainWindow::instance()->enableWidgetRefresh(false);           // pause refresh across the g_model reset
  LayoutFactory::deleteCustomScreens();                         // torn-data guard: drop old model's screens first
  LayoutFactory::deleteTopBarWidgets();
  loadModel(g_eeGeneral.currModelFilename, true);               // ue3x-alerts: the start-up checks, RF held until they pass
  modelslist.setCurrentModel(model);
  LayoutFactory::loadCustomScreens();                           // rebuild for the newly-loaded model
  MainWindow::instance()->enableWidgetRefresh(true);
  storageDirty(EE_GENERAL);
  storageCheck(true);
  return 0;
}
#else
static int ueModelIdxFromName(const char* fn) {
  int v = ue3xsec::modelNumberFromName(fn);   // ue3x-sec (S-29): "modelNN.yml" -> NN, at most 3 digits (a long run of digits ran over an int)
  return (v >= 0 && v < MAX_MODELS) ? v : -1;
}
static int ueNextFreeModelIdx() { for (uint8_t i = 0; i < MAX_MODELS; i++) if (!modelExists(i)) return (int)i; return -1; }
static uint8_t ueModelCopy(const char* src) {
  int idx = ueModelIdxFromName(src); if (idx < 0 || !modelExists((uint8_t)idx)) return NACK_NOT_FOUND;
  int dst = ueNextFreeModelIdx();    if (dst < 0) return NACK_PUSH_IO;
  storageFlushCurrentModel(); storageCheck(true);
  return copyModel((uint8_t)dst, (uint8_t)idx) ? 0 : NACK_PUSH_IO;
}
static uint8_t ueModelDelete(const char* name) {
  int idx = ueModelIdxFromName(name); if (idx < 0 || !modelExists((uint8_t)idx)) return NACK_NOT_FOUND;
  if ((uint8_t)idx == g_eeGeneral.currModel) return NACK_ACTIVE;
  return deleteModel((uint8_t)idx) == 0 ? 0 : NACK_PUSH_IO;
}
// SELECT (mono). As the radio's own model select: the start-up checks run, RF held until they pass (ue3x-alerts, Q2).
static uint8_t ueModelSelect(const char* name) {
  if (ueModelMayBeLive()) return NACK_UNSAFE;   // ue3x-sec (S-15)   // ue3x-alerts
  int idx = ueModelIdxFromName(name); if (idx < 0 || !modelExists((uint8_t)idx)) return NACK_NOT_FOUND;
  if ((uint8_t)idx == g_eeGeneral.currModel) return 0;          // already active
  storageFlushCurrentModel();
  storageCheck(true);
  g_eeGeneral.currModel = (uint8_t)idx;
  loadModel((uint8_t)idx, true);   // ue3x-alerts
  storageDirty(EE_GENERAL);
  storageCheck(true);
  return 0;
}
#endif
// s36 (ADR-0038): create a blank model the way the radio's own Model Select does, then make it active.
// Same native safety gate as SELECT (throttle must be idle).
#if defined(STORAGE_MODELSLIST)
static uint8_t ueModelNew() {
  if (ueModelMayBeLive() || isThrottleWarningAlertNeeded()) return NACK_UNSAFE;   // ue3x-sec (S-15)
  storageFlushCurrentModel();
  storageCheck(true);
  MainWindow::instance()->enableWidgetRefresh(false);           // pause refresh across the g_model reset
  LayoutFactory::deleteCustomScreens();
  LayoutFactory::deleteTopBarWidgets();
  auto newCell = modelslist.addModel("", false);                // colorlcd ModelLabelsWindow::newModel(), blank template
  modelslist.setCurrentModel(newCell);
  createModel();                                                // EdgeTX: setModelDefaults + file + currModelFilename
  LayoutFactory::loadDefaultLayout();
  LayoutFactory::loadCustomScreens();
  MainWindow::instance()->enableWidgetRefresh(true);
  storageDirty(EE_GENERAL);
  storageCheck(true);
  return 0;
}
#else
static uint8_t ueModelNew() {
  if (ueModelMayBeLive() || isThrottleWarningAlertNeeded()) return NACK_UNSAFE;   // ue3x-sec (S-15)
  int idx = ueNextFreeModelIdx(); if (idx < 0) return NACK_PUSH_IO;
  storageFlushCurrentModel();
  storageCheck(true);
  preModelLoad();
  g_eeGeneral.currModel = (uint8_t)idx;
  setModelDefaults((uint8_t)idx);                               // EdgeTX defaults: template, vendor module, "MODELnn"
  storageDirty(EE_GENERAL | EE_MODEL);
  storageCheck(true);                                           // writes modelNN.yml + radio.yml
  postModelLoad(false);
  return 0;
}
#endif

// s36 (ADR-0038): one GLOBAL special function, written atomically with EdgeTX's own radio YAML parser. The payload is
// the entry as radio.yml spells it ("customFn:\n  <i>:\n    swtch: ...\n    func: ...\n    def: ..."); the entry is
// cleared first, so an empty body deletes it. Only that entry may appear, and its function must be available as a
// global function in this build, else the entry is restored and the write refused.
static uint8_t ueFnApply(bool model, uint8_t idx, int16_t swRaw, int16_t srcRaw, const uint8_t* y, uint16_t n);
static uint8_t ueFnApplyLocked(bool model, Ue3xFnList fns, uint8_t idx, const CustomFunctionData& saved,   // ue3x-arena
                               int16_t swRaw, int16_t srcRaw, uint16_t n);
static char ueFnBuf[208];   // the entry's YAML, parsed in place
static uint8_t ueGfApply(uint8_t idx, int16_t swRaw, int16_t srcRaw, const uint8_t* y, uint16_t n) {
  return ueFnApply(false, idx, swRaw, srcRaw, y, n);
}
// s55 (ADR-0059): the same for one MODEL special function (g_model.customFn, the model's YAML nodes): a function-type
// change is one ~40-byte message instead of the whole model file. The pilot's model file follows at the next flush.
static uint8_t ueSfApply(uint8_t idx, int16_t swRaw, int16_t srcRaw, const uint8_t* y, uint16_t n) {
  return ueFnApply(true, idx, swRaw, srcRaw, y, n);
}
static uint8_t ueFnApply(bool model, uint8_t idx, int16_t swRaw, int16_t srcRaw, const uint8_t* y, uint16_t n) {
  if (idx >= MAX_SPECIAL_FUNCTIONS || n < 10 || n > 200) return NACK_BAD_LENGTH;
  char* const buf = ueFnBuf;
  memcpy(buf, y, n); buf[n] = 0;
  if (strncmp(buf, "customFn:\n", 10) != 0) return NACK_BAD_TYPE;
  // ue3x-sec (S-07): the whole text, all n bytes, is this one entry and nothing else (ue3xsec::fnYamlShapeOk). The
  // check here stopped at a NUL and looked at two indents only, while the parser reads all n bytes at any indent. [ue3x-sec]
  if (!ue3xsec::fnYamlShapeOk(buf, n, idx)) return NACK_BAD_TYPE;   // ue3x-sec
  Ue3xFnList fns = { model };   // ue3x-arena: fns[i] looks the entry up in the arena every time
  CustomFunctionData saved = fns[idx];
  if (swRaw != 0x7FFF && (swRaw < SWSRC_FIRST || swRaw > SWSRC_LAST)) return NACK_OUT_OF_RANGE;
  // s55: the mixer task evaluates these entries every cycle. The entry is cleared and rebuilt below, so hold the mixer
  // for that short time: an engaged Override (throttle cut) must never be seen half-written (switch 0 = off).
  mixerTaskLock();
  uint8_t r = ueFnApplyLocked(model, fns, idx, saved, swRaw, srcRaw, n);
  ue3xFnTrim(model);   // ue3x-arena: give back empty entries at the end of the list (a delete, a refused write, the parser's spare one)
  mixerTaskUnlock();
  if (r) return r;
  // a Lua function script (Play Script, RGB LED) is loaded with the model's scripts: reload them, as EdgeTX's SF menu does
  uint8_t fnNow = CFN_FUNC(&fns[idx]);
  uint8_t fnWas = CFN_FUNC(&saved);
  if (model && (fnWas == FUNC_PLAY_SCRIPT || fnWas == FUNC_RGB_LED || fnNow == FUNC_PLAY_SCRIPT || fnNow == FUNC_RGB_LED))
    LUA_LOAD_MODEL_SCRIPTS();
  return 0;
}
static uint8_t ueFnApplyLocked(bool model, Ue3xFnList fns, uint8_t idx, const CustomFunctionData& saved,   // ue3x-arena
                               int16_t swRaw, int16_t srcRaw, uint16_t n) {
  char* const buf = ueFnBuf;
  if (swRaw != 0 && !ue3xFnAlloc(model, idx)) return NACK_OUT_OF_RANGE;   // ue3x-arena: the arena is full
  memset(&fns[idx], 0, sizeof(CustomFunctionData));
  if (swRaw == 0) { storageDirty(model ? EE_MODEL : EE_GENERAL); return 0; }           // no trigger = deleted (EdgeTX lists only triggered ones)
  YamlTreeWalker tree;
  if (model) tree.reset(get_modeldata_nodes(), (uint8_t*)&g_model); else tree.reset(get_radiodata_nodes(), (uint8_t*)&g_eeGeneral);
  YamlParser yp; yp.init(YamlTreeWalker::get_parser_calls(), &tree); yp.set_eof();
  yp.parse(buf, (unsigned)n);
  CustomFunctionData* cf = &fns[idx];
  // The radio names the references (ADR-0028 split): trigger switch, and the source of Volume/Backlight/Play Value.
  cf->swtch = (swRaw == 0x7FFF) ? saved.swtch : ue3xSwFromWire(swRaw);   // ue3x-arena
  uint8_t fn = CFN_FUNC(cf);
  if (srcRaw != 0x7FFF && (fn == FUNC_VOLUME || fn == FUNC_BACKLIGHT || fn == FUNC_PLAY_VALUE)) {
    if (srcRaw < 0 || srcRaw > UE3X_WSRC_LAST) { *cf = saved; return NACK_OUT_OF_RANGE; }   // ue3x-arena
    CFN_PARAM(cf) = 0; CFN_PARAM_SRC(cf) = ue3xSrcFromWire(srcRaw);   // ue3x-arena
  }
  if (!cf->swtch.isNone() && !isAssignableFunctionAvailable(fn, model)) { *cf = saved; return NACK_OUT_OF_RANGE; }   // ue3x-arena
  if (!ue3xFnParamsValid(cf)) { *cf = saved; return NACK_OUT_OF_RANGE; }   // ue3x-sec (S-03): a channel, timer, GVar, module, reset target or sound that does not exist
  storageDirty(model ? EE_MODEL : EE_GENERAL);
  return 0;
}

// Read a {u8 nameLen, name} payload into buf (bounded). Returns false on a bad/empty/oversized name.
static bool ueReadModelName(const Message& m, char* buf, uint8_t cap) {
  if (m.len < 1) return false;
  uint8_t nl = m.payload[0];
  if (nl == 0 || nl >= cap || (uint32_t)(1 + nl) > m.len) return false;
  for (uint8_t i = 0; i < nl; ++i) buf[i] = (char)m.payload[1 + i];
  buf[nl] = 0; return true;
}

static bool     s_inited   = false;
static bool     s_cbSet    = false;
static uint8_t  s_seq      = 0;
static uint32_t s_nowMs    = 0;       // the link layer's clock: time_get_ms() at the start of each tick (R1/F5: it no
                                      // longer counts ticks, so its timers run, and expire, while no tick runs)
static uelife::Life s_life;             // R1: the link layer's lifecycle (ueLifeTick, at the end of this file)
static uint16_t s_keysAccepted = 0;   // observable: KEYs accepted while ATTACHED
// R-COMPANION-GAPS (f): what the cut-the-link rule (ue_ports.h, ue_cfg_ports.cpp) needs to know about the link right now:
// does the companion hold the USB serial receive path, and is it talking over a serial port in UltraEdge mode (not the bay)?
void ueLinkSerial(bool& usbSerialUp, bool& viaAuxSerial)
{
  usbSerialUp = s_cbSet;
#if defined(UE_AUXLINK)
  viaAuxSerial = s_via == UE_VIA_AUX;
  #if defined(UE_BAYLINK)
  if (s_route == UE_ROUTE_BAY) viaAuxSerial = false;
  #endif
#else
  viaAuxSerial = false;
#endif
}

// ---- Subscription table (class-2 streams; docs/08) -------------------------
// A stream is emitted only while subscribed, at its requested rate. Cleared on
// link loss. Keeps the pipe quiet unless the phone is actually watching.
struct Sub { bool active; uint8_t rateHz; uint16_t accumMs; };
static Sub s_subChannels = { false, 0, 0 };
static Sub s_subHome     = { false, 0, 0 };   // Home-screen telemetry (docs/13)
static Sub s_subTelem    = { false, 0, 0 };   // live telemetry sensors (docs/15)
static Sub s_subTelemRaw = { false, 0, 0 };   // raw SPort/CRSF passthrough for ecosystem Lua (docs/32)
static Sub s_subSources  = { false, 0, 0 };   // live input sources: sticks/pots/switches (docs/37)
static Sub s_subModState = { false, 0, 0 };   // s45 (ADR-0048): bind/range state while an RF page is open

// ---- B4b: UX handoff (single-owner UX plane) --------------------------------
// The app asserts ownership of the UX plane while attached (MSG_UX_OWNER present=1). The radio's sounds then reach
// the phone through the unified audio tap below (P2: ultraedgeQueueAudio*), not through a per-SF queue: the 2.x
// MSG_SF_FIRED producer in functions.cpp has no 3.x caller, so its queue and drain were removed (R6,
// LIFECYCLE-REVIEW-2026-12-10). MSG_SF_FIRED (0x16) stays reserved in protocol.h; the app still parses it.
// Control-plane SF (channel override, GVAR, trims, failsafe…) is untouched. Auto-clears if the companion link
// drops, so a yanked cable can never leave the radio muted.
static volatile bool s_uxOwner = false;
extern "C" bool ultraedgeUxOwnerPresent() { return s_uxOwner && s_companionActive; }

// ---- P2: unified audio (docs/ARCH §4) --------------------------------------
// EdgeTX funnels EVERY sound through AudioQueue::playFile (WAVs: system prompts, number call-outs,
// SF tracks, Lua playFile) and AudioQueue::playTone (beeps). While the app owns the UX plane
// (ultraedgeUxOwnerPresent()), the audio.cpp tap diverts each of those calls here instead of the
// radio speaker, and this tick drains the queue to MSG_AUDIO with a FULLY-RESOLVED path — so the
// phone plays exactly what the radio would have, with no fragile name-guessing (which is why the
// old SF-name path is retired: SF audio now rides this same choke point).
//
// Both producers (playFile/playTone) run in the mixer/audio task; the consumer is the companion
// tick (main context). Single-producer/single-consumer ring, loss-tolerant (drop on overflow — a
// dropped beep is harmless; call-out bursts are short and the ring is sized for them).
struct AudioEvt {
  uint8_t  kind;                              // AudioKind
  uint8_t  flags;                             // EdgeTX PLAY_* low bits
  uint8_t  id;                                // prompt id (for AUDIO_FILE / AUDIO_STOP_ID)
  int8_t   freqIncr;                          // AUDIO_TONE sweep
  uint16_t freq, len, pause;                  // AUDIO_TONE params
  char     path[AUDIO_FILENAME_MAXLEN + 1];   // AUDIO_FILE resolved path
};
static const uint8_t AUDIO_Q_LEN = 16;        // power of two
static AudioEvt s_audioQ[AUDIO_Q_LEN];
static volatile uint8_t s_audHead = 0;        // producers: playFile/playTone (mixer/GUI tasks)
static volatile uint8_t s_audTail = 0;        // consumer: companion tick (main context)
static inline uint8_t audNext(uint8_t i) { return (uint8_t)((i + 1) & (AUDIO_Q_LEN - 1)); }

// Lock-free push. Unlike the SF queue (single mixer-task producer), playFile/playTone are called from
// several task contexts, so producers are not strictly serialized. We keep the push lock-free (safe to
// call from any context, incl. a possible ISR caller) and accept the only race consequence: under
// truly concurrent production one event may be overwritten/dropped. Indices are always masked to
// [0,AUDIO_Q_LEN), so there is NO out-of-bounds/corruption — just a lost beep at worst, which audio
// tolerates. The head-advance is the last write (slot filled first), so the consumer never reads a
// half-written slot.
static bool audioQPush(const AudioEvt& src) {
  if (!s_uxOwner || !s_companionActive) return false;
  uint8_t nh = audNext(s_audHead);
  if (nh == s_audTail) return false;          // full — drop (loss-tolerant)
  s_audioQ[s_audHead] = src;
  s_audHead = nh;
  return true;
}

extern "C" void ultraedgeQueueAudioFile(const char* filename, uint8_t flags, uint8_t id) {
  if (!s_uxOwner || !s_companionActive || !filename) return;
  AudioEvt e; e.kind = AUDIO_FILE; e.flags = flags; e.id = id;
  e.freqIncr = 0; e.freq = e.len = e.pause = 0;
  uint8_t k = 0; while (filename[k] && k < AUDIO_FILENAME_MAXLEN) { e.path[k] = filename[k]; k++; }
  e.path[k] = 0;
  audioQPush(e);
}
extern "C" void ultraedgeQueueAudioTone(uint16_t freq, uint16_t len, uint16_t pause,
                                        uint8_t flags, int8_t freqIncr) {
  if (!s_uxOwner || !s_companionActive) return;
  AudioEvt e; e.kind = AUDIO_TONE; e.flags = flags; e.id = 0;
  e.freqIncr = freqIncr; e.freq = freq; e.len = len; e.pause = pause; e.path[0] = 0;
  audioQPush(e);
}
extern "C" void ultraedgeQueueAudioStop(uint8_t kind, uint8_t id) {
  if (!s_uxOwner || !s_companionActive) return;
  AudioEvt e; e.kind = kind; e.flags = 0; e.id = id;
  e.freqIncr = 0; e.freq = e.len = e.pause = 0; e.path[0] = 0;
  audioQPush(e);
}

// Raw passthrough (docs/32): we register our own TelemetryQueue with EdgeTX, which then feeds it
// the SAME raw frames it feeds the built-in Lua fifo (pushTelemetryDataToQueues). We drain it and
// forward the bytes to the app as a transparent pipe; the app's Lua re-frames them. Registered
// lazily (only while a passthrough script is subscribed) so it costs nothing otherwise.
static TelemetryQueue s_telemQueue;
static bool s_telemQueueReg = false;            // actual registration state (owned by the MAIN task)
static volatile bool s_telemQueueWant = false;  // desired state, set from the companion tick
static uint8_t telemProto() {
  return (isModuleCrossfire(EXTERNAL_MODULE) || isModuleCrossfire(INTERNAL_MODULE)) ? 2 : 1;
}
// ADR-0020: registerTelemetryQueue/deregisterTelemetryQueue change the telemetry queue list, which the telemetry
// RX path (the "Telem" software timer: pushTelemetryDataToQueues, timer-service task) walks under
// telemetryQueueMutex. History: the companion tick once ran in that timer task and changed the list mid-walk, which
// powered off colorlcd radios (TX16S). The tick now runs in the menus task (main.cpp systemMain), but still only
// records intent here; ueCompanionMainSync() (below, also the menus task) does the register/deregister, the same
// context Lua widgets use.
static void telemQueueSet(bool on) { s_telemQueueWant = on; }
extern "C" void ueCompanionMainSync() {   // called from perMain() — MAIN task
  if (s_telemQueueWant && !s_telemQueueReg) {
    registerTelemetryQueue(&s_telemQueue); s_telemQueueReg = true;
  } else if (!s_telemQueueWant && s_telemQueueReg) {
    deregisterTelemetryQueue(&s_telemQueue); s_telemQueueReg = false; s_telemQueue.clear();
  }
}

// ---- Class-2 byte budget (docs/08 OQ-L1) -----------------------------------
// Per-tick cap on class-2 bytes so streaming can never starve control/config.
// Back to 400 B/tick (docs/39). The 0.55 raise to 1200 was counterproductive: usbSerialPutc()
// disables IRQs per byte, so more bytes/tick = more IRQ-off time = the module-telemetry UART RX is
// starved → the radio's OWN sensor values (attitude/GPS) update late → the app's horizon lagged even
// though transport is fast (E2E sim proved transport ≈ 2–4 ms). A lean all-sensors telemetry frame
// (~150 B) fits fine at 400; raw is separately bounded per tick below so it can't dominate the tick.
static const uint16_t CLASS2_BYTES_PER_TICK = 400;
static const uint16_t RAW_BYTES_PER_TICK    = 192;   // hard cap on raw passthrough per tick (docs/39)
static uint16_t s_class2Budget = 0;   // refilled each tick

// s27: usbSerialPutc() never checks for room, so writing more than the CDC TX ring holds OVERWROTE bytes not yet
// sent (QX7 / STM32F2 ring = 512 B: model pulls arrived with most chunks missing → CRC fail; field report
// 2026-10-12). A frame now goes out only WHOLE: wait briefly for room, else drop it whole — never a torn frame. If
// the phone stops reading (ring stays full) we stop waiting until it drains again, so the main task never stalls.
static bool s_txStalled = false;
static bool ueTxRoom(size_t n)
{
  uint32_t room = UE_TXFREE();
  if (room >= n) { if (room > 256) s_txStalled = false; return true; }
  if (s_txStalled) return false;
  uint32_t t0 = time_get_ms();
  while (UE_TXFREE() < n) if (time_get_ms() - t0 >= 20) { s_txStalled = true; return false; }
  return true;
}
static void emitBytes(const uint8_t* b, size_t n)
{
  if (!ueTxRoom(n)) return;
  for (size_t i = 0; i < n; ++i) UE_PUTC(b[i]);
}

// Build one control/reply frame and emit it, STREAMED byte by byte (no frame buffer). s23: the old version
// encoded into a 64-byte local; encodeFrame() returns 0 when the escaped frame doesn't fit, so any reply over
// ~55 bytes was SILENTLY never sent — an SD_LIST of a non-empty /LOGS or /MODELS (BUG-007, "Reading /LOGS…"
// forever), long BULK_BEGIN names, long audio paths. Same wire format as encodeFrame (SOF, escaped header +
// payload + CRC16-CCITT), any length up to MAX_PAYLOAD, and no stack/RAM cost.
static void emitEsc(uint8_t b) {
  if (b == SOF || b == ESC) { UE_PUTC(ESC); UE_PUTC((uint8_t)(b ^ ESC_XOR)); }
  else UE_PUTC(b);
}
// s51 (v1.2.1): the bytes a frame really takes on the wire (SOF + every escaped header/payload/CRC byte).
static size_t escLen(const uint8_t* b, size_t n) {
  size_t w = n;
  for (size_t i = 0; i < n; ++i) if (b[i] == SOF || b[i] == ESC) ++w;
  return w;
}
static void emitMsg(uint8_t type, const uint8_t* payload, uint16_t len)
{
  if (len > MAX_PAYLOAD || (len && !payload)) return;
  const uint8_t hdr[HEADER_LEN] = { PROTO_VERSION, type, s_seq, (uint8_t)(len & 0xFF), (uint8_t)(len >> 8) };
  uint16_t crc = crc16_update(crc16_update(0xFFFF, hdr, HEADER_LEN), payload, len);
  const uint8_t cb[2] = { (uint8_t)(crc & 0xFF), (uint8_t)(crc >> 8) };
  // s27: whole frame or nothing. s51 (v1.2.1): reserve the frame's EXACT wire length, not the all-escaped worst case
  // 1+2*(5+len+2). On STM32F2 radios (QX7, X9D/X9D+, X9 Lite, T12, TX12, T8, ...) the CDC TX ring is 512 bytes, so the
  // worst case refused every reply over 248 payload bytes forever: MSG_RADIO_INFO (~330-420 B, the radio was never
  // identified), MSG_SD_LIST_NEWEST_RESP pages with long log names. Escapes are rare (SOF/ESC bytes only), so these fit.
  if (!ueTxRoom(1 + escLen(hdr, HEADER_LEN) + escLen(payload, len) + escLen(cb, 2))) return;
  s_seq++;
  UE_PUTC(SOF);   // s52: USB or the AUX link, whichever holds the companion
  for (uint8_t i = 0; i < HEADER_LEN; ++i) emitEsc(hdr[i]);
  for (uint16_t i = 0; i < len; ++i) emitEsc(payload[i]);
  emitEsc((uint8_t)(crc & 0xFF)); emitEsc((uint8_t)(crc >> 8));
}

// Class-2 emit: only if this tick's budget allows; decrements the budget.
static bool emitClass2(const uint8_t* b, size_t n)
{
  if (n > s_class2Budget) return false;   // over budget this tick — skip (loss-tolerant)
  if (UE_TXFREE() < n) return false;   // s27: no room right now — skip, never wait (loss-tolerant)
  emitBytes(b, n);
  s_class2Budget -= (uint16_t)n;
  return true;
}

// ---- Paced describe-page generator (class-1, reliable; docs/09) -------------
// A page snapshot is many frames (Model Setup 16, Outputs 8ch×4). Emitting them
// all in one tick overruns the USB-CDC TX ring — usbSerialPutc() advances the
// write pointer WITHOUT checking free space, so a burst clobbers unsent bytes and
// the host only sees a few whole frames near the tail. (This is why the Outputs
// page rendered only its last field and Model Setup rendered none on hardware,
// while the cloud encode/decode cross-check — which never touches the FIFO —
// passed.) Fix: build one frame at a time and emit it only while the ring has
// room, spreading the snapshot across ticks.
static bool     s_descActive = false;
static uint16_t s_descPage   = 0;    // page being described (16-bit, docs/10)
static uint16_t s_descRow    = 0;    // current row index
static uint8_t  s_descPhase  = 0;    // 0 = emit FIELD_DESC, 1 = emit CONFIG_VALUE
static bool     s_descEnded  = false;// PAGE_DESC_END emitted
static uint8_t  s_descBuf[MAX_FRAME_WIRE];
static size_t   s_descLen    = 0;    // pending bytes not yet accepted by the FIFO

// Build the next describe frame into s_descBuf; returns its length and advances
// the row/phase cursor. Skips server-side-hidden rows. Returns 0 once the whole
// job (all visible rows + PAGE_DESC_END) is emitted.
static size_t buildNextDescribe() {
  for (;;) {
    RowDef r; char buf[16];
    if (!pageRow(s_descPage, s_descRow, r, buf)) {
      if (s_descEnded) return 0;
      s_descEnded = true;
      uint8_t e[2] = { (uint8_t)(s_descPage & 0xFF), (uint8_t)(s_descPage >> 8) };
      return encodeFrame(MSG_PAGE_DESC_END, s_seq++, e, 2, s_descBuf, sizeof(s_descBuf));
    }
    if (!r.visible) { s_descRow++; s_descPhase = 0; continue; }
    if (s_descPhase == 0) {
      // s70: rows with long option lists (module Type ~300 bytes, SF Function ~300) overflowed the 200-byte stack
      // buffer this used to be. buildNextDescribe runs only in ultraedgeCompanionTick (main task, perMain), one row at
      // a time, never re-entered: one static payload-sized buffer, off the task stack.
      static uint8_t dp[MAX_PAYLOAD]; size_t dn = buildRowDesc(s_descPage, r, dp);
      s_descPhase = 1;
      return encodeFrame(MSG_FIELD_DESC, s_seq++, dp, (uint16_t)dn, s_descBuf, sizeof(s_descBuf));
    } else {
      uint8_t vp[4 + 72]; size_t vn = cfgGet(r.id, vp);
      s_descRow++; s_descPhase = 0;
      if (vn) return encodeFrame(MSG_CONFIG_VALUE, s_seq++, vp, (uint16_t)vn, s_descBuf, sizeof(s_descBuf));
      // row has no value payload — loop to next row
    }
  }
}

// ---- Home-screen telemetry (class-2 stream, docs/13) -----------------------
// Compact main-view snapshot the app renders as an EdgeTX-style home page:
// gimbal trims, stick positions, running timer values, RSSI, TX battery, flight
// mode. All in EdgeTX internal units; the APP owns every label and scale (no
// strings on the wire, consistent with the app-owns-naming principle, docs/12).
// Layout matches MSG_HOME in protocol.h.
static size_t buildHomePayload(uint8_t* p) {
  size_t o = 0;
  auto put16 = [&](int16_t v){ p[o++]=(uint8_t)(v&0xFF); p[o++]=(uint8_t)((v>>8)&0xFF); };
  auto put32 = [&](int32_t v){ p[o++]=(uint8_t)(v&0xFF); p[o++]=(uint8_t)((v>>8)&0xFF);
                               p[o++]=(uint8_t)((v>>16)&0xFF); p[o++]=(uint8_t)((v>>24)&0xFF); };

  // trims: emitted in DISPLAY-SLOT order LH, LV, RV, RH (docs/13) so the app draws
  // slot i at a fixed screen position regardless of stick mode. This mirrors the
  // colorlcd main view exactly: value at slot s = getTrimValue(fm, convertMode(s)).
  // ADC_MAIN_LH/LV/RV/RH == 0/1/2/3 are the physical slots.
  const uint8_t nTrim = 4;
  p[o++] = nTrim;
  for (uint8_t s = 0; s < nTrim; ++s)
    put16((int16_t)getTrimValue(mixerCurrentFlightMode, inputMappingConvertMode(s)));

  // sticks: 4 gimbal axes in physical slot order LH, LV, RV, RH (calibratedAnalogs).
  // The vertical axis that is the throttle gets the throttle-reversed inversion the
  // radio's own main view applies, so up == high throttle matches the radio.
  const uint8_t nStick = MAX_STICKS;
  p[o++] = nStick;
  for (uint8_t s = 0; s < nStick; ++s) {
    int16_t v = (int16_t)calibratedAnalogs[s];
    bool vert = (s == ADC_MAIN_LV || s == ADC_MAIN_RV);
    if (vert && g_model.throttleReversed &&
        inputMappingConvertMode(s) == inputMappingGetThrottle())
      v = -v;
    put16(v);
  }

  // timers: running value in seconds for each model timer.
  const uint8_t nTimer = MAX_TIMERS;
  p[o++] = nTimer;
  for (uint8_t i = 0; i < nTimer; ++i) put32((int32_t)timersStates[i].val);

  // switch positions: -1/0/1 per physical switch (app names them from CAPS).
  uint8_t nSw = (uint8_t)switchGetMaxAllSwitches();
  if (nSw > 24) nSw = 24;
  p[o++] = nSw;
  for (uint8_t i = 0; i < nSw; ++i) {
    int8_t pos = 0;
    if (SWITCH_EXISTS(i)) {
      switch (switchGetPosition(i)) {   // 0=up,1=mid,2=down -> -1/0/1
        case 0: pos = -1; break; case 1: pos = 0; break; default: pos = 1; break;
      }
    }
    p[o++] = (uint8_t)pos;
  }

  // flags / rssi / battery(0.1V) / flight-mode id / stick mode (0..3 = mode 1..4)
  uint8_t flags = 0;
  p[o++] = flags;
  p[o++] = (uint8_t)TELEMETRY_RSSI();
  p[o++] = (uint8_t)g_vbat100mV;                  // already in 0.1V units
  p[o++] = (uint8_t)mixerCurrentFlightMode;
  p[o++] = (uint8_t)g_eeGeneral.stickMode;        // informational; app draws physical slots
  return o;
}

// ---- Structural list edits (MSG_LIST_OP, docs/13) --------------------------
// Insert-before / append / delete for the variable-length model lists. We use
// EdgeTX's OWN insertMix/deleteMix (they memmove the array under mixerTaskStop),
// and mirror that exact discipline for Expos/LS/SF with a generic array shift so
// the control path is never touched mid-edit. Returns 0 or a NACK reason.
// Counts the used items in a fixed array (an item is "used" per its own validity).
static uint8_t listUsedExpos() { /* ue3x-arena */ uint8_t n=0; for (uint8_t i=0;i<MAX_EXPOS;i++) if (EXPO_VALID(ue3xExpo(i))) n++; return n; }

// ue3x-arena: the generic array shift helpers (arrInsert / arrDelete) are gone: the lists live in the model arena and
// are edited with EdgeTX's insertExpo / deleteExpo / insertMix / deleteMix.

// s57: EdgeTX's own new-input defaults — colorlcd insertExpo(idx, input) (model_inputs.cpp); the 128x64/212x64 GUI's
// insertExpo(idx) (stdlcd model_inputs.cpp) also steps on to the next source the radio has.
// ue3x-arena: on EdgeTX main the insert, its defaults and the arena slot are EdgeTX's own insertExpo (expos.cpp), one
// function for every screen type. Returns false when the model arena is full.
static bool ueInsertExpoLikeEdgeTX(uint8_t at, uint8_t chn) {
  return ue3xInsertExpo(at, chn);   // ue3x-arena
}

static uint8_t doListOp(uint16_t base, uint16_t index, uint8_t op, uint16_t arg) {
  switch (base) {
    case CFG_MIX_BASE: {
      uint8_t used = getMixCount();
      if (op == LIST_DELETE) { if (index>=used) return NACK_OUT_OF_RANGE; deleteMix((uint8_t)index); return 0; }
      if (used >= MAX_MIXERS) return NACK_OUT_OF_RANGE;
      // BUG-004 (structural, mixes): "＋ New mix" (APPEND) → a NEW channel (next after the last),
      // consistent with "New input". Per-line "Insert after/before" still keep the ref line's channel
      // (add a line within that channel, which mixes legitimately support).
      uint8_t at, ch;
      if (op == LIST_APPEND && arg) {
        // s57 (owner 2026-11-06, EdgeTX colorlcd ModelMixesPage::newMix): "＋ New mix" offers the channels without mixes;
        // arg = the chosen channel + 1. The line goes where EdgeTX puts it: after every line of a lower channel.
        ch = (uint8_t)(arg - 1);
        if (arg > MAX_OUTPUT_CHANNELS) return NACK_OUT_OF_RANGE;
        for (at = 0; at < used && ue3xMix(at)->destCh <= ch; at++) {}   // ue3x-arena
      }
      else if (op == LIST_APPEND) {
        at = used;
        ch = used ? (uint8_t)(ue3xMix(used-1)->destCh + 1) : 0;   // ue3x-arena
        if (ch >= MAX_OUTPUT_CHANNELS) ch = (uint8_t)(MAX_OUTPUT_CHANNELS - 1);
      }
      else {
        if (index >= used && used) return NACK_OUT_OF_RANGE;
        uint8_t ref = (used ? (index < used ? (uint8_t)index : (uint8_t)(used-1)) : 0);
        ch = used ? ue3xMix(ref)->destCh : 0;   // ue3x-arena
        at = (op == LIST_INSERT_AFTER) ? (uint8_t)(ref + 1) : ref;   // after -> ref+1
      }
      if (at > used) at = used;   // ue3x-sec (S-17): never past the end of the list ("insert after" on an empty list gave 1)
      if (at > MAX_MIXERS-1) at = MAX_MIXERS-1;
      return ue3xInsertMix(at, ch) ? 0 : NACK_OUT_OF_RANGE;   // ue3x-arena: refused when the model arena is full
    }
    case CFG_INPUT_BASE: {
      uint8_t used = listUsedExpos();
      if (op == LIST_DELETE) {
        if (index>=used) return NACK_OUT_OF_RANGE;
        deleteExpo((uint8_t)index); return 0;   // ue3x-arena: EdgeTX's own delete (mixer stopped, storageDirty inside)
      }
      if (used >= MAX_EXPOS) return NACK_OUT_OF_RANGE;
      // insert on the SAME input channel (chn) as the reference line.
      uint8_t at, chn;
      if (op == LIST_APPEND && arg) {
        // s57 (EdgeTX colorlcd ModelInputsPage::newInput): "＋ New input" offers the unused inputs; arg = input + 1.
        // EdgeTX's insertExpo(index, input) at EdgeTX's place (after every line of a lower input), with its defaults.
        if (arg > MAX_INPUTS) return NACK_OUT_OF_RANGE;
        chn = (uint8_t)(arg - 1);
        for (at = 0; at < used && ue3xExpo(at)->chn <= chn; at++) {}   // ue3x-arena
        return ueInsertExpoLikeEdgeTX(at, chn) ? 0 : NACK_OUT_OF_RANGE;   // ue3x-arena: refused when the model arena is full
      }
      // BUG-004: "＋ New input" (APPEND) must create a NEW input — the NEXT channel after the last —
      // not another expo line on the last input (that produced IN6 nesting under IN5). INSERT/
      // INSERT_AFTER (from a line's menu) still keep the ref line's chn = add a line within that input.
      if (op == LIST_APPEND) {
        at = used;
        chn = used ? (uint8_t)(ue3xExpo(used-1)->chn + 1) : 0;   // ue3x-arena
        if (chn >= MAX_INPUTS) chn = (uint8_t)(MAX_INPUTS - 1);
      }
      else {
        if (index >= used && used) return NACK_OUT_OF_RANGE;
        uint8_t ref = (used ? (index < used ? (uint8_t)index : (uint8_t)(used-1)) : 0);
        chn = used ? ue3xExpo(ref)->chn : 0;   // ue3x-arena
        at = (op == LIST_INSERT_AFTER) ? (uint8_t)(ref + 1) : ref;
      }
      if (at > used) at = used;   // ue3x-sec (S-17)
      if (at > MAX_EXPOS-1) at = MAX_EXPOS-1;
      // ue3x-arena: the same line as before (first stick, 100 %, pos+neg; the user picks Source next), in an arena slot
      return ue3xInsertExpoPlain(at, chn) ? 0 : NACK_OUT_OF_RANGE;   // ue3x-arena: refused when the model arena is full
    }
    case CFG_LS_BASE: {
      if (index>=MAX_LOGICAL_SWITCHES) return NACK_OUT_OF_RANGE;
      if (op == LIST_DELETE) {
        ue3xLswClear((uint8_t)index);   // ue3x-arena
        storageDirty(EE_MODEL); return 0;
      }
      // LS/SF are FIXED-size lists (no insert/append) — clearing is the "delete".
      return NACK_BAD_TYPE;
    }
    case CFG_SF_BASE: {
      if (index>=MAX_SPECIAL_FUNCTIONS) return NACK_OUT_OF_RANGE;
      if (op == LIST_DELETE) {
        ue3xCustomFnClear((uint8_t)index);   // ue3x-arena
        storageDirty(EE_MODEL); return 0;
      }
      return NACK_BAD_TYPE;
    }
    case CFG_TELEM_BASE: return ueSensorsListOp(index, op, arg);   // R-COMPANION-GAPS (c), ue_cfg_sensors.cpp
    default: return NACK_UNKNOWN_FIELD;
  }
}

// s44 (HF-2, owner report 2026-10-25): modules the app put into BIND or RANGECHECK. A range check keeps the module at
// reduced power, so it must never outlive the companion session that started it (EdgeTX's own range dialog ends it
// on close; the app's page can't be "closed" when the cable is pulled).
static uint8_t s_appModMask = 0;
static bool s_modStateDirty = false;   // s45: send MSG_MOD_STATE at the next tick

// s45 (ADR-0048): the same side effects as EdgeTX's MODEL SETUP bind/range buttons (gui/128x64/model_setup.cpp).
static void ueSetModuleModeLikeEdgeTX(uint8_t mod, ModuleSettingsMode md)
{
  uint8_t old = moduleState[mod].mode;
  if (md == MODULE_MODE_BIND && isModuleELRS(mod))
    AUDIO_PLAY(AU_SPECIAL_SOUND_CHEEP);   // ELRS bind is a single frame: EdgeTX plays the sound itself
  setModuleMode(mod, md);
#if defined(MULTIMODULE)
  if (isModuleMultimodule(mod) && old != md) {
    if (md == MODULE_MODE_BIND) setMultiBindStatus(mod, MULTI_BIND_INITIATED);
    else if (getMultiBindStatus(mod) != MULTI_BIND_NONE) setMultiBindStatus(mod, MULTI_BIND_NONE);
  }
#endif
#if defined(DSMP)
  if (isModuleDSMP(mod) && old != md && old == MODULE_MODE_BIND) restartModule(mod);   // EdgeTX restarts DSMP after bind
#endif
  (void)old;
}

static void ueStopAppModActions()
{
  for (uint8_t mod = 0; mod < NUM_MODULES; mod++) {
    if (!(s_appModMask & (1u << mod))) continue;
    if (moduleState[mod].mode == MODULE_MODE_BIND || moduleState[mod].mode == MODULE_MODE_RANGECHECK)
      ueSetModuleModeLikeEdgeTX(mod, MODULE_MODE_NORMAL);
  }
  s_appModMask = 0;
}

// ue3x-sec (S-19): work per tick. Frames handed out this tick, and whether one of them worked on the card.
static uint8_t s_tickFrames = 0;     // ue3x-sec
static bool    s_tickSdDone = false; // ue3x-sec
static inline bool ueDrainMore() { return s_tickFrames < ue3xsec::MAX_FRAMES_PER_TICK && !s_tickSdDone; }   // ue3x-sec

// Decoder callback: one decoded, CRC-valid frame.
static void onFrame(const Message& m, void*)
{
  UE_CRUMB(30); UE_CRUMB_MSG(m.type);   // dispatching a decoded frame (msg type recorded)
  // TAKEOVER: ANY frame that reaches here passed HDLC framing + CRC16 + proto-version — a genuine companion frame
  // (stock CLI / telemetry chatter never decodes as one). The first such frame, of any type (not only HELLO), takes
  // over the Serial RX and keeps it: latching on every valid frame means a transient reset can't leave us
  // permanently silent — the next heartbeat re-arms emission. Before ATTACHED, frames outside the pre-HELLO list
  // still get NACK_NOT_ATTACHED below (ue3x-sec S-08).
  s_companionActive = true;

  // Feed link state first (handshake/heartbeat tracking + re-attach on resumed traffic).
  s_link.onMessage(m, s_nowMs);

  // ue3x-sec (S-19): count the frame for this tick's limit; a request that works on the card ends this tick's receive loop
  s_tickFrames++;   // ue3x-sec
  if (ue3xsec::isSdHeavy(m.type)) s_tickSdDone = true;   // ue3x-sec
  // ue3x-sec (S-08, S-28): before HELLO only HELLO, the keepalive, the three firmware reads and the stream
  // subscriptions are taken. Any other request is answered NACK_NOT_ATTACHED here, whatever its handler checks. [ue3x-sec]
  if (ue3xsec::refusedNotAttached(m.type, s_link.companionInputAllowed())) {   // ue3x-sec
    uint8_t nk[2] = { m.seq, NACK_NOT_ATTACHED };   // ue3x-sec
    emitMsg(MSG_NACK, nk, 2);   // ue3x-sec
    return;   // ue3x-sec
  }   // ue3x-sec

  uint8_t f[MAX_FRAME_WIRE]; size_t n;

  if (m.type == MSG_HELLO) {
    // Capture the app's advertised capabilities (payload: proto_ver(1), fw_ver(4), role(1), caps(4)).
    if (m.len >= 10) {
      s_peerProto = m.payload[0];
      s_peerCaps  = (uint32_t)m.payload[6] | ((uint32_t)m.payload[7]<<8)
                  | ((uint32_t)m.payload[8]<<16) | ((uint32_t)m.payload[9]<<24);
    }
    // Respond to a host HELLO with HELLO_ACK, advertising THIS build's caps.
    Hello h; h.proto_ver = PROTO_VERSION; h.fw_ver = 0x00040000;
    h.role = ROLE_RADIO; h.caps = UE_LOCAL_CAPS
#if defined(UE_AUXLINK)
             | ueAuxModeCaps()   // s59: only a radio with an AUX1 port
#endif
             ;
    n = encodeHello(s_seq++, h, /*ack=*/true, f, sizeof(f));
    emitBytes(f, n);
  }
  else if (m.type == MSG_KEY) {
    // GATING: act only when ATTACHED. Otherwise ignore (no reply).
    if (s_link.companionInputAllowed()) {
      s_keysAccepted++;
      // ACK carries the running accepted-count in the payload for visibility.
      uint8_t p[3] = { m.seq, (uint8_t)(s_keysAccepted & 0xFF),
                       (uint8_t)(s_keysAccepted >> 8) };
      emitMsg(MSG_ACK, p, sizeof(p));
    }
    // else: DETACHED/HANDSHAKING -> input inert, dropped silently.
  }
  else if (m.type == MSG_CONFIG_READ) {
    // Reads are allowed regardless of link state (no side effects).
    if (m.len >= 2) {
      uint16_t id = (uint16_t)(m.payload[0] | (m.payload[1] << 8));
      uint8_t vp[4 + 64];
      size_t vn = cfgGet(id, vp);
      if (vn > 0) { n = encodeFrame(MSG_CONFIG_VALUE, s_seq++, vp, (uint16_t)vn, f, sizeof(f)); emitBytes(f, n); }
      else {
        uint8_t nk[2] = { m.seq, NACK_UNKNOWN_FIELD };
        emitMsg(MSG_NACK, nk, 2);
      }
    }
  }
  else if (m.type == MSG_CONFIG_WRITE) {
    // GATING: writes only when ATTACHED.
    uint8_t reason;
    if (!s_link.companionInputAllowed()) reason = NACK_NOT_ATTACHED;
    else if (m.len < 4) reason = NACK_BAD_LENGTH;
    else {
      uint16_t id = (uint16_t)(m.payload[0] | (m.payload[1] << 8));
      uint8_t type = m.payload[2], len = m.payload[3];
      if ((size_t)(4 + len) > m.len) reason = NACK_BAD_LENGTH;
      // ue3x-sec (S-02, S-15, S-22, S-23): module, stick mode, throttle and output reverse, the throttle-idle
      // settings, USB mode and AUX1 mode are not written while the model may be live [ue3x-sec]
      else if (ue3xsec::cfgRefusedWhileLive(id, NUM_MODULES) && ueModelMayBeLive()) reason = NACK_UNSAFE;   // ue3x-sec
      else reason = cfgSet(id, type, &m.payload[4], len);
    }
    if (reason == 0) {
      uint16_t wid = (m.len >= 2) ? (uint16_t)(m.payload[0] | (m.payload[1] << 8)) : 0;
      uint8_t a[2] = { m.seq, (uint8_t)(writeIsStructural(wid) ? ACK_RESTRUCTURE : 0) };
      emitMsg(MSG_ACK, a, 2);
    } else {
      uint8_t nk[2] = { m.seq, reason };
      emitMsg(MSG_NACK, nk, 2);
    }
  }
  else if (m.type == MSG_CAL) {
    // Calibration (Set 4): drive EdgeTX's own adcCalib* via {u8 op}. GATED on ATTACHED (writes g_eeGeneral).
    if (s_link.companionInputAllowed() && m.len >= 1) {   // ue3x-sec
      uint8_t reason = ueCalHandle(m.payload[0]);   // ue3x-sec
      if (reason) { uint8_t nk[2] = { m.seq, reason }; emitMsg(MSG_NACK, nk, 2); }   // ue3x-sec (S-06): a refusal is answered; a step taken stays unanswered as before
    }   // ue3x-sec
  }
  else if (m.type == MSG_MOD_ACTION) {
    // Set 3c: bind / range / stop on a module via EdgeTX's own setModuleMode. GATED on ATTACHED.
    // s44 (HF-2): remember which modules the app put into bind/range so a lost link returns them to NORMAL.
    // s45 (ADR-0048): answered (ACK / NACK), EdgeTX's availability rules and side effects applied, state reported.
    uint8_t reason = 0;
    if (!s_link.companionInputAllowed()) reason = NACK_NOT_ATTACHED;
    else if (m.len < 2) reason = NACK_BAD_LENGTH;
    else if (m.payload[0] >= NUM_MODULES) reason = NACK_OUT_OF_RANGE;
    else {
      uint8_t mod = m.payload[0], act = m.payload[1];
      if (act > 2) reason = NACK_OUT_OF_RANGE;                                      // ue3x-sec: 0 stop, 1 bind, 2 range
      else if (ue3xsec::modActionRefused(act, ueModuleBindOrRange())) reason = NACK_UNSAFE;   // ue3x-sec (S-02, 2026-12-01): bind/range work while linked; not while one already runs; stop always works
      else if (act == 1 && !isModuleBindRangeAvailable(mod)) reason = NACK_UNSUPPORTED;   // ue3x-sec
      else if (act == 2 && !isModuleRangeAvailable(mod)) reason = NACK_UNSUPPORTED;
      else {
        ModuleSettingsMode md = (act == 1) ? MODULE_MODE_BIND
                              : (act == 2) ? MODULE_MODE_RANGECHECK : MODULE_MODE_NORMAL;
        ueSetModuleModeLikeEdgeTX(mod, md);
        if (md == MODULE_MODE_NORMAL) s_appModMask &= (uint8_t)~(1u << mod); else s_appModMask |= (uint8_t)(1u << mod);
        s_modStateDirty = true;
      }
    }
    if (reason == 0) { uint8_t a[1] = { m.seq }; emitMsg(MSG_ACK, a, 1); }
    else { uint8_t nk[2] = { m.seq, reason }; emitMsg(MSG_NACK, nk, 2); }
  }
  else if (m.type == MSG_TRIM_OP) {
    // s68 (ADR-0066): {u8 op, u8 arg} -> ACK / NACK, like MSG_MOD_ACTION. GATED on ATTACHED. Refused while a model save is
    // being received: its reload would bring back the subtrims the op just changed (the app retries after the commit).
    uint8_t op = m.len >= 1 ? m.payload[0] : 0, arg = m.len >= 2 ? m.payload[1] : 0;
    uint8_t reason = uetrims::trimOpCheck(s_link.companionInputAllowed(), m.len, op, arg,
                                          s_pushActive && !s_pushIsFile && !s_pushIsNew, MAX_OUTPUT_CHANNELS);
    if (reason == 0) reason = ueTrimOp(op, arg);
    if (reason == 0) { uint8_t a[1] = { m.seq }; emitMsg(MSG_ACK, a, 1); }
    else { uint8_t nk[2] = { m.seq, reason }; emitMsg(MSG_NACK, nk, 2); }
  }
  else if (m.type == MSG_LIST_OP) {
    // Structural list edit (docs/13). GATED on ATTACHED, like writes.
    uint8_t reason;
    if (!s_link.companionInputAllowed()) reason = NACK_NOT_ATTACHED;
    else if (m.len < 7) reason = NACK_BAD_LENGTH;
    else {
      uint16_t base  = (uint16_t)(m.payload[0] | (m.payload[1] << 8));
      uint16_t index = (uint16_t)(m.payload[2] | (m.payload[3] << 8));
      uint8_t  op    = m.payload[4];
      uint16_t arg   = (uint16_t)(m.payload[5] | (m.payload[6] << 8));
      reason = doListOp(base, index, op, arg);
    }
    if (reason == 0) {
      uint8_t a[2] = { m.seq, ACK_RESTRUCTURE };   // always re-describe after a list edit
      emitMsg(MSG_ACK, a, 2);
    } else {
      uint8_t nk[2] = { m.seq, reason };
      emitMsg(MSG_NACK, nk, 2);
    }
  }
  else if (m.type == MSG_SUB_SET) {
    // {stream_id, rate_hz} — subscribe to a class-2 stream.
    if (m.len >= 2) {
      uint8_t stream = m.payload[0], rate = m.payload[1];
      if (rate == 0) rate = 1; if (rate > 50) rate = 50;   // clamp
      if (stream == STREAM_CHANNELS) { s_subChannels.active = true; s_subChannels.rateHz = rate; s_subChannels.accumMs = 0; }
      else if (stream == STREAM_HOME) { s_subHome.active = true; s_subHome.rateHz = rate; s_subHome.accumMs = 0; }
      else if (stream == STREAM_TELEMETRY) { s_subTelem.active = true; s_subTelem.rateHz = rate; s_subTelem.accumMs = 0; }
      else if (stream == STREAM_TELEM_RAW) { s_subTelemRaw.active = true; s_subTelemRaw.rateHz = rate; s_subTelemRaw.accumMs = 0; telemQueueSet(true); }
      else if (stream == STREAM_SOURCES) { s_subSources.active = true; s_subSources.rateHz = rate; s_subSources.accumMs = 0; }
      else if (stream == STREAM_MODSTATE) { s_subModState.active = true; s_subModState.rateHz = rate ? rate : 2; s_subModState.accumMs = 0; s_modStateDirty = true; }
      uint8_t a[1] = { m.seq }; emitMsg(MSG_ACK, a, 1);
    }
  }
  else if (m.type == MSG_SUB_CLEAR) {
    if (m.len >= 1) {
      uint8_t stream = m.payload[0];
      if (stream == STREAM_CHANNELS) s_subChannels.active = false;
      else if (stream == STREAM_HOME) s_subHome.active = false;
      else if (stream == STREAM_TELEMETRY) s_subTelem.active = false;
      else if (stream == STREAM_TELEM_RAW) { s_subTelemRaw.active = false; telemQueueSet(false); }
      else if (stream == STREAM_SOURCES) s_subSources.active = false;
      else if (stream == STREAM_MODSTATE) s_subModState.active = false;
      uint8_t a[1] = { m.seq }; emitMsg(MSG_ACK, a, 1);
    }
  }
  else if (m.type == MSG_UX_OWNER) {
    // B4b: the app claims/relinquishes the UX plane. present=1 → the radio's sounds go to the phone through the
    // audio tap (MSG_AUDIO, P2) instead of its speaker; present=0 → radio owns UX as normal. (docs/37)
    if (m.len >= 1) { s_uxOwner = (m.payload[0] != 0); uint8_t a[1] = { m.seq }; emitMsg(MSG_ACK, a, 1); }
  }
  else if (m.type == MSG_TELEM_PUSH) {
    // Inject a passthrough frame toward the module (app Lua crossfireTelemetryPush). ADR-0021: enables
    // interactive CRSF tools (ELRS) running in the app's Lua engine to configure the link. Payload is
    // {u8 proto, u8 len, bytes[len]}; proto 2 = CRSF with bytes = [command, payload...]. We replicate
    // EdgeTX's luaCrossfireTelemetryPush (api_general.cpp): frame into outputTelemetryBuffer + CRC(s) +
    // destination. ACK byte = 1 if queued (push() returns true), else 0 (buffer busy / no CRSF module).
    uint8_t ok = 0;
    if (m.len >= 2) {
      uint8_t proto = m.payload[0];
      uint8_t n = m.payload[1];
      const uint8_t* d = (m.len >= (uint16_t)(2 + n)) ? &m.payload[2] : nullptr;
      if (proto == 2 && d && n >= 1) {
        bool internal = isModuleCrossfire(INTERNAL_MODULE);
        bool crsf = internal || isModuleCrossfire(EXTERNAL_MODULE);
        if (crsf && outputTelemetryBuffer.isAvailable() && (unsigned)n + 4 <= TELEMETRY_OUTPUT_BUFFER_SIZE) {   // ue3x-sec (S-29): address, length, command and up to 2 CRC bytes go in too
          uint8_t command = d[0];
          uint8_t length  = (uint8_t)(n - 1);   // payload bytes after the command
          outputTelemetryBuffer.pushByte(MODULE_ADDRESS);
          outputTelemetryBuffer.pushByte((uint8_t)((command == COMMAND_ID ? 3 : 2) + length));
          outputTelemetryBuffer.pushByte(command);
          for (uint8_t i = 0; i < length; i++) outputTelemetryBuffer.pushByte(d[1 + i]);
          if (command == COMMAND_ID) {
            outputTelemetryBuffer.pushByte(crc8_BA(outputTelemetryBuffer.data + 2, 1 + length));
            outputTelemetryBuffer.pushByte(crc8(outputTelemetryBuffer.data + 2, 2 + length));
          } else {
            outputTelemetryBuffer.pushByte(crc8(outputTelemetryBuffer.data + 2, 1 + length));
          }
          outputTelemetryBuffer.setDestination(internal ? 0 : TELEMETRY_ENDPOINT_SPORT);
          ok = 1;
        }
      }
    }
    uint8_t a[2] = { m.seq, ok };
    emitMsg(MSG_ACK, a, 2);
  }
  else if (m.type == MSG_GET_PAGES) {
    // Top-level pages: {u8 count, [u16 id, u8 icon, str title]} (docs/10,11).
    struct Pg { uint16_t id; uint8_t icon; const char* title; };
    static const Pg PAGES[] = {
      { PAGE_MODEL_SETUP, IC_SETUP,       "Model" },
      { PAGE_INPUTS,      IC_INPUTS,      "Inputs" },
      { PAGE_MIXES,       IC_MIXER,       "Mixes" },
      { PAGE_OUTPUTS,     IC_OUTPUTS,     "Outputs" },
      { PAGE_CURVES,      IC_CURVES,      "Curves" },
      { PAGE_LS,          IC_LS,          "Logic" },
      { PAGE_SF,          IC_SF,          "Funcs" },
      { PAGE_GVARS,       IC_GVARS,       "GVars" },
      { PAGE_FMODES,      IC_FLIGHTMODES, "Modes" },
      { PAGE_TELEM,       IC_TELEM,       "Telem" },
    };
    uint8_t p[256]; size_t o = 0;
    p[o++] = (uint8_t)(sizeof(PAGES)/sizeof(PAGES[0]));
    for (const Pg& pg : PAGES) { p[o++]=pg.id&0xFF; p[o++]=pg.id>>8; p[o++]=pg.icon; putStr(p, o, pg.title); }
    n = encodeFrame(MSG_CONFIG_PAGES, s_seq++, p, (uint16_t)o, f, sizeof(f)); emitBytes(f, n);
  }
  else if (m.type == MSG_GET_HW) {
    // s56 (ADR-0059): the radio's own hardware list, so the app names and offers exactly what this radio has (the QX7 has
    // SA-SD, SF, SH; SF and SH have two positions; a pot may be a 6-position switch) instead of guessing "S" + letter by index.
    // Switch names honour the pilot's custom names (getSwitchName), types the radio's switch settings (g_model.getSwitchType,
    // which also covers customisable function switches); analog labels come from getAnalogLabel (custom or default).
    static uint8_t p[400]; uint16_t o = 0;
    p[o++] = m.seq;
    p[o++] = (uint8_t)(SWSRC_FIRST_MULTIPOS_SWITCH & 0xFF); p[o++] = (uint8_t)((SWSRC_FIRST_MULTIPOS_SWITCH >> 8) & 0xFF);
    uint16_t at = o++; uint8_t cnt = 0;
    uint8_t nsw = switchGetMaxAllSwitches(); if (nsw > MAX_SWITCHES) nsw = MAX_SWITCHES;
    for (uint8_t i = 0; i < nsw; ++i) {
      uint8_t t = (uint8_t)g_model.getSwitchType(i);
      if (t == SWITCH_NONE) continue;
      char nm[16]; getSwitchName(nm, i); uint8_t nl = 0; while (nl < 8 && nm[nl]) nl++;
      if ((size_t)o + 3 + nl + 2 > sizeof(p)) break;
      p[o++] = i; p[o++] = t; p[o++] = nl; memcpy(p + o, nm, nl); o += nl; cnt++;
    }
    p[at] = cnt;
    at = o++; cnt = 0;
    uint8_t nmain = adcGetMaxInputs(ADC_INPUT_MAIN); if (nmain > MAX_STICKS) nmain = MAX_STICKS;
    uint8_t nflex = adcGetMaxInputs(ADC_INPUT_FLEX); if (nflex > MAX_POTS) nflex = MAX_POTS;
    for (uint8_t k = 0; k < 2; ++k) for (uint8_t i = 0; i < (k ? nflex : nmain); ++i) {
      uint8_t t = k ? (uint8_t)getPotType(i) : 0xFF;
      if (k && t == FLEX_NONE) continue;
      const char* lb = getAnalogLabel(k ? ADC_INPUT_FLEX : ADC_INPUT_MAIN, i);
      uint8_t nl = 0; while (lb && nl < 8 && lb[nl]) nl++;
      if ((size_t)o + 4 + nl > sizeof(p)) break;
      p[o++] = k; p[o++] = i; p[o++] = t; p[o++] = nl; if (nl) memcpy(p + o, lb, nl); o += nl; cnt++;
    }
    p[at] = cnt;
    emitMsg(MSG_HW, p, o);
  }
  else if (m.type == MSG_GET_CAPS) {
    // Value-space anchors (docs/12). The APP names sources/switches/curves from
    // these — no strings on the wire, so a future stringless MCU works unchanged.
    static const struct { uint8_t key; int16_t val; } CAPS_TAB[] = {
      { CAP_SRC_NONE, UE3X_WSRC_NONE },   // ue3x-arena
      { CAP_SRC_INPUT, UE3X_WSRC_FIRST_INPUT }, { CAP_N_INPUT, MAX_INPUTS },   // ue3x-arena
      { CAP_SRC_STICK, UE3X_WSRC_FIRST_STICK }, { CAP_N_STICK, MAX_STICKS },   // ue3x-arena
      { CAP_SRC_POT, UE3X_WSRC_FIRST_POT },     { CAP_N_POT, MAX_POTS },   // ue3x-arena
      { CAP_SRC_MAX, UE3X_WSRC_MAX },   // ue3x-arena
      { CAP_SRC_TRIM, UE3X_WSRC_FIRST_TRIM },   { CAP_N_TRIM, MAX_TRIMS },   // ue3x-arena
      { CAP_SRC_SW, UE3X_WSRC_FIRST_SWITCH },   { CAP_N_SW, MAX_SWITCHES },   // ue3x-arena
      { CAP_SRC_LS, UE3X_WSRC_FIRST_LOGICAL_SWITCH }, { CAP_N_LS, MAX_LOGICAL_SWITCHES },   // ue3x-arena
      { CAP_SRC_CH, UE3X_WSRC_FIRST_CH },       { CAP_N_CH, MAX_OUTPUT_CHANNELS },   // ue3x-arena
      { CAP_SRC_GV, UE3X_WSRC_FIRST_GVAR },     { CAP_N_GV, MAX_GVARS },   // ue3x-arena
      { CAP_SRC_TELE, UE3X_WSRC_FIRST_TELEM },  { CAP_N_TELE, MAX_TELEMETRY_SENSORS },   // ue3x-arena
      { CAP_SRC_LAST, UE3X_WSRC_LAST },   // ue3x-arena
      { CAP_SW_SW, SWSRC_FIRST_SWITCH },     { CAP_SW_TRIM, SWSRC_FIRST_TRIM },
      { CAP_SW_LS, SWSRC_FIRST_LOGICAL_SWITCH }, { CAP_SW_ON, SWSRC_ON },
      { CAP_SW_LAST, SWSRC_LAST },
      { CAP_N_CURVE, MAX_CURVES },
    };
    uint8_t p[160]; size_t o = 1;
    uint8_t cnt = (uint8_t)(sizeof(CAPS_TAB)/sizeof(CAPS_TAB[0]));
    for (uint8_t i = 0; i < cnt; ++i) {
      // s68 (ADR-0066): the trims this radio has (4 on Pocket/Zorro/QX7, 6 on TX16S), as EdgeTX's menus count them, not
      // the MAX_TRIMS array size. The app sizes the FM trims, Input > Trim, the trim sources and the trim switches
      // (CAP_SW_TRIM + 2 per trim, as isSwitchTrimAvailable) from it. The value-space bases above stay MAX_TRIMS-based.
      int16_t v = CAPS_TAB[i].key == CAP_N_TRIM ? (int16_t)keysGetMaxTrims() : CAPS_TAB[i].val;
      p[o++] = CAPS_TAB[i].key;
      p[o++] = (uint8_t)(v & 0xFF);
      p[o++] = (uint8_t)((v >> 8) & 0xFF);
    }
    // Dynamic cap: passthrough protocol on the active module (docs/32) — runtime, so appended here.
    { int16_t tpv = (int16_t)telemProto(); p[o++]=CAP_TELEM_PROTO; p[o++]=(uint8_t)(tpv&0xFF); p[o++]=(uint8_t)((tpv>>8)&0xFF); cnt++; }
    p[0] = cnt;
    n = encodeFrame(MSG_CAPS, s_seq++, p, (uint16_t)o, f, sizeof(f)); emitBytes(f, n);
  }
  else if (m.type == MSG_GET_RADIO_INFO) {
    // ADR-0033 (s30): who this radio is + which Special Functions THIS build offers. uid = the STM32 96-bit
    // factory unique ID (the app hashes it into a per-radio id; it never leaves the phone raw). The SF list is
    // EdgeTX's own YAML name table filtered by isAssignableFunctionAvailable(), so the app's picker matches the
    // radio's menu exactly (HAPTIC/LUA/RGB_LED/... are build options) with no #if drift on the phone.
    static uint8_t rp[2 + 12 + 1 + 40 * 24 + 1 + 7 * 33];
    size_t o = 0;
    rp[o++] = 2;    // ver (2 = + firmware identity tail, s38)
    rp[o++] = 12;   // uidLen
    for (uint8_t w = 0; w < 3; ++w)
      for (uint8_t b = 0; b < 4; ++b)   // ue3x-sec (S-28): zeros until the peer is attached (the field keeps its place)
        rp[o++] = ue3xsec::uidMayLeave(s_link.companionInputAllowed()) ? (uint8_t)(cpu_uid[w] >> (8 * b)) : 0;   // ue3x-sec
    size_t cntAt = o++; uint8_t cnt = 0;
    for (uint8_t i = 0; enum_Functions[i].str && cnt < 40; ++i) {
      if (!isAssignableFunctionAvailable(enum_Functions[i].id, true)) continue;
      size_t nl = strlen(enum_Functions[i].str);
      if (nl > 22) continue;
      rp[o++] = (uint8_t)enum_Functions[i].id; rp[o++] = (uint8_t)nl;
      memcpy(rp + o, enum_Functions[i].str, nl); o += nl; cnt++;
    }
    rp[cntAt] = cnt;
    // v2 tail (s38, owner 2026-10-23): the SAME identity the radio's Version page shows, so the app can display and
    // log exactly what is flashed. {u8 n, [u8 len, chars]} in order: FW name, UltraEdge version (+ variant),
    // UltraEdge git, UltraEdge build date+time, EdgeTX version, EdgeTX git. Older apps stop reading after the SF list.
    {
      static const char* const fwInfo[] = {
        "ultraedge-" FLAVOUR, UE_FW_VERSION UE_STAMP_VARIANT, UE_GIT, UE_BUILD_DATE " " UE_BUILD_TIME, VERSION, GIT_STR };
      // 7th (R4, LIFECYCLE-REVIEW-2026-12-10): the last watchdog reset, for the app's Diag: "" when this boot follows
      // none, else "reset <stage number> <stage name> x<resets in boot>". Apps before 1.8.2 read the first six only.
      char resetInfo[33] = "";
#if defined(UE_HAS_CORE_LIFECYCLE)
      uint8_t rs = ueLastResetStage();
      if (rs != lifecycle::STAGE_NONE)
        snprintf(resetInfo, sizeof(resetInfo), "reset %u %s x%u", (unsigned)rs, lifecycle::stageName(rs),
                 (unsigned)ueBootResetCount());
#endif
      rp[o++] = (uint8_t)(sizeof(fwInfo) / sizeof(fwInfo[0]) + 1);
      for (const char* f : fwInfo) {
        size_t fl = strlen(f); if (fl > 32) fl = 32;
        rp[o++] = (uint8_t)fl; memcpy(rp + o, f, fl); o += fl;
      }
      size_t rl = strlen(resetInfo);
      rp[o++] = (uint8_t)rl; memcpy(rp + o, resetInfo, rl); o += rl;
    }
    emitMsg(MSG_RADIO_INFO, rp, (uint16_t)o);
  }
  else if (m.type == MSG_GET_TELECAT) {
    // Telemetry sensor catalog (docs/15): {u8 count, [u16 id, u8 unit, u8 prec, str name]}.
    // The APP formats values + owns the unit->string table (no unit strings on the wire).
    // V2 (CAP_TELEM_TYPED): insert value_kind after id so the app knows each sensor's shape.
    bool typed = peerHasTypedTelem();
    uint8_t p[256]; size_t o = 1; uint8_t cnt = 0;
    for (uint8_t i = 0; i < MAX_TELEMETRY_SENSORS; ++i) {
      TelemetrySensor& s = g_model.telemetrySensors[i];
      if (!s.isAvailable()) continue;
      if (o + 6 + TELEM_LABEL_LEN > sizeof(p)) break;
      p[o++] = i & 0xFF; p[o++] = i >> 8;
      if (typed) p[o++] = ueValueKind((uint8_t)s.unit);
      p[o++] = (uint8_t)s.unit; p[o++] = (uint8_t)s.prec;
      char tmp[TELEM_LABEL_LEN+1]; size_t ln = strTrim(s.label, TELEM_LABEL_LEN, tmp);
      p[o++] = (uint8_t)ln; for (size_t k = 0; k < ln; ++k) p[o++] = (uint8_t)tmp[k];
      cnt++;
    }
    p[0] = cnt;
    n = encodeFrame(MSG_TELECAT, s_seq++, p, (uint16_t)o, f, sizeof(f)); emitBytes(f, n);
  }
  else if (m.type == MSG_TELE_DISCOVER) {
    // Bug-1: the app's "Discover" now drives EdgeTX's OWN sensor discovery — the same
    // `allowNewSensors` flag the radio's Telemetry menu toggles. While ON, incoming sensors are
    // registered into g_model.telemetrySensors and persisted (storageDirty) by EdgeTX's own add
    // path, instead of the app merely re-reading the live catalog. {u8 on}. ATTACHED-gated.
    if (s_link.companionInputAllowed() && m.len >= 1) allowNewSensors = (m.payload[0] != 0);
  }
  else if (m.type == MSG_MODEL_PULL) {
    // V2 (docs/protocol §8): stream the active model YAML to the app as the source of truth.
    ueStartModelPull(m.len >= 1 ? m.payload[0] : 0);
  }
  else if (m.type == MSG_SD_LIST) {
    // FL-1 (s12): list an SD directory (e.g. /LOGS) → {u8 count, [u32 size, u8 nameLen, name]}.
    // Files only (dirs skipped), capped to what fits one frame — plenty for a flight-log session.
    char path[80]; uint8_t pl = m.len ? m.payload[0] : 0;
    if (pl == 0 || (uint32_t)(1 + pl) > m.len || pl >= sizeof(path)) pl = 0;
    for (uint8_t i = 0; i < pl; ++i) path[i] = (char)m.payload[1 + i];
    path[pl] = 0;
    if (pl && !ueSdReadable(path)) pl = 0;   // ue3x-sec (S-08)
    uint8_t p[240]; size_t o = 1; uint8_t cnt = 0;
    DIR dir; FILINFO fno;
    if (pl && f_opendir(&dir, path) == FR_OK) {
      // BUG-007: bound TOTAL iterations, not just the file count. The AM_DIR `continue` below skips
      // cnt++, so a directory with many sub-entries (or a corrupt entry f_readdir keeps returning) made
      // the loop never terminate on /MODELS → the SD_LIST reply never went out (hung 2.5 min on-device;
      // /LOGS has no such entries, so it always answered). `guard` caps it regardless.
      uint16_t guard = 0;
      while (cnt < 60 && ++guard <= 400 && f_readdir(&dir, &fno) == FR_OK && fno.fname[0]) {
        if (fno.fattrib & AM_DIR) continue;
        uint8_t nl = 0; while (nl < 48 && fno.fname[nl]) nl++;
        if (o + 4 + 1 + nl > sizeof(p)) break;
        uint32_t sz = (uint32_t)fno.fsize;
        p[o++] = sz & 0xFF; p[o++] = (sz>>8)&0xFF; p[o++] = (sz>>16)&0xFF; p[o++] = (sz>>24)&0xFF;
        p[o++] = nl; for (uint8_t k = 0; k < nl; ++k) p[o++] = (uint8_t)fno.fname[k];
        cnt++;
      }
      f_closedir(&dir);
    }
    p[0] = cnt;
    emitMsg(MSG_SD_LIST_RESP, p, (uint16_t)o);
  }
  else if (m.type == MSG_SD_LIST_NEWEST) {
    // ADR-0031 (s24): the `max` (<= 8) NEWEST files of a directory strictly older than the cursor (beforeTs,
    // beforeName), newest first — so a /LOGS with hundreds of logs pages in 8s, newest flights first. One pass over
    // the directory keeping a small sorted top-N; ts = FAT fdate<<16 | ftime (name breaks ties). Files only.
    static struct { uint32_t ts, size; uint8_t nl; char name[48]; } top[8];
    static uint8_t rp[2 + 8 * (4 + 4 + 1 + 48)];
    char path[80], before[48]; uint8_t o = 0;
    uint8_t pl = m.len ? m.payload[o++] : 0;
    if (pl >= sizeof(path) || (uint32_t)(1 + pl + 6) > m.len) pl = 0;
    for (uint8_t i = 0; i < pl; ++i) path[i] = (char)m.payload[o++];
    path[pl] = 0;
    uint8_t mx = pl ? m.payload[o++] : 0; if (mx > 8) mx = 8;
    if (pl && !ueSdReadable(path)) mx = 0;   // ue3x-sec (S-08)
    uint32_t bts = pl ? (uint32_t)m.payload[o] | ((uint32_t)m.payload[o+1]<<8) | ((uint32_t)m.payload[o+2]<<16) | ((uint32_t)m.payload[o+3]<<24) : 0;
    o += 4;
    uint8_t bnl = (pl && o < m.len) ? m.payload[o++] : 0; if (bnl >= sizeof(before) || (uint32_t)(o + bnl) > m.len) bnl = 0;
    for (uint8_t i = 0; i < bnl; ++i) before[i] = (char)m.payload[o + i];
    before[bnl] = 0;
    uint8_t n = 0; bool more = false;
    DIR dir; FILINFO fno;
    if (pl && mx && f_opendir(&dir, path) == FR_OK) {
      uint16_t guard = 0;
      while (++guard <= 2000 && f_readdir(&dir, &fno) == FR_OK && fno.fname[0]) {
        if (fno.fattrib & AM_DIR) continue;
        uint32_t ts = ((uint32_t)fno.fdate << 16) | fno.ftime;
        uint8_t nl = 0; while (nl < 47 && fno.fname[nl]) nl++;
        // strictly older than the cursor: (ts, name) < (bts, before); an empty `before` means "no cursor name"
        if (ts > bts || (ts == bts && (bnl == 0 || strncmp(fno.fname, before, 48) >= 0))) continue;
        // insert into the newest-first top list (descending (ts, name))
        uint8_t k = n;
        while (k > 0 && (top[k-1].ts < ts || (top[k-1].ts == ts && strncmp(top[k-1].name, fno.fname, 48) < 0))) k--;
        if (k >= mx) { more = true; continue; }
        if (n == mx) more = true; else n++;
        for (uint8_t j = n - 1; j > k; --j) top[j] = top[j-1];
        top[k].ts = ts; top[k].size = (uint32_t)fno.fsize; top[k].nl = nl;
        memcpy(top[k].name, fno.fname, nl); top[k].name[nl] = 0;
      }
      f_closedir(&dir);
    }
    uint16_t r = 0; rp[r++] = n; rp[r++] = more ? 1 : 0;
    for (uint8_t i = 0; i < n; ++i) {
      uint32_t v = top[i].size; rp[r++] = v; rp[r++] = v >> 8; rp[r++] = v >> 16; rp[r++] = v >> 24;
      v = top[i].ts;            rp[r++] = v; rp[r++] = v >> 8; rp[r++] = v >> 16; rp[r++] = v >> 24;
      rp[r++] = top[i].nl; memcpy(rp + r, top[i].name, top[i].nl); r += top[i].nl;
    }
    emitMsg(MSG_SD_LIST_NEWEST_RESP, rp, r);   // any length since s23
  }
  else if (m.type == MSG_SD_PULL) {
    // FL-1 (s12): {u8 pathLen, path} → stream that SD file via BULK (kind=BULK_LOG). Read-only.
    char path[80]; uint8_t pl = m.len ? m.payload[0] : 0;
    if (pl == 0 || (uint32_t)(1 + pl) > m.len || pl >= sizeof(path)) return;
    for (uint8_t i = 0; i < pl; ++i) path[i] = (char)m.payload[1 + i];
    path[pl] = 0;
    if (!ueSdReadable(path)) {   // ue3x-sec (S-08): answered like a file that cannot be opened
      uint8_t ab[3] = { (uint8_t)(s_bulkXferId & 0xFF), (uint8_t)(s_bulkXferId >> 8), 1 };   // ue3x-sec
      emitMsg(MSG_BULK_ABORT, ab, sizeof(ab)); return;   // ue3x-sec
    }   // ue3x-sec
    const char* base = path; for (const char* q = path; *q; ++q) if (*q == '/') base = q + 1;
    // s77 (ADR-0069): an optional {u32 offset, u32 len} after the path pulls only that range (len 0 = to the end)
    if (m.len >= (uint32_t)(1 + pl + 8)) {
      const uint8_t* r = m.payload + 1 + pl;
      uint32_t off = (uint32_t)r[0] | ((uint32_t)r[1] << 8) | ((uint32_t)r[2] << 16) | ((uint32_t)r[3] << 24);
      uint32_t len = (uint32_t)r[4] | ((uint32_t)r[5] << 8) | ((uint32_t)r[6] << 16) | ((uint32_t)r[7] << 24);
      ueStartFilePull(path, base, BULK_LOG, true, off, len);
    } else ueStartFilePull(path, base, BULK_LOG);
  }
  else if (m.type == MSG_SD_DIR) {
    // s54 (ADR-0059): one page of a folder, folders AND files, in the folder's own order, from entry [start] on; names that
    // start with '.' (our temp files, "." and "..") are skipped. Fits 240 B, so it goes out on every radio's USB buffer.
    // reply: {u8 reqSeq, u8 count, u8 flags, u16 next, [entries]} — reqSeq lets the app drop a page it no longer wants
    static uint8_t p[240]; uint16_t o = 5; uint8_t cnt = 0, flags = 0; uint16_t idx = 0, start = 0;
    char path[80]; int pl = ueReadPath(m, 0, path, sizeof(path));
    if (pl > 0 && !ueSdReadable(path)) pl = -1;   // ue3x-sec (S-08): "no such folder"
    if (pl > 0 && (uint32_t)(1 + pl + 2) <= m.len) start = (uint16_t)(m.payload[1 + pl] | (m.payload[2 + pl] << 8));
    DIR dir; FILINFO fno;
    if (pl > 0 && f_opendir(&dir, path) == FR_OK) {
      uint16_t guard = 0;
      while (++guard <= 2000 && f_readdir(&dir, &fno) == FR_OK && fno.fname[0]) {
        if (fno.fname[0] == '.') continue;
        if (idx < start) { idx++; continue; }
        uint8_t nl = 0; while (nl < 48 && fno.fname[nl]) nl++;
        if ((size_t)o + 6 + nl > sizeof(p)) { flags |= 1; break; }
        uint32_t sz = (uint32_t)fno.fsize;
        // attr b0 folder, b1 name cut at 48 characters (the app can't name that entry: it shows it but offers no action)
        p[o++] = (uint8_t)(((fno.fattrib & AM_DIR) ? 1 : 0) | (fno.fname[nl] ? 2 : 0));
        p[o++] = sz & 0xFF; p[o++] = (sz >> 8) & 0xFF; p[o++] = (sz >> 16) & 0xFF; p[o++] = (sz >> 24) & 0xFF;
        p[o++] = nl; memcpy(p + o, fno.fname, nl); o += nl;
        cnt++; idx++;
      }
      if (guard > 2000) flags |= 1;
      f_closedir(&dir);
    } else flags |= 2;
    p[0] = m.seq; p[1] = cnt; p[2] = flags; p[3] = idx & 0xFF; p[4] = idx >> 8;
    emitMsg(MSG_SD_DIR_RESP, p, o);
  }
  else if (m.type == MSG_SD_DELETE || m.type == MSG_SD_MKDIR) {
    // s54 (ADR-0059): {u8 pathLen, path}. Delete removes a file or an empty folder; mkdir makes one folder.
    uint8_t reason = 0; char path[80];
    if (!s_link.companionInputAllowed()) reason = NACK_NOT_ATTACHED;
    else if (ueReadPath(m, 0, path, sizeof(path)) < 0) reason = NACK_BAD_LENGTH;
    else if (!ueSdWritable(path)) reason = NACK_SD_PATH;
    else if (ue3xsec::isScriptPath(path) && ueModelMayBeLive()) reason = NACK_UNSAFE;   // ue3x-sec (S-14)
    else {
      FRESULT r = (m.type == MSG_SD_DELETE) ? f_unlink(path) : f_mkdir(path);
      if (r == FR_NO_FILE || r == FR_NO_PATH) reason = NACK_NOT_FOUND;
      else if (r == FR_DENIED && m.type == MSG_SD_DELETE) reason = NACK_SD_NOT_EMPTY;
      else if (r == FR_EXIST) reason = ueIsDir(path) ? 0 : NACK_SD_PATH;   // mkdir: a folder already there is fine, a file isn't
      else if (r != FR_OK) reason = NACK_PUSH_IO;
    }
    if (reason == 0) { uint8_t a[1] = { m.seq }; emitMsg(MSG_ACK, a, 1); }
    else { uint8_t nk[2] = { m.seq, reason }; emitMsg(MSG_NACK, nk, 2); }
  }
  else if (m.type == MSG_MODEL_PUSH_BEGIN) { ueModelPushBegin(m); }   // Phase 3: whole-file write-back
  else if (m.type == MSG_MODEL_PUSH_DATA)  { ueModelPushData(m); }
  else if (m.type == MSG_MODEL_PUSH_END)   { ueModelPushEnd(m); }
  else if (m.type == MSG_MODEL_COPY || m.type == MSG_MODEL_DELETE || m.type == MSG_MODEL_SELECT) {
    // Set 6 model radio-ops (ADR-0025). ATTACHED-gated. Copy/delete change the store; SELECT switches the
    // active model (flight-adjacent) behind the native safety-gate (throttle must be idle → else NACK_UNSAFE).
    uint8_t reason;
    char nm[LEN_MODEL_FILENAME + 1];
    if (!s_link.companionInputAllowed()) reason = NACK_NOT_ATTACHED;
    else if (!ueReadModelName(m, nm, sizeof(nm))) reason = NACK_BAD_LENGTH;
    else if (m.type == MSG_MODEL_COPY)   reason = ueModelCopy(nm);
    else if (m.type == MSG_MODEL_DELETE) reason = ueModelDelete(nm);
    else                                 reason = ueModelSelect(nm);
    if (reason == 0) { uint8_t a[1] = { m.seq }; emitMsg(MSG_ACK, a, 1); }
    else { uint8_t nk[2] = { m.seq, reason }; emitMsg(MSG_NACK, nk, 2); }
  }
  else if (m.type == MSG_ALERT_ACK) {   // ue3x-alerts (E6): the acknowledge of one alert, by id and generation
    // Owner decision Q1 (2026-11-23): any attached peer may acknowledge any acknowledgeable alert, RF-holding checks
    // included; a throttle or switch check only with the confirm bit (hold-to-confirm in the app), and the radio
    // beeps when a check is passed from here (alertAck). Pairing (S-01) plugs into ueAlertRemotePolicy.   // ue3x-alerts
    uint8_t reason;   // ue3x-alerts
    ue3xalerts::Ack a;   // ue3x-alerts
    if (!s_link.companionInputAllowed()) reason = NACK_NOT_ATTACHED;   // ue3x-alerts
    else if (!ue3xalerts::decodeAck(m.payload, m.len, a)) reason = NACK_BAD_LENGTH;   // ue3x-alerts
    else reason = ue3xalerts::nackReason(alertAck(a.id, a.gen, ALERT_ACK_REMOTE, a.confirmed));   // ue3x-alerts
    if (reason == 0) { uint8_t ak[1] = { m.seq }; emitMsg(MSG_ACK, ak, 1); }   // ue3x-alerts
    else { uint8_t nk[2] = { m.seq, reason }; emitMsg(MSG_NACK, nk, 2); }   // ue3x-alerts
  }
  else if (m.type == MSG_MODEL_NEW || m.type == MSG_GF_SET || m.type == MSG_SF_SET) {   // s36 (ADR-0038), s55
    uint8_t reason;
    if (!s_link.companionInputAllowed()) reason = NACK_NOT_ATTACHED;
    else if (m.type == MSG_MODEL_NEW) reason = ueModelNew();
    else if (m.len < 5) reason = NACK_BAD_LENGTH;
    else reason = (m.type == MSG_SF_SET ? ueSfApply : ueGfApply)(m.payload[0], (int16_t)(m.payload[1] | (m.payload[2] << 8)), (int16_t)(m.payload[3] | (m.payload[4] << 8)),
                            m.payload + 5, (uint16_t)(m.len - 5));
    if (reason == 0) { uint8_t a[1] = { m.seq }; emitMsg(MSG_ACK, a, 1); }
    else { uint8_t nk[2] = { m.seq, reason }; emitMsg(MSG_NACK, nk, 2); }
  }
  else if (m.type == MSG_DESCRIBE_PAGE) {
    // Set up a PACED snapshot job (docs/09,10): visible rows (FIELD_DESC + value,
    // or LINK), then PAGE_DESC_END. Emitted from the tick loop, gated by
    // UE_TXFREE(), so the burst can never overrun the CDC TX ring.
    uint16_t page = (m.len >= 2) ? (uint16_t)(m.payload[0] | (m.payload[1] << 8)) : PAGE_MODEL_SETUP;
    s_descPage   = page;
    s_descRow    = 0;
    s_descPhase  = 0;
    s_descEnded  = false;
    s_descLen    = 0;          // drop any half-built frame from a prior page
    s_descActive = true;
  }
}

// s50 (ADR-0053): announce every change of the active model file — the radio's own model menu, a Lua script, the app's
// SELECT/NEW — so the app never shows a model the radio isn't flying (field report 2026-10-31). Compared once per tick
// (a few bytes, no SD); the baseline is taken on the first ATTACHED tick, since the app reads the model on attach.
static char s_ueModelSeen[32];
static bool s_ueModelSeenValid = false;
static void ueActiveModelFile(char* buf, size_t sz) {
#if defined(STORAGE_MODELSLIST)
  strncpy(buf, g_eeGeneral.currModelFilename, sz - 1); buf[sz - 1] = 0;
#else
  getModelNumberStr(g_eeGeneral.currModel, buf);
  strncat(buf, MODEL_FILENAME_SUFFIX, sz - strlen(buf) - 1);
#endif
}
static void ueModelChangeTick() {
  if (!s_link.companionInputAllowed()) { s_ueModelSeenValid = false; return; }   // re-baselined on every (re)attach
  char cur[sizeof(s_ueModelSeen)]; ueActiveModelFile(cur, sizeof(cur));
  if (s_ueModelSeenValid && !strcmp(cur, s_ueModelSeen)) return;
  bool announce = s_ueModelSeenValid;
  strcpy(s_ueModelSeen, cur); s_ueModelSeenValid = true;
  if (!announce || !cur[0]) return;
  uint8_t p[1 + sizeof(s_ueModelSeen)]; uint8_t l = (uint8_t)strlen(cur);
  p[0] = l; memcpy(p + 1, cur, l);
  emitMsg(MSG_MODEL_CHANGED, p, (uint16_t)(1 + l));
}

// ue3x-alerts (ALERT-STATES.md §3.4): the alert table (radio/src/alerts.h) to a peer that advertised CAP_ALERTS, as
// state: on every (re)attach, on every change, and again every second while it is not empty or for 2 s after a
// change (a frame is dropped whole when the TX ring is full). Read in the menus task, which owns the table.   // ue3x-alerts
static bool     s_alertsSentValid = false;   // ue3x-alerts: a table went out since this attach
static uint16_t s_alertsSentSeq = 0;         // ue3x-alerts
static uint32_t s_alertsSentMs = 0;          // ue3x-alerts
static uint32_t s_alertsChangedMs = 0;       // ue3x-alerts
static bool ueAlertRemotePolicy(const AlertEntry& e) { return ue3xalerts::remoteAckAllowed(e, false); }   // ue3x-alerts: S-01 not built
static void ueAlertsTick() {   // ue3x-alerts
  if (!s_link.companionInputAllowed() || !(s_peerCaps & CAP_ALERTS)) { s_alertsSentValid = false; return; }   // ue3x-alerts
  const AlertTable& t = alertsTable();   // ue3x-alerts
  bool changed = s_alertsSentValid && t.seq != s_alertsSentSeq;   // ue3x-alerts
  if (changed) s_alertsChangedMs = s_nowMs;   // ue3x-alerts
  if (!ue3xalerts::due(!s_alertsSentValid, changed, t.count, s_nowMs - s_alertsSentMs, s_nowMs - s_alertsChangedMs)) return;   // ue3x-alerts
  uint8_t p[ue3xalerts::MAX_BYTES];   // ue3x-alerts
  size_t n = ue3xalerts::encode(t, p, sizeof(p));   // ue3x-alerts
  if (!n) return;   // ue3x-alerts
  emitMsg(MSG_ALERTS, p, (uint16_t)n);   // ue3x-alerts
  if (!s_alertsSentValid) s_alertsChangedMs = s_nowMs;   // ue3x-alerts: an attach counts as a change (sent twice)
  s_alertsSentValid = true; s_alertsSentSeq = t.seq; s_alertsSentMs = s_nowMs;   // ue3x-alerts
}   // ue3x-alerts

// R1/F6 (LIFECYCLE-REVIEW-2026-12-10): everything a companion session holds, cleared the same way whichever way the
// session ends (USB unplug, AUX/USB switch, route change, the link layer stopping). Every stream subscription goes:
// before R1 a link loss kept Channels/Home/Telem subscribed, so a later session streamed them unasked.
static void ueSessionClear()
{
  s_companionActive = false;
  s_inited = false;
  s_descActive = false; s_descLen = 0;   // abandon any in-flight describe job
  s_subChannels.active = false; s_subHome.active = false; s_subTelem.active = false;
  s_subTelemRaw.active = false; telemQueueSet(false);   // releases the telemetry-queue registration (main sync)
  s_subSources.active = false; s_subModState.active = false;
  if (s_pushActive) ueModelPushDiscard();   // temp file dropped; the live model is untouched (atomic push)
  if (s_bulkActive) { f_close(&s_bulkFile); s_bulkActive = false; }   // ue3x-sec (S-20): no file left open
  ueCalAbort();                             // ue3x-sec (S-06)
  s_uxOwner = false;                        // B4b: the radio owns its sounds again
  ueStopAppModActions();                    // s44 (HF-2): no range check (reduced power) or bind left running
  s_link.onTransportDown();
}

#if defined(UE_AUXLINK)
// s52: release whatever the companion was doing on its transport — the same steps as a USB unplug below, without
// touching the USB RX callback (the caller decides that). The app re-identifies on the next HELLO (R-IDFIRST).
static Decoder  s_sniffDec;                 // the transport that does NOT hold the link: watched for a valid frame
static bool     s_sniffWants = false;       // a peer on the other transport is talking (HELLO / heartbeat)
static uint32_t s_viaLastRxMs = 0;          // last byte on the holder's transport (AUX silence = phone gone)
static uint32_t s_viaNotAttachedMs = 0;     // how long the holder has been active but not ATTACHED
static void onSniff(const Message&, void*) { s_sniffWants = true; }
static void ueLinkRelease()
{
  ueSessionClear();
  s_auxTxHead = s_auxTxTail = 0;
  s_rxTail = s_rxHead;                        // stale USB bytes belong to the old session
  s_sniffDec.reset(); s_sniffDec.setCallback(onSniff, nullptr); s_sniffWants = false;
  s_viaNotAttachedMs = 0;
}
static void ueSwitchVia(uint8_t via)
{
  ueLinkRelease();
  s_via = via;
  s_viaLastRxMs = s_nowMs;
  if (via == UE_VIA_AUX && s_auxDrv && s_auxDrv->clearRxBuffer) s_auxDrv->clearRxBuffer(s_auxCtx);
  TRACE("UE link: companion now on %s", via == UE_VIA_AUX ? "AUX" : "USB");
}
// Pulls this tick's bytes: the holder's into the companion decoder, the other transport's into the sniffer.
static void ueAuxDrainRx(bool usbUp)
{
  uint8_t b;
  bool holderRx = false;
  if (s_auxDrv) {
    uint16_t guard = 0;
#if defined(UE_BAY_HD)
    const uint16_t GUARD = 4096;   // s67: a full 4 KB bay window in one drain (the UE-HD receive ring above)
#else
    const uint16_t GUARD = 2048;
#endif
    while (ueDrainMore() && s_auxDrv->getByte(s_auxCtx, &b) > 0) {   // ue3x-sec (S-19): the rest waits in the driver's buffer
      s_auxRxBytes++;
      if (s_via == UE_VIA_AUX) { s_dec.feed(&b, 1); holderRx = true; } else s_sniffDec.feed(&b, 1);
      if (++guard >= GUARD) { s_rxBudgetHits++; break; }   // R2: bounded per tick (a flooding module waits its turn)
    }
  }
  for (uint16_t budget = UE_RX_BUDGET; s_rxTail != s_rxHead && ueDrainMore(); ) {   // ue3x-sec (S-19): the rest waits
    if (!budget--) { s_rxBudgetHits++; break; }   // R2: bounded per tick
    b = s_rx[s_rxTail];
    s_rxTail = (uint16_t)((s_rxTail + 1) % RX_RING);
    if (s_via == UE_VIA_USB && usbUp) { s_dec.feed(&b, 1); holderRx = true; } else s_sniffDec.feed(&b, 1);
  }
  if (holderRx) s_viaLastRxMs = s_nowMs;
}
// Which transport carries the companion this tick. Returns false when neither is available (link released).
// Rules (ADR-0057 Q-LINK "dynamic, USB first"):
//   - nothing active: USB if a host is plugged in serial mode, else AUX; a valid frame on the other one moves it there;
//   - AUX active: a USB host that talks takes over — but never while a model push is open (the op-lock rule);
//     AUX silent for 3 s (phone out of range, ESP off) releases it;
//   - USB active: AUX takes over only once USB has not been ATTACHED for 2 s (a host that went away without unplug).
// ---- s52 R10 (ADR-0057 Q-RF; owner 2026-11-04: "a switch I choose") -------------------------------------------
// While the pilot's switch is ON the wireless link is off: the AUX port's switched power is cut (TX16S PA15/PB0, so a
// C3 powered from the port is fully off) and the C3 is told to stop its radio (LINK_RF frame, every 1 s, for a C3 on
// its own supply). The switch is named in /UE/AUXARM.TXT with model.yml names: "SF2" (SF down), "!SA0", "L5"...;
// re-read every 5 s, so it can be changed on the SD card without a reboot. No file = no switch (link always allowed).
// s69 (ADR-0062 amendment, owner 2026-11-14: "always on at 2dB - no switch" by default, advanced users edit a file): the
// switch and the C3's Bluetooth power live in /UE/WIRELESS.TXT (ue_wireless.h), which the radio writes itself with the
// defaults (arm_switch=none, power_dbm=2) the first time, carrying over an old /UE/AUXARM.TXT switch; re-read every 5 s
// as before. LINK_RF gains a second byte, the power: {u8 on, i8 dBm}. An older C3 reads only the first byte; a newer
// C3 next to an older radio (1 byte) keeps the power in its own NVS.
#include "ue_wireless.h"
static const uint8_t MSG_LINK_RF = 0xE0;   // radio -> C3 only, never forwarded to the phone (provisional, research)
extern SwitchRef ueParseSwitchRef(const char* val, uint8_t len);   // ue3x-arena: the hook gives a SwitchRef on EdgeTX main
static swsrc_t  s_armSw = SWSRC_NONE;
static bool     s_armed = false, s_armRead = false;
static uint32_t s_armReadMs = 0, s_rfSentMs = 0;
static uint8_t  s_rfSeq = 0;
static int8_t   s_rfDbm = uewl::DBM_DEFAULT;   // s69: power_dbm, sent to the C3 in LINK_RF
static uint8_t  s_wlIssues = 0;                // s69: what the last read found wrong (TRACEd when it changes)
static bool     s_wlEnsured = false;           // s69: the file's presence checked this boot
// s69: a model.yml switch name the arm switch can be (EdgeTX's mix/timer switch range); SWSRC_NONE when it isn't.
static swsrc_t ueArmSwitchOf(const char* name, uint8_t len)
{
  if (!len) return SWSRC_NONE;
  swsrc_t sw = ue3xSwToWire(ueParseSwitchRef(name, len));   // ue3x-arena: kept as the 2.12 number, as before
  return (sw >= SWSRC_FIRST_IN_MIXES && sw <= SWSRC_LAST_IN_MIXES) ? sw : SWSRC_NONE;
}
// s69: the first time (SD card mounted, not handed to a computer), write /UE/WIRELESS.TXT with the defaults and a note per
// option, on a radio where it does something (an AUX1 port, or a bay build). Never over an existing file (FA_CREATE_NEW):
// the pilot's edits stay. An old /UE/AUXARM.TXT switch (s52) is carried over; that file is left as it is.
// Menus task only (the companion tick), never the 10 ms timer or an ISR.
static void ueWirelessFileEnsure()
{
  if (s_wlEnsured || !sdMounted() || usbPluggedInStorageMode()) return;
  s_wlEnsured = true;
#if !defined(UE_BAYLINK)
  if (!ueAux1Exists()) return;   // no AUX1 port (the stock QX7): no wireless link, no file
#endif
  FILINFO fi;
  if (f_stat(uewl::FILE_PATH, &fi) == FR_OK) return;
  char old[24]; UINT n = 0; uint8_t l = 0;
  FIL f;
  if (f_open(&f, uewl::OLD_ARM_PATH, FA_OPEN_EXISTING | FA_READ) == FR_OK) {
    if (f_read(&f, old, sizeof(old) - 1, &n) != FR_OK) n = 0;
    f_close(&f);
    while (l < n && (uint8_t)old[l] > ' ') l++;   // s52's reading: the first word
    if (l && ueArmSwitchOf(old, l) == SWSRC_NONE) { TRACE("UE wireless: AUXARM.TXT switch not known, not carried over"); l = 0; }
  }
  old[l] = 0;
  char line[32];
  uint8_t ln = uewl::armLine(old, line, sizeof(line));
  if (!ln) ln = uewl::armLine("", line, sizeof(line));
  f_mkdir("/UE");
  if (f_open(&f, uewl::FILE_PATH, FA_CREATE_NEW | FA_WRITE) != FR_OK) { TRACE("UE wireless: WIRELESS.TXT not written"); return; }
  UINT w = 0, wt = 0;
  f_write(&f, uewl::FILE_HEAD, sizeof(uewl::FILE_HEAD) - 1, &w); wt += w;
  f_write(&f, line, ln, &w); wt += w;
  f_write(&f, uewl::FILE_TAIL, sizeof(uewl::FILE_TAIL) - 1, &w); wt += w;
  f_close(&f);
  TRACE("UE wireless: WIRELESS.TXT written (%u bytes, arm_switch %s)", (unsigned)wt, l ? old : "none");
}
static void ueArmReload()
{
  uewl::Reader r;
  FIL f;
  if (f_open(&f, uewl::FILE_PATH, FA_OPEN_EXISTING | FA_READ) == FR_OK) {
    char buf[64]; UINT n = 0; uint16_t total = 0;
    while (total < uewl::MAX_READ && f_read(&f, buf, sizeof(buf), &n) == FR_OK && n) { r.feed(buf, n); total += n; }
    f_close(&f);
  }
  r.end();   // no file: the defaults (no switch, 2 dBm)
  swsrc_t sw = ueArmSwitchOf(r.s.arm, r.s.armLen);
  uint8_t issues = r.s.issues | ((r.s.armLen && sw == SWSRC_NONE) ? uewl::ISSUE_BAD_ARM : 0);
  if (issues != s_wlIssues) TRACE("UE wireless: WIRELESS.TXT issues 0x%02x (defaults used for those)", (unsigned)issues);
  s_wlIssues = issues;
  if (sw != s_armSw) TRACE("UE link: arm switch %d", (int)sw);
  s_armSw = sw;
  if (r.s.dbm != s_rfDbm) {
    TRACE("UE link: C3 power %d dBm", (int)r.s.dbm);
    s_rfDbm = r.s.dbm;
    s_rfSentMs = s_nowMs - 1000;   // tell the C3 now
  }
}
static void ueAuxPower(bool on)
{
#if defined(UE_BAYLINK)
  if (s_route == UE_ROUTE_BAY) {   // s61: the bay supply is the radio's own switch (only while UE holds the bay)
    if (s_bay) modulePortSetPower(EXTERNAL_MODULE, on ? 1 : 0);
    return;
  }
#endif
  int nr = serialGetModePort(UART_MODE_ULTRAEDGE);
  const etx_serial_port_t* port = nr >= 0 ? serialGetPort((uint8_t)nr) : nullptr;
  if (port && port->set_pwr) port->set_pwr(on && serialGetPower((uint8_t)nr) ? 1 : 0);   // never persisted
}
// Before arbitration: is the pilot's switch on? Returns true while armed (the AUX transport is then unavailable).
static bool ueArmTick()
{
  ueWirelessFileEnsure();   // s69: once per boot
  if (!s_auxDrv) { s_armed = false; return false; }
  if (!s_armRead || (uint32_t)(s_nowMs - s_armReadMs) >= uewl::RELOAD_MS) { ueArmReload(); s_armRead = true; s_armReadMs = s_nowMs; }
  bool armed = s_armSw != SWSRC_NONE && getSwitch(ue3xSwFromWire(s_armSw));   // ue3x-arena
  if (armed != s_armed) {
    s_armed = armed;
    ueAuxPower(!armed);
    s_rfSentMs = s_nowMs - 1000;   // tell the C3 now
    TRACE("UE link: %s", armed ? "armed - wireless off" : "disarmed - wireless on");
  }
  return armed;
}
// After arbitration (which may have emptied the AUX ring): keep the C3's radio state current, then flush.
// s72 (owner D-BAY-5, ADR-0064 "held by USB"): LINK_RF gains a third byte, flags. bit0 = a USB cable holds the
// companion (the app on the cable is attached), so the phone on Bluetooth knows why the radio went quiet: the C3 tells it
// (frame 0xE9 to the phone, wireless/esp32c3-bridge). Sent at once when it changes. Older C3s read only bytes 0-1.
static const uint8_t UE_RF_F_USB_HELD = 0x01;
static uint8_t s_rfFlags = 0;
// R-BL-BONDSAFE (owner 2026-11-26, BAYLINK-PAIR-ANOTHER-CONTRACT.md §1): LINK_RF gains byte 3, the pair request
// (ue_pair_logic.h): 0 = none, 0x40|n open the module's pairing window (phones kept), 0x80|n forget every phone; the
// counter n (1..63) changes on each request and the same byte is sent every second afterwards. The module acts only on
// a nonzero byte that differs from the last one it saw. Older C3s read bytes 0-2 only.
// uePairRequest() is called from the menus/UI task (the ULTRAEDGE screen): it only leaves the action in s_pairPending;
// ueRfKeepalive() (the companion tick) takes it. No SD/USB/port work on the caller's side.
#include "ue_pair_logic.h"
static volatile uint8_t s_pairPending = uepair::ACT_NONE;
static uepair::Request s_pairReq;
extern "C" void uePairRequest(uint8_t action)
{
  if (action == uepair::ACT_OPEN || action == uepair::ACT_FORGET) s_pairPending = action;
}
static void ueRfKeepalive()
{
  uint8_t act = __atomic_exchange_n(&s_pairPending, (uint8_t)uepair::ACT_NONE, __ATOMIC_ACQ_REL);
  if (act != uepair::ACT_NONE) {
    if (s_auxDrv) {
      s_pairReq.request(act);
      s_rfSentMs = s_nowMs - 1000;   // tell the C3 now
      TRACE("UE link: pair request 0x%02x (%s)", (unsigned)s_pairReq.byte, act == uepair::ACT_OPEN ? "open window" : "forget phones");
    } else {
      TRACE("UE link: pair request %u dropped (no module port)", (unsigned)act);
    }
  }
  uint8_t flags = (s_via == UE_VIA_USB && s_companionActive && getSelectedUsbMode() == USB_SERIAL_MODE && usbStarted())
                  ? UE_RF_F_USB_HELD : 0;
  if (flags != s_rfFlags) {
    s_rfFlags = flags;
    s_rfSentMs = s_nowMs - 1000;   // tell the C3 now
    TRACE("UE link: %s", flags ? "USB cable holds the companion (C3 told)" : "USB no longer holds the companion");
  }
  if (s_auxDrv && (uint32_t)(s_nowMs - s_rfSentMs) >= 1000) {
    uint8_t p[4] = { (uint8_t)(s_armed ? 0 : 1), (uint8_t)s_rfDbm, s_rfFlags, s_pairReq.byte }, f[24];   // s69: power; s72: flags; pair request
    size_t n = encodeFrame(MSG_LINK_RF, s_rfSeq++, p, sizeof(p), f, sizeof(f));
    for (size_t i = 0; i < n; ++i) {   // straight into the AUX ring, whichever transport holds the companion
      uint16_t next = (uint16_t)((s_auxTxHead + 1) % AUX_TX_RING);
      if (next == s_auxTxTail) break;
      s_auxTx[s_auxTxHead] = f[i]; s_auxTxHead = next;
    }
    s_rfSentMs = s_nowMs;
  }
  auxFlush();
}
extern "C" bool ueAuxLinkArmed() { return s_armed; }

static bool ueAuxLinkTransport()
{
  ueRouteTick();   // s61/s71: which port is the "AUX" transport this tick (AUX1, the bay, or none)
  bool armed = ueArmTick();
  bool usbUp = getSelectedUsbMode() == USB_SERIAL_MODE && usbStarted();
  // USB Mass Storage hands the SD card to the computer: the companion (SD pulls, model pushes) must not touch it,
  // whichever transport it is on. Stock UltraEdge never runs then (USB serial only); the AUX link must not either.
  bool auxUp = s_auxDrv != nullptr && !usbPluggedInStorageMode() && !armed;
  if (!usbUp && s_cbSet) {   // USB gone: give plain Serial its stock consumer back (docs/29 release path)
    usbSerialSetReceiveDataCb(nullptr, s_prevRxCb);
    s_prevRxCb = nullptr;
    s_cbSet = false;
  }
  if (!usbUp && !auxUp) {
    if (s_inited || s_companionActive) ueLinkRelease();
    s_via = UE_VIA_USB;
    ueRfKeepalive();
    return false;
  }
  static bool sniffInit = false;
  if (!sniffInit) { s_sniffDec.reset(); s_sniffDec.setCallback(onSniff, nullptr); sniffInit = true; }
  if (s_via == UE_VIA_USB && !usbUp) ueSwitchVia(UE_VIA_AUX);
  else if (s_via == UE_VIA_AUX && !auxUp) ueSwitchVia(UE_VIA_USB);
  else if (s_via == UE_VIA_AUX) {
    bool silent = s_companionActive && (uint32_t)(s_nowMs - s_viaLastRxMs) >= 3000;
    if (usbUp && s_sniffWants && !s_pushActive) ueSwitchVia(UE_VIA_USB);
    else if (silent) { ueLinkRelease(); TRACE("UE link: AUX silent 3 s, released"); }
    else if (!s_companionActive && usbUp && (uint32_t)(s_nowMs - s_viaLastRxMs) >= 1000)
      ueSwitchVia(UE_VIA_USB);   // AUX idle for 1 s: listen on USB first again (the grace keeps a starting AUX session)
  } else if (auxUp && s_sniffWants) {   // holder USB, a phone talks on AUX
    if (s_companionActive && s_link.state() != LINK_ATTACHED) s_viaNotAttachedMs += 10; else s_viaNotAttachedMs = 0;
    if (!s_companionActive || (s_viaNotAttachedMs >= 2000 && !s_pushActive)) ueSwitchVia(UE_VIA_AUX);
    else s_sniffWants = false;   // USB host is attached: keep it; look again on the next frame
  }
  if (usbUp && !s_cbSet) {
    void (*cur)(uint8_t*, uint32_t) = usbSerialGetReceiveDataCb();
    if (cur != ultraedgeCompanionRxCb) s_prevRxCb = cur;
    usbSerialSetReceiveDataCb(nullptr, ultraedgeCompanionRxCb);
    s_cbSet = true;
  }
  ueRfKeepalive();
  return true;
}
extern "C" void ueAuxLinkStats(uint32_t* tx, uint32_t* rx, uint8_t* via) { *tx = s_auxTxBytes; *rx = s_auxRxBytes; *via = s_via; }

#if defined(UE_BAYLINK)
// ---- s61 (ADR-0064, prototype): the companion link in the external module bay -----------------------------------
// Owner decisions D-BAY-1..7 (2026-11-11): radio-level route inside s52 (not a model module type), the route in an SD
// file under /UE/, USB takes over (s52's "USB first" arbitration, unchanged), the Connect: line on the companion
// screen, and the link stays up when armed (s52 cuts it only if the pilot names a switch in /UE/AUXARM.TXT).
// The bay is the model's first: UE claims it only while the current model has no external RF module and no bay
// trainer, and hands it back before pulses starts one (ueBayYieldRequest, called from the mixer task). Claim and
// release run in the main task only (RTOS: no port work in the 10 ms timer callback).
#if defined(UE_BAY_HD)
// ---- s62: UE-HD, the radio end (bus master) ------------------------------------------------------------------------
// The bus runs in its own small task ("uehd", 1 ms loop, real clock): the companion tick is a catch-up loop inside the
// 50 ms menus task (main.cpp), which would give one cycle per 50 ms and virtual timeouts. Never in the mixer timer
// callback, no SD/USB work here: the task only moves bytes between two rings and the S.Port UART. One cycle = one
// frame out, the C3's one reply back (or a timeout), then the next frame. The QX7's S.Port UART has no RX DMA and a
// 128-byte FIFO (TELEMETRY_FIFO_SIZE), so our CREDIT caps a C3 reply at 112 payload bytes (117 on the wire).
// Main task <-> uehd task: two single-producer/single-consumer rings (s52 writes s_hdTx and reads s_hdRx); the port,
// start and stop are handed over under s_hdMtx.
#define UE_BAY_ROUTE_NAME "S.Port UE-HD"
static const uint16_t HD_RING = 1024;
// s67 (owner 2026-11-14, "Bigger save blocks over the bay"): the receive ring holds a whole 4 KB app push window, so
// one menus-task drain takes it all. In main SRAM (__DMA = .ram): the Pocket's .bss lives in its 64 KB CCM, nearly full.
static const uint16_t HD_RX_RING = 4096;
static uint8_t  s_hdTx[HD_RING];
static uint8_t  s_hdRx[HD_RX_RING] __DMA;
static volatile uint16_t s_hdTxH = 0, s_hdTxT = 0, s_hdRxH = 0, s_hdRxT = 0;
static mutex_handle_t s_hdMtx;
static task_handle_t s_hdTaskId;
TASK_DEFINE_STACK(s_hdStack, 256);
static bool s_hdTaskMade = false;
static volatile bool s_hdRun = false;
static uehd_ep_t     s_hdEp;
static uehd_parser_t s_hdPar;
static uint8_t  s_hdCyc[160];        // this cycle's reply bytes (a reply is at most 117)
static const uint16_t HD_DRAIN_MAX = 640;   // R2: bytes read per cycle at most (a full Horus 512-byte ring + margin)
static uint32_t s_hdRxFlood = 0;            // R2: cycles that hit HD_DRAIN_MAX (a flooding peer; BAYHD.TXT)
static uint16_t s_hdCycN = 0;
// TX DMA source (the S.Port USART's DMA1 stream), kept until sent. s74 (radio day P-B1, Pocket "Bay: no C3 answer"):
// __DMA puts it in main SRAM. Plain .bss is CCM on an STM32F407 (Pocket, Zorro); DMA1 can't read CCM, so not one
// HELLO reached the wire. The QX7 (STM32F205, no CCM) never showed it.
static uint8_t  s_hdFrame[UEHD_MAX + UEHD_OVERHEAD] __DMA;
static uint32_t s_hdBaud = 460800;
static volatile bool s_hdUp = false, s_hdBadVer = false;
static bool     s_hdWait = false;
static uint32_t s_hdSentMs = 0, s_hdTimeoutMs = 0, s_hdHuntMs = 0;
static uint16_t s_hdMiss = 0;
static uint8_t  s_hdPeerCredit = 0;
static uint32_t s_hdCycles = 0, s_hdMisses = 0, s_hdDowns = 0;
static uint32_t s_hdTxFrames = 0, s_hdRxBytes = 0;
static int8_t   s_hdDirAfterSend = -1;   // s76: TELEMETRY_DIR_GPIO read just after a send (-1: this radio has none)
#if defined(TELEMETRY_DIR_GPIO)
#include "hal/gpio.h"     // s76: gpio_read
#include "stm32_gpio.h"   // s76: GPIO_PIN (TELEMETRY_DIR_GPIO)
#endif   // s74: frames handed to the UART, bytes heard back (any, even junk)
static etx_serial_driver_t s_hdDrv;  // what s52 talks to: byte rings in, frames out
static uint16_t hdUsed(uint16_t h, uint16_t t, uint16_t size = HD_RING) { return (uint16_t)((h + size - t) % size); }
static void hdPut(uint8_t* r, volatile uint16_t* h, uint16_t t, uint8_t b, uint16_t size = HD_RING)
{
  uint16_t n = (uint16_t)((*h + 1) % size);
  if (n != t) { r[*h] = b; __asm__ volatile("" ::: "memory"); *h = n; }   // data before index (SPSC)
}
static void hdSendBuffer(void*, const uint8_t* d, uint32_t n) { for (uint32_t i = 0; i < n; ++i) hdPut(s_hdTx, &s_hdTxH, s_hdTxT, d[i]); }
static void hdSendByte(void*, uint8_t b) { hdPut(s_hdTx, &s_hdTxH, s_hdTxT, b); }
// s52's auxFlush moves up to 384 bytes at a time, only when the previous chunk "went out": here, when it fits.
static bool hdTxCompleted(void*) { return HD_RING - 1 - hdUsed(s_hdTxH, s_hdTxT) >= 384; }
static int hdGetByte(void*, uint8_t* b)
{
  if (s_hdRxT == s_hdRxH) return 0;
  *b = s_hdRx[s_hdRxT]; __asm__ volatile("" ::: "memory"); s_hdRxT = (uint16_t)((s_hdRxT + 1) % HD_RX_RING);
  return 1;
}
static void hdClearRx(void*) { s_hdRxT = s_hdRxH; }
static const etx_serial_driver_t* ueBayLinkDrv() { return &s_hdDrv; }
static void ueHdPump();
// R2 (LIFECYCLE-REVIEW-2026-12-10), priority decision: the uehd task stays at MENUS_TASK_PRIO + 1, below the timer
// service, audio and mixer tasks. UE-HD is half-duplex with reply windows of a few ms (s_hdTimeoutMs): below the
// menus task, a slow UI pass (SD, describe, Lua) would stall the bus for tens of ms and count every cycle as a miss.
// What makes the priority safe is the bound, not the level: one cycle is at most HD_DRAIN_MAX reads from the FIFO,
// one parse of at most 160 bytes and one encode of at most 128, and then the task always sleeps 1 ms. Estimate on
// an STM32F205 at 120 MHz (getByte ~0.2 us, parse/encode ~1 us per byte, not measured on hardware): under a flood
// at most ~0.5 ms of work per 1.5 ms cycle, typically ~0.1 ms, so the menus task keeps at least two thirds of the
// CPU in the worst case. Stopped (ueHdStop: route change, ueStop, armed), the task only sleeps 10 ms at a time.
static void ueHdTask()
{
  for (;;) {
    mutex_lock(&s_hdMtx);
    bool run = s_hdRun;
    if (run) ueHdPump();
    mutex_unlock(&s_hdMtx);
    sleep_ms(run ? 1 : 10);
  }
}
// Main task: after the S.Port port is open (ueBayClaim).
static void ueHdStart()
{
  if (!s_hdTaskMade) {
    mutex_create(&s_hdMtx);
    task_create(&s_hdTaskId, ueHdTask, "uehd", s_hdStack, 256, MENUS_TASK_PRIO + 1);
    s_hdTaskMade = true;
  }
  mutex_lock(&s_hdMtx);
  memset(&s_hdDrv, 0, sizeof(s_hdDrv));
  s_hdDrv.sendBuffer = hdSendBuffer; s_hdDrv.sendByte = hdSendByte; s_hdDrv.txCompleted = hdTxCompleted;
  s_hdDrv.getByte = hdGetByte; s_hdDrv.clearRxBuffer = hdClearRx;
  memset(&s_hdEp, 0, sizeof(s_hdEp));
  uehd_parser_init(&s_hdPar, UEHD_SYNC_C2R);
  s_hdTxH = s_hdTxT = s_hdRxH = s_hdRxT = 0;
  s_hdUp = s_hdWait = s_hdBadVer = false;
  s_hdCycN = 0; s_hdMiss = 0; s_hdPeerCredit = 0;
  s_hdHuntMs = time_get_ms();
  s_hdRun = true;
  mutex_unlock(&s_hdMtx);
}
// Main task: before the port closes (ueBayRelease), or while armed. After it returns the task no longer touches the port.
static void ueHdStop()
{
  if (!s_hdTaskMade) return;
  mutex_lock(&s_hdMtx);
  s_hdRun = false; s_hdUp = false; s_hdWait = false;
  mutex_unlock(&s_hdMtx);
}
// Main task: bus running again after an armed spell (the port stayed open).
static void ueHdResume()
{
  if (!s_hdTaskMade || s_hdRun) return;
  mutex_lock(&s_hdMtx);
  uehd_parser_init(&s_hdPar, UEHD_SYNC_C2R);
  s_hdCycN = 0; s_hdMiss = 0; s_hdHuntMs = time_get_ms();
  s_hdRun = true;
  mutex_unlock(&s_hdMtx);
}
static void hdReply()
{
  const uehd_parser_t& p = s_hdPar;
  s_hdPeerCredit = p.credit;
  if (p.ctrl & UEHD_F_HELLO) {
    if (s_hdUp) return;
    if (p.len >= 1 && p.buf[0] == UEHD_VERSION) {
      uehd_ep_reset(&s_hdEp);
      s_hdUp = true; s_hdBadVer = false;
      TRACE("UE link: bay C3 answers (UE-HD v%d, %lu baud)", UEHD_VERSION, (unsigned long)s_hdBaud);
    } else {
      s_hdBadVer = true;   // "Bay C3: update": never start the link on another version
    }
    return;
  }
  if (!s_hdUp) return;
  if (uehd_ep_on_frame(&s_hdEp, p.ctrl, p.len))
    for (uint8_t i = 0; i < p.len; ++i) hdPut(s_hdRx, &s_hdRxH, s_hdRxT, p.buf[i], HD_RX_RING);   // our CREDIT kept room for it
}
static void ueHdPump()   // uehd task, s_hdMtx held
{
  uint32_t now = time_get_ms();
  uint8_t b;
  // R2 (LIFECYCLE-REVIEW-2026-12-10): bounded. A reply is at most 117 bytes and the S.Port FIFO holds 128 (Taranis) or
  // 512 (Horus DMA ring), so HD_DRAIN_MAX reads everything a well-behaved C3 sends in one cycle; a flooding or
  // wrong-baud peer can't keep this loop (menus+1 priority) running: the excess is counted and left for the next
  // cycle, which clears the receive buffer before it sends anyway.
  for (uint16_t g = 0; s_bayDrv->getByte(s_bayCtx, &b) > 0; ) {
    s_hdRxBytes++;
    if (s_hdCycN < sizeof(s_hdCyc)) s_hdCyc[s_hdCycN++] = b;
    if (++g >= HD_DRAIN_MAX) { s_hdRxFlood++; break; }
  }
  if (s_hdWait) {
    if (s_hdCycN && uehd_parse_burst(&s_hdPar, s_hdCyc, s_hdCycN)) {
      s_hdWait = false; s_hdMiss = 0; s_hdCycles++;
      hdReply();
    } else if ((uint32_t)(now - s_hdSentMs) >= s_hdTimeoutMs) {
      s_hdWait = false; s_hdMisses++;
      if (s_hdUp && ++s_hdMiss >= 50) {   // 0.5 s of silence: the C3 is gone (or rebooted): HELLO again
        s_hdUp = false; s_hdDowns++; s_hdHuntMs = now;
        TRACE("UE link: bay C3 silent, UE-HD down");
      }
    } else {
      return;   // the reply is still on the wire
    }
  }
  if (s_bayDrv->txCompleted && !s_bayDrv->txCompleted(s_bayCtx)) return;
  if (!s_hdUp && (uint32_t)(now - s_hdHuntMs) >= 1500) {   // no answer: try the next rate (slow S.Port inverters)
    // s66 (owner 2026-11-13, "Tune Bluetooth + try 230400 together"): 460800 -> 230400 -> 115200, the C3's order
    // (uehd_lock.h). The QX7's inverter loses the C3's replies at 460800; 230400 may pass, at twice 115200's rate.
    s_hdBaud = s_hdBaud == 460800 ? 230400 : s_hdBaud == 230400 ? 115200 : 460800;
    if (s_bayDrv->setBaudrate) s_bayDrv->setBaudrate(s_bayCtx, s_hdBaud);
    s_hdHuntMs = now;
  }
  uint16_t room = (uint16_t)(HD_RX_RING - 1 - hdUsed(s_hdRxH, s_hdRxT, HD_RX_RING));
  if (room > 112) room = 112;                       // the 128-byte UART FIFO between two ticks
  uint8_t credit = (uint8_t)(room / 16);
  unsigned n;
  if (!s_hdUp) {
    n = uehd_encode(UEHD_SYNC_R2C, UEHD_F_HELLO, credit, nullptr, 0, s_hdFrame);
  } else {
    if (!s_hdEp.pendLen) {
      uint16_t cap = (uint16_t)(s_hdPeerCredit * 16u);
      if (cap > UEHD_MAX) cap = UEHD_MAX;
      while (s_hdEp.pendLen < cap && s_hdTxT != s_hdTxH) {
        s_hdEp.pend[s_hdEp.pendLen++] = s_hdTx[s_hdTxT];
        s_hdTxT = (uint16_t)((s_hdTxT + 1) % HD_RING);
      }
    } else {
      s_hdEp.resent++;
    }
    n = uehd_encode(UEHD_SYNC_R2C, uehd_ep_ctrl(&s_hdEp), credit, s_hdEp.pend, s_hdEp.pendLen, s_hdFrame);
  }
  if (s_bayDrv->clearRxBuffer) s_bayDrv->clearRxBuffer(s_bayCtx);   // nothing from before this frame counts
  s_hdCycN = 0;
  s_bayDrv->sendBuffer(s_bayCtx, s_hdFrame, n);
  s_hdTxFrames++;
#if defined(TELEMETRY_DIR_GPIO)
  s_hdDirAfterSend = (int8_t)gpio_read(TELEMETRY_DIR_GPIO);   // s76: the half-duplex direction pin, right after a send
#endif
  s_hdWait = true;
  s_hdSentMs = now;
  // our frame + the longest reply our credit allows + the C3's turnaround (it answers within ~1-2 ms) + 1 ms slack
  s_hdTimeoutMs = uehd_air_ms(n, s_hdBaud) + uehd_air_ms(UEHD_OVERHEAD + credit * 16u, s_hdBaud) + 4;
}
extern "C" void ueBayHdStats(uint32_t* baud, uint32_t* cycles, uint32_t* misses, uint32_t* downs, uint32_t* crcErr)
{
  *baud = s_hdUp ? s_hdBaud : 0; *cycles = s_hdCycles; *misses = s_hdMisses; *downs = s_hdDowns; *crcErr = s_hdPar.crcErr;
}
// s74 (radio day P-B1, diagnostics first): /UE/BAYHD.TXT, the radio end of the bay bus, rewritten every 5 s while the
// bay route holds the port. Main task (ueRouteTick), never the uehd task: SD work stays out of the bus loop. One line:
// tx = frames handed to the S.Port UART, rxb = bytes heard back (any), ok = valid C3 replies, miss = timeouts,
// crc = bad replies, frame = the TX DMA buffer's address (0x2... main SRAM; 0x1... is CCM, which DMA can't read).
#include <cstdio>    // snprintf
#include <cstdint>   // uintptr_t
static uint32_t s_hdTraceMs = 0;
// s76 (RC7 hardening): dma = 1 when s_hdFrame passes the same test the STM32 serial driver applies before it uses TX
// DMA (inside the DMA-capable .ram section and 4-byte aligned); 0 means the driver would fall back to interrupts, or
// on a port with DMA only, never send. The raw address alone ("0x2..." = main SRAM) is not that test.
#if defined(STM32F4)
extern uint32_t _sram;
extern uint32_t _eram;
static int ueHdFrameDma()
{
  intptr_t a = (intptr_t)s_hdFrame;
  return (a >= (intptr_t)&_sram && a <= (intptr_t)&_eram && (a & 3) == 0) ? 1 : 0;
}
#elif defined(STM32H7) || defined(STM32H7RS)
extern uint32_t _s_dram;
extern uint32_t _e_dram;
static int ueHdFrameDma()
{
  intptr_t a = (intptr_t)s_hdFrame;
  return (a >= (intptr_t)&_s_dram && a <= (intptr_t)&_e_dram && (a & 3) == 0) ? 1 : 0;
}
#else
static int ueHdFrameDma() { return (((intptr_t)s_hdFrame) & 3) == 0 ? 1 : 0; }   // F2: no CCM, any SRAM works
#endif
static void ueBayHdTrace()
{
  if ((uint32_t)(s_nowMs - s_hdTraceMs) < 5000) return;
  s_hdTraceMs = s_nowMs;
  char line[256];   // every field at its widest is about 220 characters
  int n = snprintf(line, sizeof(line),
                   "BAYHD v2 t=%lu up=%d ver=%s baud=%lu tx=%lu rxb=%lu ok=%lu miss=%lu downs=%lu crc=%lu run=%d frame=%08lx dma=%d dir=%d flood=%lu\n",
                   (unsigned long)s_nowMs, s_hdUp ? 1 : 0, s_hdBadVer ? "bad" : "ok", (unsigned long)s_hdBaud,
                   (unsigned long)s_hdTxFrames, (unsigned long)s_hdRxBytes, (unsigned long)s_hdCycles,
                   (unsigned long)s_hdMisses, (unsigned long)s_hdDowns, (unsigned long)s_hdPar.crcErr, s_hdRun ? 1 : 0,
                   (unsigned long)(uintptr_t)s_hdFrame, ueHdFrameDma(), (int)s_hdDirAfterSend,
                   (unsigned long)s_hdRxFlood);
  FIL f; UINT w = 0;
  if (n <= 0 || f_open(&f, "/UE/BAYHD.TXT", FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) return;
  f_write(&f, line, (UINT)(n < (int)sizeof(line) ? n : (int)sizeof(line) - 1), &w);
  f_close(&f);
}
#else
#define UE_BAY_ROUTE_NAME "460800"
static const etx_serial_driver_t* ueBayLinkDrv() { return s_bayDrv; }
#endif

static uint8_t ueBayBlockReason()
{
  uint8_t tm = g_model.trainerData.mode;
  return uebay::bayBlock(g_model.moduleData[EXTERNAL_MODULE].type != MODULE_TYPE_NONE,
                         moduleState[EXTERNAL_MODULE].protocol != PROTOCOL_CHANNELS_NONE,   // pulses hasn't let go yet
                         tm == TRAINER_MODE_MASTER_CPPM_EXTERNAL_MODULE || tm == TRAINER_MODE_MASTER_SBUS_EXTERNAL_MODULE
#if defined(UE_BAY_HD_INT_SPORT)   // s62/s72: an internal XJT (QX7) runs its telemetry on the S.Port UART
                         , g_model.moduleData[INTERNAL_MODULE].type == MODULE_TYPE_XJT_PXX1 ||
                           moduleState[INTERNAL_MODULE].protocol == PROTOCOL_CHANNELS_PXX1
#endif
                         );
}
static void ueBayRelease()
{
  if (!s_bay) return;
#if defined(UE_BAY_HD)
  ueHdStop();   // s62: the uehd task lets go of the port before it closes
#endif
  if (s_auxDrv && s_auxDrv == ueBayLinkDrv()) {
    if (s_via == UE_VIA_AUX) { ueLinkRelease(); s_via = UE_VIA_USB; }
    s_auxCtx = nullptr; s_auxDrv = nullptr;
  }
  etx_module_state_t* st = s_bay;
  modulePortDeInit(st);
  modulePortSetPower(EXTERNAL_MODULE, 0);
  s_bayCtx = nullptr; s_bayDrv = nullptr;
  __asm__ volatile("" ::: "memory");
  s_bay = nullptr;   // last: the pulses hook stops yielding only once the port is closed and unpowered
  TRACE("UE link: bay released");
}
static bool ueBayClaim()
{
  etx_serial_init p;
  memset(&p, 0, sizeof(p));
  p.encoding = ETX_Encoding_8N1;
  p.direction = ETX_Dir_TX_RX;
#if defined(UE_BAY_HD)
  p.baudrate = s_hdBaud;            // s62: the last rate the C3 answered on (460800 first, 115200 for a slow inverter)
  p.polarity = ETX_Pol_Normal;      // the radio's own S.Port inverter (if any) stays as EdgeTX sets it; the C3 probes
  etx_module_state_t* st = modulePortInitSerial(EXTERNAL_MODULE, ETX_MOD_PORT_SPORT, &p, false);
#else
  p.baudrate = 460800;              // = UE_AUX_BAUDRATE (serial.cpp): the C3 bridge's default
  p.polarity = ETX_Pol_Normal;      // idle high at the pin: what the C3 bridge's pin probe expects
  etx_module_state_t* st = modulePortInitSerial(EXTERNAL_MODULE, ETX_MOD_PORT_UART, &p, false);
#endif
  if (!st || !st->rx.port || !st->rx.ctx) {
    if (st) modulePortDeInit(st);
    TRACE("UE link: bay port init failed");
    return false;
  }
  s_bayCtx = st->rx.ctx;
  s_bayDrv = st->rx.port->drv.serial;
  modulePortSetPower(EXTERNAL_MODULE, s_armed ? 0 : 1);
  if (s_bayDrv->clearRxBuffer) s_bayDrv->clearRxBuffer(s_bayCtx);
#if defined(UE_BAY_HD)
  ueHdStart();
#endif
  s_bay = st;
  TRACE("UE link: bay claimed (%s, powered)", UE_BAY_ROUTE_NAME);
  return true;
}
// Mixer task (pulses), before it starts an external module: true = "not yet, UE still holds the bay".
bool ueBayYieldRequest()
{
  if (!s_bay) return false;
  s_bayYieldReq = true;
  return true;
}
// Main task (checkTrainerSettings): a bay trainer is about to start.
void ueBayYieldNow() { ueBayRelease(); s_bayBlock = 2; }
#endif   // UE_BAYLINK (the bay itself; the route and the Connect: line below are in every AUXLINK image, s71)

#if defined(UE_BAYLINK)
static const bool UE_BAY_BUILT = true;
#else
static const bool UE_BAY_BUILT = false;
#endif
static void ueRouteLoad()
{
  if (s_routeLoaded || !sdMounted()) return;
  s_routeLoaded = true;
  FIL f; char b[8]; UINT n = 0;
  if (f_open(&f, "/UE/LINK.TXT", FA_OPEN_EXISTING | FA_READ) == FR_OK) {
    if (f_read(&f, b, sizeof(b) - 1, &n) != FR_OK) n = 0;
    f_close(&f);
    s_routeSaved = uebay::routeInBuild(uebay::parseRoute(b, n), UE_BAY_BUILT);   // s71: "BAY" in a release image = AUX
  }
  s_route = s_routeSaved;
  TRACE("UE link: route %d (LINK.TXT %s)", (int)s_route, n ? "read" : "absent");
}
extern "C" bool ueRouteSet(uint8_t r, bool save);
extern "C" bool ueRouteSave(uint8_t r);
static void ueRouteTick()
{
  ueRouteLoad();
  void* ctx = nullptr;
  const etx_serial_driver_t* drv = nullptr;
#if defined(UE_BAYLINK)
  if (s_routeReq != 0xFF) {   // s64: UE-BLE / Off from the External RF list, once the write's ACK is out
    if (!s_routeReqAt) s_routeReqAt = (s_nowMs + 200) | 1;
    else if ((int32_t)(s_nowMs - s_routeReqAt) >= 0) {
      uint8_t r = s_routeReq; s_routeReq = 0xFF;
      TRACE("UE link: route %d from the External RF list (UE-BLE)", (int)r);
      ueRouteSet(r, true);
    }
  }
  if (s_bayYieldReq) { ueBayRelease(); s_bayYieldReq = false; }
  if (s_route == UE_ROUTE_BAY) {
    uint8_t why = ueBayBlockReason();
    if (why) { ueBayRelease(); s_bayBlock = why; }
    else if (!s_bay && (int32_t)(s_nowMs - s_bayRetryMs) >= 0) {
      s_bayBlock = ueBayClaim() ? 0 : 3;
      if (s_bayBlock) s_bayRetryMs = s_nowMs + 2000;
    }
#if defined(UE_BAY_HD)
    // s62: one UE-HD cycle per tick; s52 gets the link only while the C3 answers. Armed (the pilot's switch cut the
    // bay power): no polling into an unpowered C3, and s52 keeps the port so its arm logic can power it up again.
    if (s_bay && !s_armed) ueHdResume();
    else if (s_bay) ueHdStop();
    if (s_bay && (s_hdUp || s_armed)) { ctx = &s_hdEp; drv = &s_hdDrv; }
    if (s_bay) ueBayHdTrace();   // s74
#else
    if (s_bay) { ctx = s_bayCtx; drv = s_bayDrv; }
#endif
  } else {
    ueBayRelease();
    s_bayBlock = 0;
    if (s_route == UE_ROUTE_AUX) { ctx = s_serCtx; drv = s_serDrv; }
  }
#else
  if (s_route == UE_ROUTE_AUX) { ctx = s_serCtx; drv = s_serDrv; }   // s71: USB chosen on the Connect: line = AUX idle
#endif
  if (drv != s_auxDrv) {
    if (s_via == UE_VIA_AUX) ueSwitchVia(UE_VIA_USB);   // the companion was on the port that just went away
    s_auxCtx = ctx; s_auxDrv = drv;
    s_auxTxHead = s_auxTxTail = 0;
  }
}

// ---- the Connect: line (s71: every image; gui/128x64/ui_companion_stubs.cpp, gui/colorlcd/radio/radio_setup.cpp) --
extern "C" uint8_t ueRouteGet() { ueRouteLoad(); return s_route; }
extern "C" uint8_t ueRouteSavedGet() { ueRouteLoad(); return s_routeSaved; }
// BLE AUX is offered only when AUX1 exists and is in UltraEdge mode (owner D-BAY-6; s59 sets it from the app, SYS ›
// Hardware on a colour radio). The Connect: line never changes the AUX1 mode itself.
extern "C" bool ueAuxAvailable() { return ueAux1Exists() && serialGetMode(SP_AUX1) == UART_MODE_ULTRAEDGE; }
// Main task (menus). save = also write /UE/LINK.TXT (ENTER long), radio-written, never radio.yml.
extern "C" bool ueRouteSet(uint8_t r, bool save)
{
  r = uebay::routeInBuild(r, UE_BAY_BUILT);
  if (r > UE_ROUTE_BAY) return false;
  ueRouteLoad();
  if (r != s_route) {
    s_route = r;
#if defined(UE_BAYLINK)
    if (r != UE_ROUTE_BAY) ueBayRelease();
    s_bayRetryMs = s_nowMs;
#endif
    TRACE("UE link: route now %d", (int)r);
  }
  if (!save) return true;
  return ueRouteSave(r);
}
// s73: write /UE/LINK.TXT only, leaving the route in use alone (ENTER long on a pending Connect: choice saves it as the
// Default; it applies after the pause like any ENTER). Main task (menus).
extern "C" bool ueRouteSave(uint8_t r)
{
  r = uebay::routeInBuild(r, UE_BAY_BUILT);
  if (r > UE_ROUTE_BAY) return false;
  ueRouteLoad();
  f_mkdir("/UE");
  FIL f; UINT w = 0;
  if (f_open(&f, "/UE/LINK.TXT", FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) return false;
  f_write(&f, uebay::routeWord(r), 4, &w);
  f_close(&f);
  if (w == 4) s_routeSaved = r;
  return w == 4;
}
// For the status line: 0 on, no phone · 1 phone linked · 2 armed (pilot's switch) · 3 port not available
// (AUX1 not UltraEdge / bay starting) · 4 the app is on USB · 5 bay: no C3 answers (s62) · 6 bay C3: other UE-HD
// version (s62) · 11 bay used by model RF · 12 bay trainer · 13 port failed · 14 internal module shares S.Port (s62)
extern "C" uint8_t ueWirelessStatus()
{
#if defined(UE_BAYLINK)
  if (s_route == UE_ROUTE_BAY && s_bayBlock) return (uint8_t)(10 + s_bayBlock);
#endif
  if (s_armed) return 2;
#if defined(UE_BAY_HD)
  if (s_route == UE_ROUTE_BAY && s_bay && !s_hdUp) return s_hdBadVer ? 6 : 5;   // s62: no C3 answer yet / wrong UE-HD
#endif
  if (!s_auxDrv) return 3;
  if (s_companionActive) return s_via == UE_VIA_AUX ? 1 : 4;
  return 0;
}

#if defined(UE_BAYLINK)
// s64 (ADR-0064 decision 10, owner 2026-11-13: "Yes, radio confirms"): picking a model on the radio while the bay
// carries the Bluetooth link. If the model takes the bay (External RF, a bay trainer, or an internal XJT that shares
// S.Port), the radio asks first. Main task (the model-select menu), blocking like EdgeTX's confirmModelChange.
// Its model file is read line by line (uebay::ModelScan); an empty slot is a new model, External Off.
// s72: the query is shared (ueBayModelAsk, by file path); the B&W screen below and the colour model list
// (gui/colorlcd/model/model_select.cpp, a confirmationDialog) each ask in their own UI.
static bool ueModelTakesBay(const char* path, bool& external)
{
  FIL f;
  if (f_open(&f, path, FA_OPEN_EXISTING | FA_READ) != FR_OK) return false;
  uebay::ModelScan sc;
  char ln[96], buf[64]; uint8_t n = 0; bool skip = false; UINT got = 0;
  while (f_read(&f, buf, sizeof(buf), &got) == FR_OK && got) {
    for (UINT i = 0; i < got; ++i) {
      char c = buf[i];
      if (c == '\n') { if (!skip) { ln[n] = 0; sc.line(ln); } n = 0; skip = false; continue; }
      if (n < sizeof(ln) - 1) ln[n++] = c; else skip = true;   // an over-long line (a long name) is not a key we need
    }
  }
  if (n && !skip) { ln[n] = 0; sc.line(ln); }
  f_close(&f);
#if defined(UE_BAY_HD_INT_SPORT)
  const bool intShares = true;
#else
  const bool intShares = false;
#endif
  external = sc.ext || sc.trainer;
  return sc.takesBay(intShares);
}
// s72: the colour External RF list (gui/colorlcd/module/module_setup.cpp) shows and sets UE-BLE like the app (s64).
extern "C" bool ueBleShownNow() { return ueBleShown(); }
extern "C" void ueBleChoose(bool on)
{
  TRACE("UE link: UE-BLE %s from the radio's External RF list", on ? "on" : "off");
  ueRouteSet(on ? UE_ROUTE_BAY : UE_ROUTE_USB, true);
}
// ---- R-BAY-EXT-RF-OFF (owner 2026-11-22/23): BLE bay chosen while the model's External RF has the bay ----------------
// The External RF setup is kept aside while the bay carries the link, so leaving BLE bay can put it back:
// /UE/BAYRF/<model file>.BIN = "UEBR", version 1, sizeof(ModuleData), the model's name, the whole ModuleData (setModuleType
// clears subtype, channels and the rest, so the type alone would come back as a default module). Radio-written, under /UE
// like LINK.TXT; the model itself changes only through EdgeTX's own setModuleType + storageDirty path, as the External
// RF menu does. Decisions: uebay::bayRfOnEnter / bayRfOnLeave (host-tested). Main (menus/UI) task.
namespace {
struct UeBayRfCopy {
  char magic[4];
  uint8_t ver;
  uint16_t size;
  char name[LEN_MODEL_NAME];
  ModuleData mod;
};
#if defined(COLORLCD) && !defined(UI_COMPANION)
const bool UE_BAYRF_ASKS = true;    // a colour radio with its menus asks in a dialog
#else
const bool UE_BAYRF_ASKS = false;   // companion UI: no menus to ask in, done with a notice
#endif
void ueBayRfPath(char* out, size_t n) { char fb[LEN_MODEL_FILENAME + 8] = ""; snprintf(out, n, "/UE/BAYRF/%s.BIN", ueActiveModelFn(fb)); }   // colour: the model file; B&W: modelNN.yml
// The kept copy for the model now loaded (its file and its name), or false.
bool ueBayRfRead(UeBayRfCopy& c)
{
  char path[64]; ueBayRfPath(path, sizeof(path));
  FIL f; UINT got = 0;
  if (f_open(&f, path, FA_OPEN_EXISTING | FA_READ) != FR_OK) return false;
  bool ok = f_read(&f, &c, sizeof(c), &got) == FR_OK && got == sizeof(c);
  f_close(&f);
  return ok && !memcmp(c.magic, "UEBR", 4) && c.ver == 1 && c.size == sizeof(ModuleData) &&
         !strncmp(c.name, g_model.header.name, LEN_MODEL_NAME);
}
}
// Keep the External RF setup of the model now loaded (before it is set to None). False = not written: change nothing.
extern "C" bool ueBayRfKeep()
{
  if (g_model.moduleData[EXTERNAL_MODULE].type == MODULE_TYPE_NONE) return true;   // nothing to keep
  UeBayRfCopy c;
  memcpy(c.magic, "UEBR", 4); c.ver = 1; c.size = sizeof(ModuleData);
  memcpy(c.name, g_model.header.name, LEN_MODEL_NAME);
  c.mod = g_model.moduleData[EXTERNAL_MODULE];
  char path[64]; ueBayRfPath(path, sizeof(path));
  f_mkdir("/UE"); f_mkdir("/UE/BAYRF");
  FIL f; UINT w = 0;
  if (f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) return false;
  f_write(&f, &c, sizeof(c), &w);
  f_close(&f);
  if (w != sizeof(c)) { f_unlink(path); return false; }
  TRACE("UE bay RF: kept External RF type %d (%s)", (int)c.mod.type, path);
  return true;
}
extern "C" void ueBayRfDrop()
{
  char path[64]; ueBayRfPath(path, sizeof(path));
  if (f_unlink(path) == FR_OK) TRACE("UE bay RF: dropped the kept copy (%s)", path);
}
extern "C" uint8_t ueBayRfEnterAction()
{
  return uebay::bayRfOnEnter(g_model.moduleData[EXTERNAL_MODULE].type != MODULE_TYPE_NONE, ueModelMayBeLive(), !UE_BAYRF_ASKS);
}
extern "C" uint8_t ueBayRfLeaveAction()
{
  UeBayRfCopy c;
  return uebay::bayRfOnLeave(ueBayRfRead(c), g_model.moduleData[EXTERNAL_MODULE].type == MODULE_TYPE_NONE,
                             ueModelMayBeLive(), !UE_BAYRF_ASKS);
}
// External RF to None for the bay link: re-checked here (the dialog may have been open a while), kept first.
extern "C" bool ueBayRfOff()
{
  if (g_model.moduleData[EXTERNAL_MODULE].type == MODULE_TYPE_NONE) return true;
  if (ueModelMayBeLive() || !ueBayRfKeep()) return false;
  setModuleType(EXTERNAL_MODULE, MODULE_TYPE_NONE);
  storageDirty(EE_MODEL);
  TRACE("UE bay RF: External RF set to None for the bay link");
  return true;
}
// Put the kept External RF setup back (leaving BLE bay): only onto External RF None and while the model isn't live.
extern "C" bool ueBayRfRestore()
{
  UeBayRfCopy c;
  if (!ueBayRfRead(c) || g_model.moduleData[EXTERNAL_MODULE].type != MODULE_TYPE_NONE || ueModelMayBeLive()) return false;
  g_model.moduleData[EXTERNAL_MODULE] = c.mod;
  storageDirty(EE_MODEL);
  ueBayRfDrop();
  TRACE("UE bay RF: External RF type %d put back", (int)c.mod.type);
  return true;
}

// true = ask the pilot first: the bay carries the link now and the model at path takes it. external = why (else the
// internal XJT on S.Port).
extern "C" bool ueBayModelAsk(const char* path, bool* external)
{
  ueRouteLoad();
  if (s_route != UE_ROUTE_BAY || !s_bay) return false;   // the bay isn't carrying the link
  bool ext = true;
  if (!ueModelTakesBay(path, ext)) return false;
  if (external) *external = ext;
  TRACE("UE link: model %s takes the bay, asking", path);
  return true;
}
#if !defined(COLORLCD)
extern "C" bool ueBayModelSwitchOk(uint8_t idx)
{
  char fn[MODELIDX_STRLEN + sizeof(YAML_EXT)], path[48];
  getModelNumberStr(idx, fn); strcat(fn, YAML_EXT);
  getModelPath(path, fn);
  bool external = true;
  if (!ueBayModelAsk(path, &external)) return true;
  // R5 (LIFECYCLE-REVIEW-2026-12-10): bounded like the colour dialog. No answer in UE_BAY_ASK_MS cancels (the current
  // model and the bay link stay as they are). The menus task waits here; the mixer, pulses and watchdog don't. 10 s is
  // half the core's menus-liveness limit (R4: 20 s while the RF is off), and the loop reports each pass as a beat.
  const uint32_t UE_BAY_ASK_MS = 10000;
  const uint32_t askStart = time_get_ms();
  for (uint8_t g = 0; readKeys() && g < 50; ++g) sleep_ms(20);   // the ENTER that picked the model (at most 1 s)
  bool ok = false;
  while ((uint32_t)(time_get_ms() - askStart) < UE_BAY_ASK_MS) {
    lcdClear();
    lcdDrawText(0, 0, "MODEL SWITCH", INVERS);
    lcdDrawText(0, 2 * FH, external ? "Model uses external" : "Model uses internal");
    lcdDrawText(0, 3 * FH, "RF: Bluetooth link");
    lcdDrawText(0, 4 * FH, "will stop.");
    lcdDrawText(0, 6 * FH, "ENTER to continue");
    lcdDrawText(0, 7 * FH, "EXIT to cancel");
    lcdRefresh();
    sleep_ms(20);
#if defined(UE_HAS_CORE_LIFECYCLE)
    lifecycleMenusBeat();   // R4: this is the menus task going round, waiting on the pilot
#endif
    uint32_t k = readKeys();
    if (k == (1 << KEY_ENTER)) { ok = true; break; }
    if (k == (1 << KEY_EXIT)) break;
  }
  killEvents(ok ? KEY_ENTER : KEY_EXIT);
  TRACE("UE link: model switch %s", ok ? "confirmed" : "cancelled");
  return ok;
}
#endif
#endif   // UE_BAYLINK
#endif

// s65 (ADR-0065 §11, owner 2026-11-12): sticks at 100 Hz for a tool that flies from them (the FPV simulator).
// perMain() runs every 50 ms (MENU_TASK_PERIOD), so every stream in ultraedgeCompanionTick() reaches the phone in
// 50 ms steps whatever rate was asked. When the app asks STREAM_SOURCES above 30 Hz, the menus task wakes every
// 10 ms between its perMain() passes (tasks.cpp) and calls this: one small MSG_SOURCES frame with the sticks only.
// Same task as every other companion TX, so frames never interleave; never waits for room (a frame that does not
// fit is skipped); nothing here touches the mixer, the SD card or the model. Off unless asked: the app asks only
// while such a tool runs (CAP_FAST_STICKS tells it this build answers).
static uint32_t s_fastStickAtMs = 0;   // time_get_ms() of the last frame that carried the sticks
extern "C" bool ueFastSticksWanted()
{
  return s_subSources.active && s_subSources.rateHz > 30 && s_link.companionInputAllowed();
}
extern "C" void ueFastSticksTick()
{
  if (!ueFastSticksWanted()) return;
  uint32_t now = time_get_ms();
  uint32_t every = 1000u / s_subSources.rateHz; if (every < 10) every = 10;
  if (now - s_fastStickAtMs + 3 < every) return;   // 3 ms slack: the 10 ms wake-ups jitter by a tick or two
  uint8_t sp[1 + MAX_STICKS * 4]; size_t so = 1;
  for (uint16_t i = 0; i < MAX_STICKS; ++i) {
    uint16_t mixsrc = (uint16_t)(UE3X_WSRC_FIRST_STICK + i);   // ue3x-arena
    int32_t v = getValue(ue3xSrcFromWire(mixsrc));   // ue3x-arena
    if (v >  32767) v =  32767; if (v < -32768) v = -32768;
    sp[so++] = mixsrc & 0xFF; sp[so++] = (mixsrc >> 8) & 0xFF; sp[so++] = v & 0xFF; sp[so++] = (v >> 8) & 0xFF;
  }
  sp[0] = (uint8_t)MAX_STICKS;
  uint8_t f[2 * sizeof(sp) + 16];
  size_t n = encodeFrame(MSG_SOURCES, s_seq, sp, (uint16_t)so, f, sizeof(f));
  if (!n || UE_TXFREE() < n) return;
  s_seq++; s_fastStickAtMs = now;
  for (size_t i = 0; i < n; ++i) UE_PUTC(f[i]);
}

// Called from systemMain() (main.cpp), the MENUS task, once per elapsed 10 ms tick (at most 4 per pass), only while
// the link layer is RUNNING (ueLifeRunning, R1). Never from per10ms or an ISR (ADR-0020).
extern "C" void ultraedgeCompanionTick()
{
  s_nowMs = time_get_ms();   // R1/F5: real time, before anything below reads it
  if (!s_life.running()) return;   // R1: no link-layer work outside RUNNING (also the main.cpp trailing pass after a stop)
#if defined(UE_AUXLINK)
  ueAux1ApplyTick();   // s59: before the transport check, so turning the port off still completes
  if (!ueAuxLinkTransport()) return;
#else
  if (getSelectedUsbMode() != USB_SERIAL_MODE || !usbStarted()) {
    // Transport gone (unplug / mode change): release the link and RESTORE the stock Serial
    // consumer so plain Serial is byte-for-byte stock again (docs/29 release path).
    if (s_cbSet) {
      usbSerialSetReceiveDataCb(nullptr, s_prevRxCb);
      s_prevRxCb = nullptr;
      s_cbSet = false;
    }
    ueSessionClear();   // a fresh connection re-negotiates; every subscription, push and pull ends
    return;
  }
#endif
  if (s_appModMask && !s_link.companionInputAllowed()) ueStopAppModActions();   // s44: link lost without unplug

  UE_CRUMB(10);   // SERIAL mode + USB started: companion engaging

  if (!s_inited) {
    s_dec.reset();
    s_dec.setCallback(onFrame, nullptr);
    s_link.onTransportUp();          // DETACHED -> HANDSHAKING (passive: awaiting HELLO)
    s_keysAccepted = 0;
    alertsSetRemoteAckPolicy(ueAlertRemotePolicy);   // ue3x-alerts (E6): who may acknowledge from the link
    s_inited = true;
  }
  UE_CRUMB(11);   // decoder/link initialised
#if !defined(UE_AUXLINK)   // s52: ueAuxLinkTransport() installs the USB wrapper only while USB is up
  if (!s_cbSet) {
    // Capture whatever consumer EdgeTX already installed for Serial (CLI/Lua/telemetry),
    // then install our wrapper. We forward to the captured one until a HELLO arrives, so
    // stock Serial is NOT hijacked just because USB_COMPANION is built in (docs/29).
    void (*cur)(uint8_t*, uint32_t) = usbSerialGetReceiveDataCb();
    if (cur != ultraedgeCompanionRxCb) s_prevRxCb = cur;   // guard: never capture ourselves
    s_companionActive = false;
    usbSerialSetReceiveDataCb(nullptr, ultraedgeCompanionRxCb);
    s_cbSet = true;
  }
#endif
  UE_CRUMB(12);   // serial RX callback captured + swapped

  s_tickFrames = 0; s_tickSdDone = false;   // ue3x-sec (S-19): at most MAX_FRAMES_PER_TICK frames and one card request per tick

#if defined(UE_AUXLINK)
  ueAuxDrainRx(getSelectedUsbMode() == USB_SERIAL_MODE && usbStarted());
#else
  // Drain the ISR ring into the decoder.
  for (uint16_t budget = UE_RX_BUDGET; s_rxTail != s_rxHead && ueDrainMore(); ) {   // ue3x-sec (S-19): the rest waits
    if (!budget--) { s_rxBudgetHits++; break; }   // R2: bounded per tick
    uint8_t b = s_rx[s_rxTail];
    s_rxTail = (uint16_t)((s_rxTail + 1) % RX_RING);
    s_dec.feed(&b, 1);
  }
#endif
  ueModelPushFlushAck();   // s53: one cumulative model-push ACK for every chunk this drain wrote (USB or AUX)
  UE_CRUMB(13);   // RX ring drained into decoder (frames dispatched via onFrame)

  // Link heartbeat/timeout bookkeeping.
  s_link.tick(s_nowMs);
  // ue3x-sec (S-08): the radio's sounds are muted for a UX owner only while that peer is attached. An app that went
  // away with the cable still in left the radio silent: alarms, telemetry lost, battery. [ue3x-sec]
  if (s_uxOwner && !s_link.companionInputAllowed()) s_uxOwner = false;   // ue3x-sec
  uePushIdleTick();   // ue3x-sec (S-20)

  // NEGOTIATION GATE (docs/29): stay completely silent on TX until a host has sent its first CRC-valid companion
  // frame (onFrame() sets s_companionActive on ANY such frame, not only a HELLO). Before that, plain Serial is
  // untouched in BOTH directions: RX forwards to the stock consumer (above) and we emit nothing. A HELLO also gets
  // its HELLO_ACK straight from onFrame(), so the host has its reply at once.
  if (!s_companionActive) return;
  UE_CRUMB(20);   // first companion frame seen: companion ACTIVE (host opted in)

  ueCalTick();   // Set 4: drive EdgeTX calibration + stream live analog while a cal session is active
  ueModelChangeTick();   // s50 (ADR-0053): MSG_MODEL_CHANGED when the active model changes, whoever changed it
  ueAlertsTick();        // ue3x-alerts: MSG_ALERTS, the radio's alert table

  uint8_t f[MAX_FRAME_WIRE]; size_t n;

  // ---- Class scheduler (docs/08): control (0) first, then config replies are
  // already emitted inline in onFrame() as they arrive (highest-priority path),
  // then class-2 streams only within this tick's byte budget. ----

  // CLASS 0 — advertise: periodic HELLO (~every 1 s) so a listening host sees us.
  static uint8_t helloDiv = 0;
  if (++helloDiv >= 100) {
    helloDiv = 0;
    Hello h; h.proto_ver = PROTO_VERSION; h.fw_ver = 0x00040000;
    h.role = ROLE_RADIO; h.caps = UE_LOCAL_CAPS
#if defined(UE_AUXLINK)
             | ueAuxModeCaps()   // s59: only a radio with an AUX1 port
#endif
             ;
    n = encodeHello(s_seq++, h, /*ack=*/false, f, sizeof(f));
    emitBytes(f, n);   // control class: not budget-limited
  }

  // CLASS 1 — paced config describe (reliable). Emit built frames only while the
  // TX ring has room; usbSerialPutc() does not check, so a burst would overrun it
  // (docs/09). Leave headroom so the periodic HELLO and the channel stream still
  // fit. Bounded per tick so we never hog the main loop.
  if (s_descActive) {
    for (uint8_t guard = 0; guard < 8; ++guard) {
      if (s_descLen == 0) {
        s_descLen = buildNextDescribe();
        if (s_descLen == 0) { s_descActive = false; break; }   // job complete
      }
      if (UE_TXFREE() >= s_descLen + 64) {
        emitBytes(s_descBuf, s_descLen);
        s_descLen = 0;
      } else {
        break;   // ring too full this tick — resume next tick (nothing lost)
      }
    }
  }

  // CLASS 2 — subscription-driven streams, capped by the per-tick byte budget.
  // Nothing streams unless the phone has subscribed (docs/08 Principle 3).
  s_class2Budget = CLASS2_BYTES_PER_TICK;   // refill each tick

  if (s_subChannels.active) {
    s_subChannels.accumMs += 10;
    uint16_t periodMs = (uint16_t)(1000 / s_subChannels.rateHz);
    if (periodMs < 10) periodMs = 10;
    if (s_subChannels.accumMs >= periodMs) {
      s_subChannels.accumMs = 0;
      int16_t ch[16];
      for (int i = 0; i < 16; ++i) ch[i] = channelOutputs[i];
      n = encodeChannels(s_seq++, ch, 16, f, sizeof(f));
      emitClass2(f, n);   // yields if over budget (loss-tolerant)
    }
  }

  if (s_subHome.active) {
    s_subHome.accumMs += 10;
    uint16_t periodMs = (uint16_t)(1000 / s_subHome.rateHz);
    if (periodMs < 20) periodMs = 20;   // Home screen: 50 Hz ceiling, plenty for trims
    if (s_subHome.accumMs >= periodMs) {
      s_subHome.accumMs = 0;
      uint8_t hp[128]; size_t hn = buildHomePayload(hp);
      n = encodeFrame(MSG_HOME, s_seq++, hp, (uint16_t)hn, f, sizeof(f));
      emitClass2(f, n);   // loss-tolerant, shares the class-2 budget
    }
  }

  if (s_subTelem.active) {
    s_subTelem.accumMs += 10;
    uint16_t periodMs = (uint16_t)(1000 / s_subTelem.rateHz);
    if (periodMs < 33) periodMs = 33;   // up to 30 Hz (fast-telemetry, docs/37; was 10 Hz)
    if (s_subTelem.accumMs >= periodMs) {
      s_subTelem.accumMs = 0;
      // {u8 count, [u16 id, i32 value]} — send ALL available sensors EVERY frame (docs/37).
      // MAX_PAYLOAD=512 fits up to 85 sensors, and MAX_TELEMETRY_SENSORS*6+1=361<512, so the whole
      // set ships in one frame. This replaces the PB2 ≤10/frame round-robin (docs/35), which was a
      // correct fix for "late sensors never sent" but capped each sensor's refresh at ~rate/ceil(n/10)
      // — e.g. attitude at ~1.6 Hz with 24 sensors. Now every sensor updates at the full frame rate.
      if (peerHasTypedTelem()) {
        // ---- V2 TYPED telemetry (docs/protocol/PROTOCOL-V4.md §5) --------------------------------
        // ONE frame carries every value kind: {u8 count, [u16 id, u8 kind, u8 len, payload]}. This
        // subsumes the old scalar MSG_TELEMETRY + the GPS/text MSG_TELEMETRY2 bolt-on. The app decodes
        // by kind → scalar / gps table / text / cells / datetime, with no per-kind message.
        static uint8_t tp[MAX_PAYLOAD];
        static uint16_t s_telemStart = 0;   // rotating start so a huge model can't starve later sensors
        size_t to = 1; uint16_t cnt = 0; bool wrapped = false;
        for (uint16_t k = 0; k < MAX_TELEMETRY_SENSORS; ++k) {
          uint16_t i = (uint16_t)((s_telemStart + k) % MAX_TELEMETRY_SENSORS);
          if (!isTelemetryFieldAvailable((uint8_t)i)) continue;
          uint8_t u = g_model.telemetrySensors[i].unit;
          // Reserve worst-case entry size before writing so we never overflow MAX_PAYLOAD.
          if (to + 4 + (2 + 2*MAX_CELLS) > MAX_PAYLOAD) { s_telemStart = i; wrapped = true; break; }
          size_t hdr = to; to += 2; // id filled after
          tp[hdr] = i & 0xFF; tp[hdr+1] = (i >> 8) & 0xFF;
          if (u == UNIT_GPS || u == UNIT_GPS_LATITUDE || u == UNIT_GPS_LONGITUDE) {
            int32_t lat = telemetryItems[i].gps.latitude, lon = telemetryItems[i].gps.longitude;
            tp[to++] = VK_GPS; tp[to++] = 8;
            tp[to++]=lat&0xFF; tp[to++]=(lat>>8)&0xFF; tp[to++]=(lat>>16)&0xFF; tp[to++]=(lat>>24)&0xFF;
            tp[to++]=lon&0xFF; tp[to++]=(lon>>8)&0xFF; tp[to++]=(lon>>16)&0xFF; tp[to++]=(lon>>24)&0xFF;
          } else if (u == UNIT_TEXT) {
            const char* tx = telemetryItems[i].text;
            uint8_t len = 0; while (len < TELEMETRY_SENSOR_TEXT_LENGTH && tx[len]) len++;
            tp[to++] = VK_TEXT; tp[to++] = len;
            for (uint8_t j = 0; j < len; ++j) tp[to++] = (uint8_t)tx[j];
          } else if (u == UNIT_DATETIME) {
            const auto& d = telemetryItems[i].datetime;
            tp[to++] = VK_DATETIME; tp[to++] = 8;
            tp[to++]=d.year&0xFF; tp[to++]=(d.year>>8)&0xFF; tp[to++]=d.month; tp[to++]=d.day;
            tp[to++]=d.hour; tp[to++]=d.min; tp[to++]=d.sec; tp[to++]=0 /*pad*/;
          } else if (u == UNIT_CELLS) {
            uint8_t ncell = telemetryItems[i].cells.count; if (ncell > MAX_CELLS) ncell = MAX_CELLS;
            tp[to++] = VK_CELLS; tp[to++] = (uint8_t)(1 + 2*ncell); tp[to++] = ncell;
            for (uint8_t j = 0; j < ncell; ++j) { uint16_t mv = (uint16_t)(telemetryItems[i].cells.values[j].value * 10); tp[to++]=mv&0xFF; tp[to++]=(mv>>8)&0xFF; }
          } else {
            int32_t v = telemetryItems[i].value;
            tp[to++] = VK_I32; tp[to++] = 4;
            tp[to++]=v&0xFF; tp[to++]=(v>>8)&0xFF; tp[to++]=(v>>16)&0xFF; tp[to++]=(v>>24)&0xFF;
          }
          cnt++;
        }
        if (!wrapped) s_telemStart = 0;   // whole set fit — restart next frame from 0
        if (cnt) { tp[0] = (uint8_t)cnt; n = encodeFrame(MSG_TELEMETRY, s_seq++, tp, (uint16_t)to, f, sizeof(f)); emitClass2(f, n); }
      } else {
        // ---- Legacy (v3 peer, no CAP_TELEM_TYPED): scalar MSG_TELEMETRY + GPS/text MSG_TELEMETRY2 --
        static uint8_t tp[1 + MAX_TELEMETRY_SENSORS * 6];
        size_t to = 1; uint16_t cnt = 0;
        for (uint16_t i = 0; i < MAX_TELEMETRY_SENSORS; ++i) {
          if (isTelemetryFieldAvailable((uint8_t)i)) {
            int32_t v = telemetryItems[i].value;
            tp[to++] = i & 0xFF; tp[to++] = (i >> 8) & 0xFF;
            tp[to++] = v & 0xFF; tp[to++] = (v>>8)&0xFF; tp[to++] = (v>>16)&0xFF; tp[to++] = (v>>24)&0xFF;
            cnt++;
          }
        }
        if (cnt) { tp[0] = (uint8_t)cnt; n = encodeFrame(MSG_TELEMETRY, s_seq++, tp, (uint16_t)to, f, sizeof(f)); emitClass2(f, n); }
        static uint8_t cp[1 + MAX_TELEMETRY_SENSORS * (2 + 1 + 1 + 16)];
        size_t co = 1; uint8_t ccnt = 0;
        for (uint16_t i = 0; i < MAX_TELEMETRY_SENSORS; ++i) {
          if (!isTelemetryFieldAvailable((uint8_t)i)) continue;
          uint8_t u = g_model.telemetrySensors[i].unit;
          if (u == UNIT_GPS || u == UNIT_GPS_LATITUDE || u == UNIT_GPS_LONGITUDE) {
            int32_t lat = telemetryItems[i].gps.latitude, lon = telemetryItems[i].gps.longitude;
            cp[co++] = i & 0xFF; cp[co++] = (i >> 8) & 0xFF; cp[co++] = 1; cp[co++] = 8;
            cp[co++]=lat&0xFF; cp[co++]=(lat>>8)&0xFF; cp[co++]=(lat>>16)&0xFF; cp[co++]=(lat>>24)&0xFF;
            cp[co++]=lon&0xFF; cp[co++]=(lon>>8)&0xFF; cp[co++]=(lon>>16)&0xFF; cp[co++]=(lon>>24)&0xFF;
            ccnt++;
          } else if (u == UNIT_TEXT) {
            const char* tx = telemetryItems[i].text;
            uint8_t len = 0; while (len < TELEMETRY_SENSOR_TEXT_LENGTH && tx[len]) len++;
            cp[co++] = i & 0xFF; cp[co++] = (i >> 8) & 0xFF; cp[co++] = 2; cp[co++] = len;
            for (uint8_t j = 0; j < len; ++j) cp[co++] = (uint8_t)tx[j];
            ccnt++;
          }
        }
        if (ccnt) { cp[0] = ccnt; n = encodeFrame(MSG_TELEMETRY2, s_seq++, cp, (uint16_t)co, f, sizeof(f)); emitClass2(f, n); }
      }
    }
  }

  // Input sources (docs/37): live sticks/pots/switches as {u8 count, [u16 mixsrc, i16 value]} in
  // EdgeTX ±1024. Keyed by MIXSRC id (mode-independent: MIXSRC_Thr is always throttle) so the app
  // resolves getValue('thr'…) and detects "moved source" for auto-select in input pickers.
  // s45 (ADR-0048): bind/range state for the app's RF status card — on every change and at the subscribed rate.
  if (s_subModState.active) {
    s_subModState.accumMs += 10;
    uint16_t periodMs = (uint16_t)(1000 / (s_subModState.rateHz ? s_subModState.rateHz : 2));
    if (s_modStateDirty || s_subModState.accumMs >= periodMs) {
      s_subModState.accumMs = 0; s_modStateDirty = false;
      uint8_t ms[NUM_MODULES * 3];
      for (uint8_t mod = 0; mod < NUM_MODULES; mod++) {
        uint8_t mode = moduleState[mod].mode, flags = 0;
#if defined(MULTIMODULE)
        // EdgeTX's GUI ends a MULTI bind when the module reports it finished; with the menu not open, do it here.
        if (isModuleMultimodule(mod) && getMultiBindStatus(mod) == MULTI_BIND_FINISHED) {
          flags |= 0x02; setMultiBindStatus(mod, MULTI_BIND_NONE);
          if (mode == MODULE_MODE_BIND) { setModuleMode(mod, MODULE_MODE_NORMAL); mode = MODULE_MODE_NORMAL; s_appModMask &= (uint8_t)~(1u << mod); }
        }
#endif
        if (TELEMETRY_STREAMING()) flags |= 0x01;
        if (isModuleBeeping(mod)) flags |= 0x04;
        ms[mod * 3 + 0] = (mode == MODULE_MODE_BIND) ? 1 : (mode == MODULE_MODE_RANGECHECK) ? 2 : 0;
        ms[mod * 3 + 1] = flags;
        ms[mod * 3 + 2] = (uint8_t)((isModuleBindRangeAvailable(mod) ? 0x01 : 0) | (isModuleRangeAvailable(mod) ? 0x02 : 0));
      }
      emitMsg(MSG_MOD_STATE, ms, sizeof(ms));
    }
  }

  if (s_subSources.active) {
    s_subSources.accumMs += 10;
    uint16_t periodMs = (uint16_t)(1000 / s_subSources.rateHz);
    if (periodMs < 33) periodMs = 33;   // up to 30 Hz (s65: above that only the sticks go faster, ueFastSticksTick)
    if (s_subSources.accumMs >= periodMs) {
      s_subSources.accumMs = 0;
      s_fastStickAtMs = time_get_ms();  // s65: the full frame carries the sticks too
      static uint8_t sp[1 + (MAX_STICKS + MAX_POTS + MAX_SWITCHES) * 4];
      size_t so = 1; uint16_t scnt = 0;
      auto emitSrc = [&](uint16_t mixsrc) {
        int32_t v = getValue(ue3xSrcFromWire(mixsrc));   // ue3x-arena
        if (v >  32767) v =  32767; if (v < -32768) v = -32768;
        sp[so++] = mixsrc & 0xFF; sp[so++] = (mixsrc >> 8) & 0xFF;
        sp[so++] = v & 0xFF; sp[so++] = (v >> 8) & 0xFF; scnt++;
      };
      for (uint16_t i = 0; i < MAX_STICKS;   ++i) emitSrc((uint16_t)(UE3X_WSRC_FIRST_STICK + i));   // ue3x-arena
      for (uint16_t i = 0; i < MAX_POTS;     ++i) emitSrc((uint16_t)(UE3X_WSRC_FIRST_POT + i));   // ue3x-arena
      for (uint16_t i = 0; i < MAX_SWITCHES; ++i) emitSrc((uint16_t)(UE3X_WSRC_FIRST_SWITCH + i));   // ue3x-arena
      if (scnt) { sp[0] = (uint8_t)scnt; n = encodeFrame(MSG_SOURCES, s_seq++, sp, (uint16_t)so, f, sizeof(f)); emitClass2(f, n); }
    }
  }

  // s42 (owner bug 2026-10-24): EdgeTX stops background music by simply not mixing it once the SF switch is off —
  // there is no stopPlay() for the tap to forward, so the phone's looping player never stopped. Derive the edges
  // here (main context) and send them as AUDIO_STOP_ID with the reserved background ids.
  if (ultraedgeUxOwnerPresent()) {
    static bool s_bgOn = false, s_bgPaused = false;
    bool on = isFunctionActive(FUNCTION_BACKGND_MUSIC), paused = on && isFunctionActive(FUNCTION_BACKGND_MUSIC_PAUSE);
    if (s_bgOn && !on) ultraedgeQueueAudioStop(AUDIO_STOP_ID, AUDIO_BG_STOP);
    else if (on && paused != s_bgPaused) ultraedgeQueueAudioStop(AUDIO_STOP_ID, paused ? AUDIO_BG_PAUSE : AUDIO_BG_RESUME);
    s_bgOn = on; s_bgPaused = paused;
  }

  // P2 (docs/ARCH §4): drain unified-audio events the audio.cpp tap queued while the app owns UX.
  // Emit each as MSG_AUDIO (unbudgeted control) so call-outs stay prompt and in order. FILE carries
  // the fully-resolved path; TONE carries synth params; STOP/FLUSH mirror stopPlay/stopAll/flush.
  while (s_audTail != s_audHead) {
    AudioEvt& e = s_audioQ[s_audTail];
    uint8_t p[4 + AUDIO_FILENAME_MAXLEN + 2]; size_t o = 0;
    p[o++] = e.kind;
    if (e.kind == AUDIO_FILE) {
      p[o++] = e.flags; p[o++] = e.id;
      uint8_t nl = 0; while (e.path[nl] && nl < AUDIO_FILENAME_MAXLEN) nl++;
      p[o++] = nl; for (uint8_t k = 0; k < nl; ++k) p[o++] = (uint8_t)e.path[k];
    } else if (e.kind == AUDIO_TONE) {
      p[o++] = e.flags;
      p[o++] = e.freq & 0xFF;  p[o++] = (e.freq >> 8) & 0xFF;
      p[o++] = e.len & 0xFF;   p[o++] = (e.len >> 8) & 0xFF;
      p[o++] = e.pause & 0xFF; p[o++] = (e.pause >> 8) & 0xFF;
      p[o++] = (uint8_t)e.freqIncr;
    } else if (e.kind == AUDIO_STOP_ID) {
      p[o++] = e.id;
    } // AUDIO_STOP_ALL / AUDIO_FLUSH carry no extra bytes
    emitMsg(MSG_AUDIO, p, (uint16_t)o);
    s_audTail = audNext(s_audTail);
  }

  // Raw passthrough (docs/32): forward telemetry-queue bytes as MSG_TELEM_RAW. Not rate-limited —
  // we push as fast as the class-2 budget allows so the app's Lua pop() sees frames promptly. We
  // check the budget BEFORE draining so we never pop bytes we can't send (which would misframe the
  // app-side SPort/CRSF parser).
  if (s_subTelemRaw.active && s_telemQueueReg) {
    uint8_t proto = telemProto();
    uint16_t rawSent = 0;   // hard per-tick cap so raw can't monopolise IRQ-off time (docs/39)
    while (s_telemQueue.size() > 0) {
      if (rawSent >= RAW_BYTES_PER_TICK) break;   // rest waits for next tick (bounded latency)
      uint16_t avail = (uint16_t)s_telemQueue.size();
      uint8_t nb = avail > 48 ? 48 : (uint8_t)avail;
      if (nb > (uint8_t)(RAW_BYTES_PER_TICK - rawSent)) nb = (uint8_t)(RAW_BYTES_PER_TICK - rawSent);
      if (s_class2Budget < (uint16_t)(nb + 16)) break;   // save the rest for next tick
      uint8_t pl[2 + 48]; pl[0] = proto; pl[1] = nb;
      for (uint8_t j = 0; j < nb; ++j) { uint8_t bb = 0; s_telemQueue.pop(bb); pl[2+j] = bb; }
      n = encodeFrame(MSG_TELEM_RAW, s_seq++, pl, (uint16_t)(2 + nb), f, sizeof(f));
      emitClass2(f, n);
      rawSent += nb;
    }
  }

  // V2 BULK (docs/protocol §8-9): stream the model-pull in small SD reads, paced by the class-2
  // budget so it can't starve telemetry, and bounded per tick so one SD read never stalls the tick.
  if (s_bulkActive) {
    UE_CRUMB(42);   // per-tick SD f_read from the companion tick (menus task, bulk streaming)
    uint16_t bulkSent = 0;
    while (s_bulkActive && bulkSent < BULK_BYTES_PER_TICK) {
      // s27: size the chunk so its frame fits BOTH the class-2 budget and the free USB TX room even if every byte
      // had to be escaped (frame <= 1 + 2*(5 + 8 + chunk + 2)); otherwise wait for the next tick — data is only
      // read from SD when it can be sent, so nothing is ever skipped.
      uint32_t room = UE_TXFREE(); if (room > s_class2Budget) room = s_class2Budget;
      uint32_t fit = room > 31 + 64 ? (room - 31) / 2 : 0;
      uint16_t want = fit < BULK_CHUNK ? (uint16_t)fit : BULK_CHUNK;
      uint32_t left = s_bulkEnd > s_bulkOffset ? s_bulkEnd - s_bulkOffset : 0;   // s77: a range ends before EOF
      if (want > left) want = (uint16_t)left;
      if (want < 32 && left > want) break;   // too little room this tick
      if (want == 0 && left) break;
      uint8_t chunk[BULK_CHUNK]; UINT br = 0;
      FRESULT r = want ? f_read(&s_bulkFile, chunk, want, &br) : FR_OK;   // an empty range ends at once
      if (r != FR_OK) {
        uint8_t ab[3] = { (uint8_t)(s_bulkXferId & 0xFF), (uint8_t)(s_bulkXferId >> 8), 2 /*read error*/ };
        emitMsg(MSG_BULK_ABORT, ab, sizeof(ab)); f_close(&s_bulkFile); s_bulkActive = false; break;
      }
      if (br > 0) {
        s_bulkCrc = crc16_update(s_bulkCrc, chunk, br);
        // BULK_DATA {u16 xfer_id, u32 offset, u16 len, bytes}
        uint8_t p[2 + 4 + 2 + BULK_CHUNK]; size_t o = 0;
        p[o++] = s_bulkXferId & 0xFF; p[o++] = (s_bulkXferId >> 8) & 0xFF;
        p[o++] = s_bulkOffset & 0xFF; p[o++] = (s_bulkOffset>>8)&0xFF; p[o++] = (s_bulkOffset>>16)&0xFF; p[o++] = (s_bulkOffset>>24)&0xFF;
        p[o++] = br & 0xFF; p[o++] = (br >> 8) & 0xFF;
        for (UINT k = 0; k < br; ++k) p[o++] = chunk[k];
        n = encodeFrame(MSG_BULK_DATA, s_seq++, p, (uint16_t)o, f, sizeof(f));
        for (size_t k = 0; k < n; ++k) UE_PUTC(f[k]);   // fits: sized above against free room
        s_class2Budget -= (uint16_t)(n < s_class2Budget ? n : s_class2Budget);
        s_bulkOffset += br; bulkSent += (uint16_t)br;
      }
      if (br < want || s_bulkOffset >= s_bulkEnd) {
        // EOF → BULK_END {u16 xfer_id, u8 status, u16 crc16}  (the one checksum, CRC16-CCITT)
        uint16_t fin = s_bulkCrc;
        uint8_t p[2 + 1 + 2]; size_t o = 0;
        p[o++] = s_bulkXferId & 0xFF; p[o++] = (s_bulkXferId >> 8) & 0xFF; p[o++] = 0 /*ok*/;
        p[o++] = fin & 0xFF; p[o++] = (fin>>8)&0xFF;
        emitMsg(MSG_BULK_END, p, (uint16_t)o);
        f_close(&s_bulkFile); s_bulkActive = false; break;
      }
    }
  }
}

// ---- R1: the link layer's lifecycle (LIFECYCLE-REVIEW-2026-12-10) ----------------------------------------------
// OFF -> WAIT_BOOT -> STARTING -> RUNNING -> STOPPING -> OFF (ue_life.h, host-tested). Menus task only. The radio boots
// to a flyable state with the link layer OFF; the first systemMain pass (edgeTxInit done, mixer running, watchdog armed)
// marks it booted, and after SETTLE_MS the layer opens its ports with an empty receive buffer. The companion tick runs
// only while RUNNING (main.cpp). USB storage mode stops the layer and it starts again afterwards; edgeTxClose stops it.
static void ueLifeOpen()
{
#if defined(UE_AUXLINK)
  serialUltraEdgeOpen();   // the AUX port(s) whose saved mode is UltraEdge, closed since boot (serial.cpp)
  if (s_serDrv && s_serDrv->clearRxBuffer) s_serDrv->clearRxBuffer(s_serCtx);   // a module's boot output isn't ours
#endif
  // USB: the CDC port is EdgeTX's (handleUsbConnection); the tick installs its receive wrapper once RUNNING.
  s_rxTail = s_rxHead;
  TRACE("UE life: link layer running");
}
static void ueLifeClose()
{
  if (s_cbSet) {   // plain Serial gets its stock consumer back (docs/29 release path)
    usbSerialSetReceiveDataCb(nullptr, s_prevRxCb);
    s_prevRxCb = nullptr;
    s_cbSet = false;
  }
#if defined(UE_AUXLINK)
  ueLinkRelease();          // the session: subscriptions, push (temp file), pull (file), calibration, UX owner, bind/range
  s_via = UE_VIA_USB;
#if defined(UE_BAYLINK)
  ueBayRelease();           // uehd stopped (no port polling), module port deinit, bay power off
#endif
  serialUltraEdgeClose();   // AUX port(s) in UltraEdge mode: driver deinit, port power off
  s_auxCtx = nullptr; s_auxDrv = nullptr;
#else
  ueSessionClear();
#endif
  TRACE("UE life: link layer stopped");
}
// main.cpp systemMain(), every pass, before the companion gate. Cheap when nothing changes.
extern "C" void ueLifeTick()
{
  s_life.booted = true;   // the first pass: edgeTxInit returned, the mixer runs, the watchdog is armed
  switch (s_life.step(time_get_ms(), usbPluggedInStorageMode())) {
    case uelife::OPEN:  ueLifeOpen(); break;
    case uelife::CLOSE: ueLifeClose(); break;
    default: break;
  }
}
extern "C" bool ueLifeRunning() { return s_life.running(); }
// R4 (core lifecycle.cpp): called once, early in a safe-mode boot (three watchdog resets in boot in a row), before the
// serial ports open. The link layer stays OFF for this boot: no port in UltraEdge mode opens, no bay claim, no
// companion tick, USB included. The next power-on starts normally. Overrides the core's weak no-op.
void ueSafeModeBoot()
{
  s_life.safe = true;
  TRACE("UE life: safe mode, link layer off for this boot");
}
// edgetx.cpp edgeTxClose() (power-off, USB storage): stop now; the tick restarts it after USB storage ends.
void ueStop()
{
  if (s_life.stop() == uelife::CLOSE) ueLifeClose();
}

#endif // USB_COMPANION

// ---- Native tests only (radio/src/tests/ue3x_companion.cpp): the real handlers behind a few entry points. -----------
// SIMU is defined for the simulator / native test build only; nothing here reaches a firmware image.
#if defined(SIMU)
size_t ueTestCfgGet(uint16_t id, uint8_t* out) { return cfgGet(id, out); }
uint8_t ueTestCfgSet(uint16_t id, uint8_t type, const uint8_t* d, uint8_t len) { return cfgSet(id, type, d, len); }
bool ueTestPageRow(uint16_t page, uint16_t idx, RowDef& r, char* buf) { return pageRow(page, idx, r, buf); }
bool ueTestWriteIsStructural(uint16_t id) { return writeIsStructural(id); }
void ueTestFrame(const Message& m) { onFrame(m, nullptr); }   // as if the frame had just been decoded from the link
void ueTestSetUsbSerialUp(bool up) { s_cbSet = up; }   // (f): as if the companion held the USB serial receive path
// R1/R2 (LIFECYCLE-REVIEW-2026-12-10): the link layer's lifecycle and drain counters, for the e2e scenarios
uint8_t ueTestLifeState() { return (uint8_t)s_life.st; }
bool ueTestCompanionActive() { return s_companionActive; }
uint32_t ueTestRxBudgetHits() { return s_rxBudgetHits; }
#if defined(UE_AUXLINK)
uint32_t ueTestAuxRxBytes() { return s_auxRxBytes; }
#endif
void ueTestSetAreaHooks(uint8_t area, const UeCfgAreaHooks* h)
{
  static UeCfgAreaHooks saved[uecfg::AREA_RESERVED]; static bool kept = false;
  if (!kept) { memcpy(saved, UE_CFG_AREAS, sizeof(saved)); kept = true; }
  if (area > 0 && area < uecfg::AREA_RESERVED) UE_CFG_AREAS[area] = h ? *h : saved[area];
}
#endif
