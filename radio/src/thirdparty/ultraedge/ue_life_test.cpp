// SPDX-License-Identifier: GPL-2.0-only
// Host test for the link-layer lifecycle (ue_life.h, R1 of LIFECYCLE-REVIEW-2026-12-10). Not compiled into firmware.
#include "ue_life.h"
#include <cstdio>
using namespace uelife;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

int main()
{
  // 1. Nothing happens before the radio has booted, however long it takes.
  {
    Life l;
    for (uint32_t t = 0; t < 60000; t += 10) CHECK(l.step(t, false) == NONE);
    CHECK(l.st == OFF && !l.running());
  }
  // 2. Booted: wait SETTLE_MS on the real clock, then OPEN once, then RUNNING.
  {
    Life l; l.booted = true;
    CHECK(l.step(1000, false) == NONE && l.st == WAIT_BOOT);
    CHECK(l.step(1000 + SETTLE_MS - 1, false) == NONE && l.st == WAIT_BOOT);
    CHECK(l.step(1000 + SETTLE_MS, false) == OPEN && l.st == STARTING && !l.running());
    CHECK(l.step(1000 + SETTLE_MS + 10, false) == NONE && l.running());
    for (uint32_t t = 0; t < 1000; t += 10) CHECK(l.step(5000 + t, false) == NONE && l.running());   // no repeat OPEN
  }
  // 3. A slow pass (the menus task held up) still opens once the time has passed, not a fixed number of passes.
  {
    Life l; l.booted = true;
    l.step(0, false);
    CHECK(l.step(60000, false) == OPEN);
  }
  // 4. Blocked (USB storage) while running: CLOSE, then OFF; unblocked: WAIT_BOOT again, OPEN after the settle time.
  {
    Life l; l.booted = true;
    l.step(0, false); l.step(SETTLE_MS, false); l.step(SETTLE_MS + 10, false);
    CHECK(l.running());
    CHECK(l.step(9000, true) == CLOSE && l.st == STOPPING);
    CHECK(l.step(9010, true) == NONE && l.st == OFF);
    for (uint32_t t = 9020; t < 20000; t += 10) CHECK(l.step(t, true) == NONE && l.st == OFF);
    CHECK(l.step(20000, false) == NONE && l.st == WAIT_BOOT);
    CHECK(l.step(20000 + SETTLE_MS - 1, false) == NONE);
    CHECK(l.step(20000 + SETTLE_MS, false) == OPEN);
  }
  // 5. Blocked during WAIT_BOOT: back to OFF with nothing to close; the settle time restarts afterwards.
  {
    Life l; l.booted = true;
    l.step(0, false);
    CHECK(l.step(500, true) == NONE && l.st == OFF);
    CHECK(l.step(600, false) == NONE && l.st == WAIT_BOOT && l.since == 600);
    CHECK(l.step(600 + SETTLE_MS - 1, false) == NONE);
  }
  // 6. Blocked on the pass right after OPEN: CLOSE (the port was just opened).
  {
    Life l; l.booted = true;
    l.step(0, false);
    CHECK(l.step(SETTLE_MS, false) == OPEN);
    CHECK(l.step(SETTLE_MS + 10, true) == CLOSE && l.st == STOPPING);
  }
  // 7. stop() (edgeTxClose): CLOSE only when something may be open; always OFF.
  {
    Life a; CHECK(a.stop() == NONE && a.st == OFF);
    Life b; b.booted = true; b.step(0, false); CHECK(b.stop() == NONE && b.st == OFF);              // WAIT_BOOT
    Life c; c.booted = true; c.step(0, false); c.step(SETTLE_MS, false); CHECK(c.stop() == CLOSE);  // STARTING
    Life d; d.booted = true; d.step(0, false); d.step(SETTLE_MS, false); d.step(SETTLE_MS + 1, false);
    CHECK(d.running() && d.stop() == CLOSE && d.st == OFF && !d.running());
    CHECK(d.stop() == NONE);   // twice: nothing left to close
  }
  // 8. After stop() for USB storage, the layer comes back by itself once the block ends (edgeTxResume path).
  {
    Life l; l.booted = true;
    l.step(0, false); l.step(SETTLE_MS, false); l.step(SETTLE_MS + 1, false);
    CHECK(l.stop() == CLOSE);
    CHECK(l.step(30000, true) == NONE && l.st == OFF);     // still in storage mode
    CHECK(l.step(40000, false) == NONE && l.st == WAIT_BOOT);
    CHECK(l.step(40000 + SETTLE_MS, false) == OPEN);
  }
  // 9. The clock wraps (49.7 days): the settle time still holds.
  {
    Life l; l.booted = true;
    l.step(0xFFFFFF00u, false);
    CHECK(l.step(0xFFFFFF00u + 100u, false) == NONE);
    CHECK(l.step((uint32_t)(0xFFFFFF00u + SETTLE_MS), false) == OPEN);
  }

  // 10. Safe mode (R4): booted, never blocked, the clock runs: nothing ever opens; stop() has nothing to close.
  {
    Life l; l.booted = true; l.safe = true;
    for (uint32_t t = 0; t < 120000; t += 10) CHECK(l.step(t, false) == NONE && l.st == OFF && !l.running());
    CHECK(l.stop() == NONE);
  }

  if (fails) { std::printf("%d failure(s)\n", fails); return 1; }
  std::printf("ue_life_test: all passed\n");
  return 0;
}
