/*
 * Copyright (C) EdgeTX
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

// UltraEdge link-layer lifecycle (R1/R2, LIFECYCLE-REVIEW-2026-12-10): the QX7 AUXMOD boot hang. A module on AUX1 in
// UltraEdge mode, powered with the radio, sends from power-up (its own boot output, or garbage at the wrong baud).
// The radio must boot to a flyable state without the link layer, open the port only after boot plus a settle time,
// keep its menus task responsive while the peer floods, and stop and restart the layer cleanly.
// Built only into an UltraEdge AUX-link test build:
//   TAG=uelink FLAGS="-DUSB_COMPANION=ON -DUE_USBNET=OFF -DUE_AUXLINK=ON -DUE_BAYLINK=OFF" (see the UltraEdge 3.x notes) x9dp

#include "e2e.h"

#if defined(USB_COMPANION) && defined(UE_AUXLINK) && (defined(AUX_SERIAL) || defined(AUX2_SERIAL))

#include "serial.h"
#include "os/time.h"

#include <atomic>
#include <chrono>
#include <thread>

uint8_t ueTestLifeState();
bool ueTestCompanionActive();
uint32_t ueTestRxBudgetHits();
uint32_t ueTestAuxRxBytes();
void ueStop();
void simuAuxSerialReceive(uint8_t port_nr, const uint8_t* data, uint32_t len);

// The simulator has no USB serial (the gtests stub it the same way): no cable plugged in.
void usbSerialPutc(void*, uint8_t) {}
bool usbStarted() { return false; }
void usbStop() {}
uint32_t usbSerialFreeSpace() { return 4096; }
void usbSerialSetReceiveDataCb(void*, void (*)(uint8_t*, uint32_t)) {}
void (*usbSerialGetReceiveDataCb(void))(uint8_t*, uint32_t) { return nullptr; }

enum { LIFE_OFF = 0, LIFE_WAIT_BOOT, LIFE_STARTING, LIFE_RUNNING, LIFE_STOPPING };

static std::atomic<bool> floodOn{false};
static std::atomic<uint32_t> floodBytes{0};

// The radio's defaults, before it uses them: AUX1 in UltraEdge mode, as on a radio whose pilot set it up.
void simuAfterDefaultSettings()
{
  if (floodOn) serialSetMode(SP_AUX1, UART_MODE_ULTRAEDGE);
}

void e2eUeFloodStart()
{
  floodOn = true;
  // The peer: 64 bytes of garbage (no companion frame ever decodes from it) every millisecond, from power-up.
  std::thread([]() {
    uint8_t g[64];
    uint32_t x = 0x12345678;
    for (;;) {
      for (auto& b : g) { x = x * 1103515245u + 12345u; b = (uint8_t)(x >> 16); if (b == 0x7E) b = 0x55; }
      simuAuxSerialReceive(SP_AUX1, g, sizeof(g));
      floodBytes += sizeof(g);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }).detach();
}

static bool auxOpen()
{
  void* ctx = nullptr;
  const etx_serial_driver_t* drv = nullptr;
  return serialGetPortCtx(SP_AUX1, &ctx, &drv);
}

// The menus task still runs: a call queued on it returns. Bounded drains leave it room between companion ticks.
static bool menusResponsive()
{
  std::atomic<bool> ran{false};
  std::thread t([&]() { e2eOnMenusTask([&]() { ran = true; }); });
  bool ok = e2eWaitFor([&]() { return ran.load(); }, 2000);
  t.detach();
  return ok;
}

E2E_SCENARIO_BOOT(ue_aux_flood_boot, E2E_BOOT_UE_AUX_FLOOD)
{
  // 1. Booted while the peer floods; the radio flies; the link layer hasn't started and its port is closed.
  E2E_CHECK(floodBytes.load() > 0);
  E2E_CHECK(mixerTaskRunning());
  E2E_CHECK(serialGetMode(SP_AUX1) == UART_MODE_ULTRAEDGE);
  E2E_CHECK(ueTestLifeState() != LIFE_RUNNING);
  E2E_CHECK(!auxOpen());

  // 2. The port opens only once the layer runs: sample both until it does (bounded), never open before.
  bool openEarly = false;
  uint32_t t0 = time_get_ms();
  bool running = e2eWaitFor([&]() {
    if (auxOpen() && ueTestLifeState() < LIFE_STARTING) openEarly = true;
    return ueTestLifeState() == LIFE_RUNNING;
  }, 10000);
  E2E_CHECK(running);
  E2E_CHECK(!openEarly);
  E2E_CHECK(auxOpen());
  (void)t0;

  // 3. The peer keeps flooding: the drains are bounded, the menus task stays responsive, nothing attaches.
  uint32_t rx0 = ueTestAuxRxBytes();
  for (int i = 0; i < 10; i++) {
    E2E_CHECK(menusResponsive());
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  E2E_CHECK(ueTestAuxRxBytes() > rx0);   // the companion does read the port
  E2E_CHECK(!ueTestCompanionActive());   // garbage never takes over the link
  E2E_CHECK(mixerTaskRunning());

  // 4. Stop (edgeTxClose path): the port closes; the layer comes back by itself after the settle time.
  e2eOnMenusTask([]() { ueStop(); });
  E2E_CHECK(!auxOpen());
  E2E_CHECK(ueTestLifeState() != LIFE_RUNNING);
  E2E_CHECK(e2eWaitFor([]() { return ueTestLifeState() == LIFE_RUNNING && auxOpen(); }, 10000));
  E2E_CHECK(menusResponsive());
}

// The same radio without a peer: the layer still starts after boot and the port opens, with nothing to read.
E2E_SCENARIO(ue_aux_quiet_boot)
{
  E2E_CHECK(mixerTaskRunning());
  E2E_CHECK(!auxOpen());   // AUX1 is in its default mode here: nothing to open
  E2E_CHECK(e2eWaitFor([]() { return ueTestLifeState() == LIFE_RUNNING; }, 10000));
  E2E_CHECK(!auxOpen());   // running, but no port in UltraEdge mode
  E2E_CHECK(menusResponsive());
}

#endif
