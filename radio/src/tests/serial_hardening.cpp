/*
 * Copyright (C) EdgeTX
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * Serial layer hardening (UltraEdge lifecycle review R3, 2026-12-10):
 *  - RX DMA ring lap detection (targets/common/arm/stm32/stm32_dma_ring.h);
 *  - serialInit() tears a port down consumers-first: the mode's callbacks are
 *    cleared before the driver context is freed.
 */

#include "gtests.h"
#include "serial.h"
#include "hal/serial_driver.h"
#include "telemetry/telemetry.h"
#include "targets/common/arm/stm32/stm32_dma_ring.h"

// ---- RX DMA ring lap detection -------------------------------------------------------------------------------------

static constexpr uint32_t LEN = 2048;

TEST(SerialDmaRing, NormalTrafficIsNotALap)
{
  stm32_dma_ring_track t;
  stm32_dma_ring_reset(&t, 0);
  // 100 bytes in, reader at 0
  EXPECT_FALSE(stm32_dma_ring_lapped(&t, 100, 0, LEN, false, false));
  // reader consumed to 100, writer crossed the half mark (HT set and explained)
  EXPECT_FALSE(stm32_dma_ring_lapped(&t, 1100, 100, LEN, false, true));
  // writer wraps past the end (TC set and explained), reader at 1100
  EXPECT_FALSE(stm32_dma_ring_lapped(&t, 50, 1100, LEN, true, false));
  EXPECT_EQ(0u, t.overruns);
}

TEST(SerialDmaRing, WriterReachingUnreadDataIsALap)
{
  stm32_dma_ring_track t;
  stm32_dma_ring_reset(&t, 0);
  EXPECT_FALSE(stm32_dma_ring_lapped(&t, 1500, 0, LEN, false, true));
  // reader still at 0, writer moved another 600: 1500 unread + 600 new >= 2048
  EXPECT_TRUE(stm32_dma_ring_lapped(&t, 52, 0, LEN, true, false));
  EXPECT_EQ(1u, t.overruns);
}

TEST(SerialDmaRing, ExactFullLapIsSeenThroughTheFlags)
{
  stm32_dma_ring_track t;
  stm32_dma_ring_reset(&t, 300);
  // the writer came back to exactly the same index: no visible movement, but
  // both boundaries were crossed (TC and HT set) -> a full lap went by
  EXPECT_TRUE(stm32_dma_ring_lapped(&t, 300, 300, LEN, true, true));
  // one boundary flag the span can't explain is enough
  stm32_dma_ring_reset(&t, 100);
  EXPECT_TRUE(stm32_dma_ring_lapped(&t, 200, 100, LEN, true, false));
  stm32_dma_ring_reset(&t, 1100);
  EXPECT_TRUE(stm32_dma_ring_lapped(&t, 1200, 1100, LEN, false, true));
}

TEST(SerialDmaRing, FlagsExplainedBySpanAcrossTheEnd)
{
  stm32_dma_ring_track t;
  stm32_dma_ring_reset(&t, 2000);
  // 2000 -> 30: crossed 0 (TC), not the half mark
  EXPECT_FALSE(stm32_dma_ring_lapped(&t, 30, 2000, LEN, true, false));
  // 1000 -> 1030 after the reader caught up: crossed the half mark (HT)
  stm32_dma_ring_reset(&t, 1000);
  EXPECT_FALSE(stm32_dma_ring_lapped(&t, 1030, 1000, LEN, false, true));
}

// ---- serialInit teardown order -------------------------------------------------------------------------------------

#if MAX_AUX_SERIAL > 0
extern etx_serial_port_t* serialPorts[MAX_AUX_SERIAL];

namespace {
int fakeCtx = 0;
bool deinitCalled = false;
bool mirrorAttachedAtDeinit = true;

void* fakeInit(void*, const etx_serial_init*) { return &fakeCtx; }
void fakeDeinit(void*)
{
  deinitCalled = true;
  mirrorAttachedAtDeinit = telemetryMirrorAttached();
}
void fakeSendByte(void*, uint8_t) {}

const etx_serial_driver_t fakeDriver = {
  .init = fakeInit,
  .deinit = fakeDeinit,
  .sendByte = fakeSendByte,
};
etx_serial_port_t fakePort = {"FAKE", &fakeDriver, nullptr, nullptr};
}  // namespace

TEST(SerialTeardown, CallbacksClearedBeforeTheDriverContextIsFreed)
{
  auto saved = serialPorts[SP_AUX1];
  serialPorts[SP_AUX1] = &fakePort;

  serialInit(SP_AUX1, UART_MODE_TELEMETRY_MIRROR);
  ASSERT_TRUE(telemetryMirrorAttached()) << "mirror consumer attached to the fake port";

  deinitCalled = false;
  mirrorAttachedAtDeinit = true;
  serialInit(SP_AUX1, UART_MODE_NONE);  // tears the port down
  EXPECT_TRUE(deinitCalled);
  EXPECT_FALSE(mirrorAttachedAtDeinit) << "the consumer still held the context while the driver freed it";
  EXPECT_FALSE(telemetryMirrorAttached());

  serialPorts[SP_AUX1] = saved;
}
#endif
