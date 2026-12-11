/*
 * Copyright (C) EdgeTX
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

// The lifecycle record (lifecycle_record.h): what a boot makes of the stage
// the last one left, the boot-loop count, safe mode, and the liveness rule.

#include "gtests.h"
#include "lifecycle_record.h"

using namespace lifecycle;

TEST(Lifecycle, recordRoundTrips)
{
  uint32_t r = encode(STAGE_SERIAL_PORTS, 2);
  EXPECT_TRUE(valid(r));
  EXPECT_EQ(STAGE_SERIAL_PORTS, stageOf(r));
  EXPECT_EQ(2, bootResetsOf(r));
  EXPECT_FALSE(valid(0));
  EXPECT_FALSE(valid(0xFFFFFFFF));
  EXPECT_FALSE(valid(0x48454C44));  // the checks-hold word is not a lifecycle record
}

TEST(Lifecycle, noRecordMeansTheOldBehaviour)
{
  for (uint32_t junk : {0u, 0xFFFFFFFFu, 0x12345678u}) {
    for (bool wdg : {false, true}) {
      BootVerdict v = onBoot(junk, wdg);
      EXPECT_EQ(STAGE_NONE, v.lastStage);
      EXPECT_FALSE(v.stoppedInBoot);
      EXPECT_FALSE(v.safeMode);
      EXPECT_EQ(0, v.bootResets);
    }
  }
}

TEST(Lifecycle, aResetInBootIsNotARestartInFlight)
{
  BootVerdict v = onBoot(encode(STAGE_SERIAL_PORTS, 0), true);
  EXPECT_TRUE(v.watchdogReset);
  EXPECT_TRUE(v.stoppedInBoot);
  EXPECT_EQ(STAGE_SERIAL_PORTS, v.lastStage);
  EXPECT_EQ(1, v.bootResets);
  EXPECT_FALSE(v.safeMode);

  // in flight: the RF was on, the radio must come back transmitting
  v = onBoot(encode(STAGE_RUN, 0), true);
  EXPECT_FALSE(v.stoppedInBoot);
  EXPECT_EQ(0, v.bootResets);
  EXPECT_EQ(STAGE_RUN, v.lastStage);

  // a stalled screen task (RF off) or a shutdown is not a boot either
  EXPECT_FALSE(onBoot(encode(STAGE_UI_STALLED, 0), true).stoppedInBoot);
  EXPECT_FALSE(onBoot(encode(STAGE_SHUTDOWN, 0), true).stoppedInBoot);
}

TEST(Lifecycle, aPowerCycleIsNotAReset)
{
  // the record outlives power off on the RTC battery: a pilot switching the
  // radio off and on again starts afresh
  BootVerdict v = onBoot(encode(STAGE_SERIAL_PORTS, 2), false);
  EXPECT_FALSE(v.watchdogReset);
  EXPECT_FALSE(v.stoppedInBoot);
  EXPECT_FALSE(v.safeMode);
  EXPECT_EQ(0, v.bootResets);
}

TEST(Lifecycle, repeatedStopsInBootGiveSafeMode)
{
  uint32_t r = encode(STAGE_POWER_ON, 0);
  uint8_t n = 0;
  for (int boot = 1; boot <= SAFE_MODE_AFTER + 1; boot++) {
    BootVerdict v = onBoot(r, true);
    EXPECT_EQ(boot, v.bootResets);
    EXPECT_EQ(boot >= SAFE_MODE_AFTER, v.safeMode);
    n = v.bootResets;
    r = encode(STAGE_SERIAL_PORTS, n);  // the next boot stops again
  }
  // once the main loop runs the count starts again
  BootVerdict v = onBoot(encode(STAGE_RUN, 0), true);
  EXPECT_FALSE(v.safeMode);
  EXPECT_EQ(0, v.bootResets);
  // and the count saturates
  EXPECT_EQ(0xFF, onBoot(encode(STAGE_POWER_ON, 0xFF), true).bootResets);
}

TEST(Lifecycle, everyBootStageHasANameAndABudget)
{
  for (uint8_t s = STAGE_POWER_ON; s <= STAGE_BOOT_LAST; s++) {
    EXPECT_TRUE(isBootStage(s));
    EXPECT_STRNE("unknown", stageName(s));
    EXPECT_GE(stageBudget(s), 500);   // never shorter than 5 s
    EXPECT_LE(stageBudget(s), 1500);  // the watchdog suspend counter is 10 ms ticks
  }
  EXPECT_FALSE(isBootStage(STAGE_NONE));
  EXPECT_FALSE(isBootStage(STAGE_RUN));
  EXPECT_STRNE("unknown", stageName(STAGE_RUN));
  EXPECT_STRNE("unknown", stageName(STAGE_UI_STALLED));
}

TEST(Lifecycle, aStalledScreenTaskNeverResetsARadioThatTransmits)
{
  const uint32_t late = MENUS_LIVENESS_MS + 1;
  EXPECT_EQ(LIVE_FEED, liveness(false, false, late, false));   // boot: not this rule's job
  EXPECT_EQ(LIVE_FEED, liveness(true, true, late, false));     // shutting down on purpose
  EXPECT_EQ(LIVE_FEED, liveness(true, false, 0, false));
  EXPECT_EQ(LIVE_FEED, liveness(true, false, MENUS_LIVENESS_MS - 1, false));
  EXPECT_EQ(LIVE_STALL, liveness(true, false, late, false));   // RF off: restart
  EXPECT_EQ(LIVE_FEED, liveness(true, false, late, true));     // RF on: keep flying
  EXPECT_GE(MENUS_LIVENESS_MS, 10000u);                        // generous
}
