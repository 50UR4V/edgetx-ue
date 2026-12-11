// SPDX-License-Identifier: GPL-2.0-only
// Host test for the ports page's pure parts (ue_ports.h, R-COMPANION-GAPS f). Not compiled into the firmware.
//   c++ -std=c++17 -Wall -Wextra -o /tmp/ue_ports_test ue_ports_test.cpp && /tmp/ue_ports_test
#include "ue_ports.h"
#include <cstdio>
using namespace ueports;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static void layout()
{
  Row r{};
  CHECK(rowAt(0, r) && r.kind == ROW_INT_MODULE);
  CHECK(rowAt(1, r) && r.kind == ROW_INT_BAUD);
  CHECK(rowAt(2, r) && r.kind == ROW_BT_NAME);
  CHECK(rowAt(3, r) && r.kind == ROW_ANTENNA);
  CHECK(rowAt(4, r) && r.kind == ROW_PORT && r.port == PORT_AUX1 && r.field == FIELD_MODE);
  CHECK(rowAt(5, r) && r.kind == ROW_PORT && r.port == PORT_AUX1 && r.field == FIELD_POWER);
  CHECK(rowAt(6, r) && r.kind == ROW_PORT && r.port == PORT_AUX2 && r.field == FIELD_MODE);
  CHECK(rowAt(8, r) && r.kind == ROW_PORT && r.port == PORT_VCP && r.field == FIELD_MODE);
  CHECK(rowAt(9, r) && r.kind == ROW_PORT && r.port == PORT_VCP && r.field == FIELD_POWER);
  CHECK(!rowAt(10, r));
  uint16_t n = 0; while (rowAt(n, r)) n++;
  CHECK(n == FIXED_ROWS + PORT_COUNT * PORT_FIELDS);
}

// mode numbers as EdgeTX's UART_MODE_*: 0 None, 6 CLI, 11 UltraEdge (only their being different matters here)
static const uint8_t NONE = 0, CLI = 6, UE = 11;

static void usbSession()
{
  const Link usb{true, false, -1};
  CHECK(cutsLink(PORT_VCP, FIELD_MODE, CLI, NONE, usb));    // the new mode takes the USB receive path
  CHECK(cutsLink(PORT_VCP, FIELD_MODE, NONE, CLI, usb));    // and so does None (the port is re-initialised)
  CHECK(!cutsLink(PORT_VCP, FIELD_MODE, CLI, CLI, usb));    // unchanged: nothing written
  CHECK(!cutsLink(PORT_AUX1, FIELD_MODE, UE, NONE, usb));   // another port: the app asks first (confirm), the radio lets it
  CHECK(!cutsLink(PORT_AUX1, FIELD_POWER, 0, 1, usb));
  CHECK(!cutsLink(PORT_AUX2, FIELD_MODE, NONE, UE, usb));   // the wireless port off while the app is on USB: fine
  // USB plugged in serial mode while the app talks wirelessly: VCP still holds the radio's USB session
  const Link both{true, true, PORT_AUX1};
  CHECK(cutsLink(PORT_VCP, FIELD_MODE, CLI, NONE, both));
}

static void auxSession()
{
  const Link aux1{false, true, PORT_AUX1};
  CHECK(cutsLink(PORT_AUX1, FIELD_MODE, NONE, UE, aux1));   // the link's own port to another mode
  CHECK(cutsLink(PORT_AUX1, FIELD_MODE, CLI, UE, aux1));
  CHECK(cutsLink(PORT_AUX1, FIELD_POWER, 0, 1, aux1));      // its power off: the module goes dark
  CHECK(!cutsLink(PORT_AUX1, FIELD_POWER, 1, 0, aux1));     // power on never cuts
  CHECK(!cutsLink(PORT_AUX1, FIELD_MODE, UE, UE, aux1));
  CHECK(!cutsLink(PORT_AUX2, FIELD_MODE, CLI, NONE, aux1)); // another port
  CHECK(!cutsLink(PORT_VCP, FIELD_MODE, CLI, NONE, aux1));  // USB not up: VCP is free
  // the link on AUX2 (a radio whose UltraEdge port is AUX2)
  const Link aux2{false, true, PORT_AUX2};
  CHECK(cutsLink(PORT_AUX2, FIELD_MODE, NONE, UE, aux2));
  CHECK(!cutsLink(PORT_AUX1, FIELD_MODE, NONE, CLI, aux2));
  // the module bay route (no serial port carries the link) and a radio without the AUX link: no serial port is the link
  const Link bay{false, false, PORT_AUX1};
  CHECK(!cutsLink(PORT_AUX1, FIELD_MODE, NONE, UE, bay));
  const Link none{false, true, -1};
  CHECK(!cutsLink(PORT_AUX1, FIELD_MODE, NONE, UE, none));
}

int main()
{
  layout(); usbSession(); auxSession();
  if (fails) { std::printf("%d failed\n", fails); return 1; }
  std::printf("all passed\n");
  return 0;
}
