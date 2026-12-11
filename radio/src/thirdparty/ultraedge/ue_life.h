// SPDX-License-Identifier: GPL-2.0-only
// R1 (LIFECYCLE-REVIEW-2026-12-10, owner "the same principles throughout the lifecycle: boot, usage, shutdown"): the
// UltraEdge link layer's lifecycle, as one state machine owned by the menus task.
//
//   OFF -> WAIT_BOOT -> STARTING -> RUNNING -> STOPPING -> OFF
//
// - The radio boots to a flyable state (settings, model, checks, mixer, pulses, watchdog) with the link layer OFF:
//   initSerialPorts() leaves a port in UltraEdge mode closed, the companion tick doesn't run, the bay isn't claimed.
// - The first menus-task pass after edgeTxInit() (mixer running, watchdog armed) marks the radio booted. The layer
//   then waits SETTLE_MS on the real clock, long enough for a module powered at the same moment to finish its own
//   boot output, before STARTING opens the route's port(s) with an empty receive buffer.
// - Safe mode (R4, the core's boot watchdog: three resets in boot in a row): ueSafeModeBoot() sets `safe` before the
//   serial ports open and the layer stays OFF for the whole boot; the next power-on starts normally.
// - "Blocked" (USB storage mode) or stop() (edgeTxClose: power-off, USB storage) closes everything; when the block
//   ends the layer starts again from WAIT_BOOT.
// Pure decisions, no EdgeTX headers: host-tested in ue_life_test.cpp; companion_emit.cpp carries out the actions.
#pragma once
#include <stdint.h>

namespace uelife {

enum State : uint8_t { OFF = 0, WAIT_BOOT, STARTING, RUNNING, STOPPING };
enum Action : uint8_t { NONE = 0, OPEN, CLOSE };

// Long enough for an ESP32-C3 powered with the radio to finish its ROM and app boot output (about 0.3-0.5 s), with
// margin. The link isn't needed in the first seconds of a flight session.
static const uint32_t SETTLE_MS = 1500;

struct Life {
  State st = OFF;
  bool booted = false;   // the radio finished booting (set by the first menus-task pass); never cleared
  bool safe = false;     // safe-mode boot (R4: repeated watchdog resets in boot): the layer stays OFF for this boot
  uint32_t since = 0;    // when WAIT_BOOT began

  // Every menus-task pass. Returns what the caller must do now.
  Action step(uint32_t now, bool blocked)
  {
    if (safe) { st = OFF; return NONE; }   // R4 safe mode: nothing of the link layer this boot
    switch (st) {
      case OFF:
        if (booted && !blocked) { st = WAIT_BOOT; since = now; }
        return NONE;
      case WAIT_BOOT:
        if (blocked) { st = OFF; return NONE; }
        if ((uint32_t)(now - since) >= SETTLE_MS) { st = STARTING; return OPEN; }
        return NONE;
      case STARTING:   // the OPEN of the previous pass is done
        if (blocked) { st = STOPPING; return CLOSE; }
        st = RUNNING;
        return NONE;
      case RUNNING:
        if (blocked) { st = STOPPING; return CLOSE; }
        return NONE;
      case STOPPING:   // the CLOSE of the previous pass is done
        st = OFF;
        return NONE;
    }
    return NONE;
  }

  // edgeTxClose (power-off, USB storage): stop now, from any state. CLOSE when something may be open.
  Action stop()
  {
    const bool open = (st == STARTING || st == RUNNING);
    st = OFF;
    return open ? CLOSE : NONE;
  }

  bool running() const { return st == RUNNING; }
};

}  // namespace uelife
