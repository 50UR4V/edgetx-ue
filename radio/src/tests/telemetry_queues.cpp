/*
 * Copyright (C) EdgeTX
 *
 * Based on code named
 *   opentx - https://github.com/opentx/opentx
 *   th9x - http://code.google.com/p/th9x
 *   er9x - http://code.google.com/p/er9x
 *   gruvin9x - http://code.google.com/p/gruvin9x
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

#include "gtests.h"
#include "telemetry/telemetry.h"

// The raw telemetry queue registry works whether or not Lua is built.
TEST(TelemetryQueues, registeredQueueGetsFramesUntilDeregistered)
{
  static TelemetryQueue queue;
  static bool init = false;
  if (!init) {
    telemetryQueuesInit();
    init = true;
  }
  queue.clear();

  uint8_t frame[] = {0x14, 0x01, 0x02, 0x03};

  // nobody registered: nothing arrives
  pushTelemetryDataToQueues(frame, sizeof(frame));
  EXPECT_EQ(queue.size(), 0u);

  registerTelemetryQueue(&queue);
  pushTelemetryDataToQueues(frame, sizeof(frame));
  ASSERT_EQ(queue.size(), sizeof(frame));
  uint8_t b = 0;
  ASSERT_TRUE(queue.pop(b));
  EXPECT_EQ(b, 0x14);
  queue.clear();

  // deregistering leaves the queue alone and stops the frames
  deregisterTelemetryQueue(&queue);
  pushTelemetryDataToQueues(frame, sizeof(frame));
  EXPECT_EQ(queue.size(), 0u);
}
