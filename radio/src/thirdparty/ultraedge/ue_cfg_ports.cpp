// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (f): ports (CFG_SER_BASE, CFG_GEN_INT_MODULE/_BAUD, CFG_GEN_BT_NAME, CFG_GEN_ANTENNA); page PAGE_RADIO_PORTS.
//
// Area file created empty by the foundation step (F, 2026-12-08); batch (f) fills it. The hook contract, the ids this
// area owns (uecfg::areaOf, ue_cfg_route.h) and the pages whose rows it adds are in ue_cfg_core.h. Every setter does what
// EdgeTX's own Hardware menu does (stdlcd radio_hardware.cpp; COMPANION-GAPS-PLAN.md §1); the pure parts are in ue_ports.h
// (host test ue_ports_test.cpp).
//
//   83  CFG_GEN_INT_MODULE   T_ENUM   internal module type        radio_hardware.cpp INTERNAL_MODULE_TYPE (a new type clears
//                                                                 the model's internal module, and CRSF sets VCP None → CLI)
//   84  CFG_GEN_INT_BAUD     T_ENUM   its baud rate (CRSF only)   INTERNAL_MODULE_BAUDRATE (restartModule)
//   85  CFG_GEN_BT_NAME      T_STR 10 Bluetooth name              BLUETOOTH_NAME (EdgeTX 3.x has no PIN to set)
//   86  CFG_GEN_ANTENNA      T_ENUM   antenna (X-Lite builds)     EXTERNAL_ANTENNA (the app asks the confirm EdgeTX asks);
//                                     the STR_ANTENNA_MODES index 0..3 = EdgeTX's signed AntennaModes -2..1
//   0xB300 + port<<4 + 0 T_ENUM   serial port mode            SERIAL_PORT (serialSetMode + serialInit)
//   0xB300 + port<<4 + 1 T_BOOL   serial port power           colour hw_serial.cpp (serialSetPower), where the port has it
// Enum values are EdgeTX's own (UART_MODE_*, MODULE_TYPE_*, the baud index); an option this build or this port doesn't offer
// (isSerialModeAvailable, isInternalModuleSupported) is sent as "" and refused on write, so the values never shift when
// another port's mode changes. 83, 84, 86 and the port family are refused while the model is live (ue3xsec, before these
// hooks); 85 is not. On top of that a write that would take away the port the app is talking over is refused with
// NACK_UNSAFE here (ueports::cutsLink).
// The page is not in MSG_GET_PAGES; the radio says it has it with CAP_RADIO_PAGES (companion_emit.cpp UE_LOCAL_CAPS).
// Not here (no id reserved): the serial sample mode (uartSampleMode).
#include "ue_cfg_core.h"
#include "ue_ports.h"
#include "ue_hw.h"   // uehw::nameFromWrite (the name rule the analogs page uses)
#include "serial.h"
#if defined(BLUETOOTH)
  #include "bluetooth_driver.h"
#endif

using namespace ultraedge;

static_assert((int)ueports::PORT_AUX1 == (int)SP_AUX1 && (int)ueports::PORT_AUX2 == (int)SP_AUX2 &&
              (int)ueports::PORT_VCP == (int)SP_VCP && (int)ueports::PORT_COUNT == (int)MAX_SERIAL_PORTS,
              "ue_ports.h Port != EdgeTX SerialPort");
static_assert((int)ueports::FIELD_MODE == (int)SER_MODE && (int)ueports::FIELD_POWER == (int)SER_POWER,
              "ue_ports.h PortField != protocol SerSub");
static_assert(UART_MODE_COUNT <= 32 && MODULE_TYPE_COUNT <= 32, "s_opts is too small");

void ueLinkSerial(bool& usbSerialUp, bool& viaAuxSerial);   // companion_emit.cpp

// One option list at a time: a row is serialised right after it is built (buildRowDesc), as s_modTypeOpts.
static const char* s_opts[32];

// A port the radio has and EdgeTX lists (stdlcd _dispSerialPort: a port with a name).
static const etx_serial_port_t* portHere(uint8_t p)
{
  const etx_serial_port_t* port = p < MAX_SERIAL_PORTS ? serialGetPort(p) : nullptr;
  return port && port->name ? port : nullptr;
}
static bool modeOffered(uint8_t p, uint8_t m) { return m < UART_MODE_COUNT && (m == serialGetMode(p) || isSerialModeAvailable(p, m)); }

static bool cuts(uint8_t p, uint8_t field, uint8_t v, uint8_t cur)
{
  ueports::Link l; ueLinkSerial(l.usbSerialUp, l.viaAuxSerial);
#if defined(UE_AUXLINK)
  l.linkPort = (int8_t)serialGetModePort(UART_MODE_ULTRAEDGE);
#else
  l.linkPort = -1;
#endif
  return ueports::cutsLink(p, field, v, cur, l);
}

#if defined(HARDWARE_INTERNAL_MODULE)
static bool intOffered(uint8_t t) { return t < MODULE_TYPE_COUNT && (t == g_eeGeneral.internalModule || isInternalModuleSupported(t)); }
#endif

bool ueCfgPortsGet(uint16_t id, uint8_t* out, size_t& n)
{
  switch (id) {
#if defined(HARDWARE_INTERNAL_MODULE)
    case CFG_GEN_INT_MODULE: n = vEnum(id, g_eeGeneral.internalModule, out); return true;
  #if defined(CROSSFIRE)
    case CFG_GEN_INT_BAUD: n = vEnum(id, (uint8_t)CROSSFIRE_STORE_TO_INDEX(g_eeGeneral.internalModuleBaudrate), out); return true;
  #endif
#endif
#if defined(BLUETOOTH)
    case CFG_GEN_BT_NAME: n = vStr(id, g_eeGeneral.bluetoothName, LEN_BLUETOOTH_NAME, out); return true;
#endif
#if defined(EXTERNAL_ANTENNA)
    case CFG_GEN_ANTENNA: n = vEnum(id, (uint8_t)(g_eeGeneral.antennaMode - ANTENNA_MODE_INTERNAL), out); return true;   // list index
#endif
    default: break;
  }
  if (id >= CFG_SER_BASE && id < CFG_SER_BASE + (MAX_SERIAL_PORTS << 4)) {
    const uint8_t p = (uint8_t)((id - CFG_SER_BASE) >> 4);
    const etx_serial_port_t* port = portHere(p);
    if (!port) return false;
    switch (id & 0x0F) {
      case SER_MODE: n = vEnum(id, (uint8_t)serialGetMode(p), out); return true;
      case SER_POWER: if (!port->set_pwr) return false; n = vBool(id, serialGetPower(p) ? 1 : 0, out); return true;
    }
  }
  return false;
}

bool ueCfgPortsSet(uint16_t id, uint8_t type, const uint8_t* d, uint8_t len, uint8_t& nack)
{
  switch (id) {
#if defined(HARDWARE_INTERNAL_MODULE)
    case CFG_GEN_INT_MODULE: {
      if (type != T_ENUM || len != 1) { nack = NACK_BAD_TYPE; return true; }
      if (!intOffered(d[0])) { nack = NACK_OUT_OF_RANGE; return true; }
      g_eeGeneral.internalModule = d[0];
      if (g_model.moduleData[INTERNAL_MODULE].type != d[0]) {   // as the menu: the model's internal module starts afresh
        memclear(&g_model.moduleData[INTERNAL_MODULE], sizeof(ModuleData));
        storageDirty(EE_MODEL);
  #if defined(CROSSFIRE) && defined(USB_SERIAL)
        // EdgeTX: "If USB-VCP was off, set it to CLI to enable passthrough flashing" (stored only; applied at the next boot)
        if (isInternalModuleCrossfire() && serialGetMode(SP_VCP) == UART_MODE_NONE) serialSetMode(SP_VCP, UART_MODE_CLI);
  #endif
      }
      break;
    }
  #if defined(CROSSFIRE)
    case CFG_GEN_INT_BAUD:
      if (type != T_ENUM || len != 1) { nack = NACK_BAD_TYPE; return true; }
      if (!isInternalModuleCrossfire() || d[0] > CROSSFIRE_MAX_INTERNAL_BAUDRATE) { nack = NACK_OUT_OF_RANGE; return true; }
      g_eeGeneral.internalModuleBaudrate = CROSSFIRE_INDEX_TO_STORE(d[0]);
      restartModule(INTERNAL_MODULE);
      break;
  #endif
#endif
#if defined(BLUETOOTH)
    case CFG_GEN_BT_NAME: {
      if (type != T_STR) { nack = NACK_BAD_TYPE; return true; }
      char name[LEN_BLUETOOTH_NAME + 1];
      if (!uehw::nameFromWrite(d, len, LEN_BLUETOOTH_NAME, name)) { nack = NACK_OUT_OF_RANGE; return true; }
      memcpy(g_eeGeneral.bluetoothName, name, LEN_BLUETOOTH_NAME);   // zero-filled: a shorter name replaces a longer one
      break;
    }
#endif
#if defined(EXTERNAL_ANTENNA)
    case CFG_GEN_ANTENNA:
      if (type != T_ENUM || len != 1) { nack = NACK_BAD_TYPE; return true; }
      if (d[0] > ANTENNA_MODE_EXTERNAL - ANTENNA_MODE_INTERNAL) { nack = NACK_OUT_OF_RANGE; return true; }
      {
        // the wire value is the STR_ANTENNA_MODES index; EdgeTX's AntennaModes are signed (INTERNAL = -2 … EXTERNAL = 1)
        const int8_t m = (int8_t)(d[0] + ANTENNA_MODE_INTERNAL);
        // EdgeTX asks before the external antenna is used (onHardwareAntennaSwitchConfirm); the app asked that question
        if (m == ANTENNA_MODE_EXTERNAL ||
            (m == ANTENNA_MODE_PER_MODEL && g_model.moduleData[INTERNAL_MODULE].antennaMode == ANTENNA_MODE_EXTERNAL))
          globalData.externalAntennaEnabled = true;
        g_eeGeneral.antennaMode = m;
      }
      checkExternalAntenna();
      break;
#endif
    default: {
      if (id < CFG_SER_BASE || id >= CFG_SER_BASE + (MAX_SERIAL_PORTS << 4)) return false;
      const uint8_t p = (uint8_t)((id - CFG_SER_BASE) >> 4);
      const etx_serial_port_t* port = portHere(p);
      if (!port) return false;
      if ((id & 0x0F) == SER_MODE) {
        if (type != T_ENUM || len != 1) { nack = NACK_BAD_TYPE; return true; }
        if (!modeOffered(p, d[0])) { nack = NACK_OUT_OF_RANGE; return true; }
        const uint8_t cur = (uint8_t)serialGetMode(p);
        if (cuts(p, SER_MODE, d[0], cur)) { nack = NACK_UNSAFE; return true; }
        if (d[0] == cur) { nack = 0; return true; }   // unchanged: the port is not re-opened
        serialSetMode(p, d[0]);
        serialInit(p, d[0]);
      }
      else if ((id & 0x0F) == SER_POWER && port->set_pwr) {
        if (type != T_BOOL || len != 1) { nack = NACK_BAD_TYPE; return true; }
        if (d[0] > 1) { nack = NACK_OUT_OF_RANGE; return true; }
        if (cuts(p, SER_POWER, d[0], serialGetPower(p) ? 1 : 0)) { nack = NACK_UNSAFE; return true; }
        serialSetPower(p, d[0] != 0);
      }
      else return false;
      break;
    }
  }
  storageDirty(EE_GENERAL);
  nack = 0;
  return true;
}

// A slot this build or this radio has not got: described hidden, so the rows never move (ue_ports.h rowAt).
static bool hidden(RowDef& r, uint16_t id) { mkField(r, id, T_U8, 0, 0, 1, "", "", nullptr, 0, IC_NONE); r.visible = false; return true; }

// The whole of PAGE_RADIO_PORTS, in the menu's order. Labels are EdgeTX's (Internal RF, the ports' names); the app keys on ids.
bool ueCfgPortsRow(uint16_t page, uint16_t idx, RowDef& r, char* buf)
{
  (void)buf;
  if (page != PAGE_RADIO_PORTS) return false;
  ueports::Row w;
  if (!ueports::rowAt(idx, w)) return false;
  switch (w.kind) {
    case ueports::ROW_INT_MODULE: {
#if defined(HARDWARE_INTERNAL_MODULE)
      uint8_t n = 0;
      for (uint8_t t = 0; t < MODULE_TYPE_COUNT; t++) {
        s_opts[t] = intOffered(t) ? STR_MODULE_PROTOCOLS[t] : "";
        if (*s_opts[t]) n = (uint8_t)(t + 1);
      }
      if (!n) return hidden(r, CFG_GEN_INT_MODULE);
      mkField(r, CFG_GEN_INT_MODULE, T_ENUM, 0, n - 1, 1, STR_INTERNALRF, "", s_opts, n, IC_NONE);
      return true;
#else
      return hidden(r, CFG_GEN_INT_MODULE);
#endif
    }
    case ueports::ROW_INT_BAUD:
#if defined(HARDWARE_INTERNAL_MODULE) && defined(CROSSFIRE)
      mkField(r, CFG_GEN_INT_BAUD, T_ENUM, 0, CROSSFIRE_MAX_INTERNAL_BAUDRATE, 1, STR_BAUDRATE, "", STR_CRSF_BAUDRATE,
              (uint8_t)(CROSSFIRE_MAX_INTERNAL_BAUDRATE + 1), IC_NONE);
      r.visible = isInternalModuleCrossfire();
      return true;
#else
      return hidden(r, CFG_GEN_INT_BAUD);
#endif
    case ueports::ROW_BT_NAME:
#if defined(BLUETOOTH)
      mkField(r, CFG_GEN_BT_NAME, T_STR, 0, LEN_BLUETOOTH_NAME, 1, STR_BLUETOOTH, "", nullptr, 0, IC_NONE);
      r.visible = IS_BLUETOOTH_CHIP_PRESENT();
      return true;
#else
      return hidden(r, CFG_GEN_BT_NAME);
#endif
    case ueports::ROW_ANTENNA:
#if defined(EXTERNAL_ANTENNA)
      mkField(r, CFG_GEN_ANTENNA, T_ENUM, 0, ANTENNA_MODE_EXTERNAL - ANTENNA_MODE_INTERNAL, 1, STR_ANTENNA, "", STR_ANTENNA_MODES,
              (uint8_t)(ANTENNA_MODE_EXTERNAL - ANTENNA_MODE_INTERNAL + 1), IC_NONE);
  #if !defined(INTMODULE_ANTSEL_GPIO)
      r.visible = g_eeGeneral.internalModule == MODULE_TYPE_XJT_PXX1;
  #endif
      return true;
#else
      return hidden(r, CFG_GEN_ANTENNA);
#endif
    default: {
      const uint16_t id = (uint16_t)(CFG_SER_BASE + (w.port << 4) + w.field);
      const etx_serial_port_t* port = portHere(w.port);
      if (!port || (w.field == SER_POWER && !port->set_pwr)) return hidden(r, id);
      if (w.field == SER_POWER) { mkField(r, id, T_BOOL, 0, 1, 1, port->name, "", nullptr, 0, IC_NONE); return true; }
      uint8_t n = 0;
      for (uint8_t m = 0; m < UART_MODE_COUNT; m++) {
        s_opts[m] = modeOffered(w.port, m) ? STR_AUX_SERIAL_MODES[m] : "";
        if (*s_opts[m]) n = (uint8_t)(m + 1);
      }
      mkField(r, id, T_ENUM, 0, n - 1, 1, port->name, "", s_opts, n, IC_NONE);
      return true;
    }
  }
}
