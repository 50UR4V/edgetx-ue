// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (f): the pure parts of the ports page (ue_cfg_ports.cpp), host-tested in ue_ports_test.cpp.
// No EdgeTX headers: the firmware passes in what it reads from the radio.
#pragma once

#include <stdint.h>

namespace ueports {

// EdgeTX's serial port numbers (dataconstants.h SP_AUX1, SP_AUX2, SP_VCP; pinned by static_asserts in ue_cfg_ports.cpp).
enum Port : uint8_t { PORT_AUX1 = 0, PORT_AUX2 = 1, PORT_VCP = 2, PORT_COUNT = 3 };
enum PortField : uint8_t { FIELD_MODE = 0, FIELD_POWER = 1, PORT_FIELDS = 2 };   // = protocol SerSub

// ---- PAGE_RADIO_PORTS row layout ------------------------------------------------------------------------------------------
// EdgeTX's Hardware menu order (stdlcd radio_hardware.cpp): the internal module (type, baud rate), Bluetooth (name), the
// antenna, then each serial port (mode, power). Every slot always exists; one this build or this radio has not got is
// described hidden, so a write never moves the rows.
enum RowKind : uint8_t { ROW_INT_MODULE, ROW_INT_BAUD, ROW_BT_NAME, ROW_ANTENNA, ROW_PORT };
constexpr uint8_t FIXED_ROWS = 4;
struct Row { uint8_t kind, port, field; };

inline bool rowAt(uint16_t idx, Row& r)
{
  if (idx < FIXED_ROWS) { r = {(uint8_t)idx, 0, 0}; return true; }
  idx = (uint16_t)(idx - FIXED_ROWS);
  if (idx < (uint16_t)PORT_COUNT * PORT_FIELDS) { r = {ROW_PORT, (uint8_t)(idx / PORT_FIELDS), (uint8_t)(idx % PORT_FIELDS)}; return true; }
  return false;
}

// ---- Cut-the-link rule (COMPANION-GAPS-PLAN.md §1) ------------------------------------------------------------------------
// A write that would take away the port the app is talking over is refused (NACK_UNSAFE): the ACK could not get back and
// the pilot would lose the app with no word why. The firmware knows its route:
//   usbSerialUp   the companion holds the USB serial (CDC) receive path. EdgeTX's serialInit(SP_VCP, …) hands that path
//                 to the new mode (usbd_cdc.cpp setReceiveCb), whatever it is, so ANY VCP mode change cuts a USB session.
//   viaAuxSerial  the companion talks over a serial port in UltraEdge mode (the AUX wireless link: an ESP32-C3 on AUX1, or
//                 an AUXMOD radio's internal C3, which is AUX1 on the BT module's UART). Not the bay route: the bay is no serial port.
//   linkPort      that port (EdgeTX serialGetModePort(UART_MODE_ULTRAEDGE)), or -1.
// On that port a mode change (UltraEdge is the only mode the link runs in) or switching its power off cuts the link.
// The internal module type never does: the internal module has its own line (QX7: XJT on TIM1 CH3/PA10, the C3 on USART3).
// An unchanged value is never a cut (nothing is written).
struct Link { bool usbSerialUp; bool viaAuxSerial; int8_t linkPort; };

inline bool cutsLink(uint8_t port, uint8_t field, uint8_t value, uint8_t current, const Link& l)
{
  if (value == current) return false;
  if (port == PORT_VCP && field == FIELD_MODE && l.usbSerialUp) return true;
  if (l.viaAuxSerial && l.linkPort >= 0 && port == (uint8_t)l.linkPort)
    return field == FIELD_MODE || (field == FIELD_POWER && value == 0);
  return false;
}

}  // namespace ueports
