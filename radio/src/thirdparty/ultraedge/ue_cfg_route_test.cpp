// SPDX-License-Identifier: GPL-2.0-only
// Host test for the R-COMPANION-GAPS id routing (ue_cfg_route.h). Not compiled into the firmware.
//   c++ -std=c++17 -Wall -Wextra -o /tmp/ue_cfg_route_test ue_cfg_route_test.cpp && /tmp/ue_cfg_route_test
#include "ue_cfg_route.h"
#include <cstdio>
#include <initializer_list>

using namespace ultraedge;
using namespace uecfg;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static Area a(uint16_t id, uint16_t sensors = 60) { return areaOf(id, 2, sensors); }

int main()
{
  // the reserved scalars, each to its own area
  for (uint16_t id = 74; id <= 76; id++) CHECK(a(id) == AREA_CHECKLIST);
  CHECK(a(CFG_FS_SET_ALL) == AREA_FAILSAFE);
  for (uint16_t id = 78; id <= 82; id++) CHECK(a(id) == AREA_RADIO);
  for (uint16_t id = 83; id <= 86; id++) CHECK(a(id) == AREA_PORTS);
  for (uint16_t id = 87; id <= 95; id++) CHECK(a(id) == AREA_RESERVED);
  // the fields that existed before stay with the core handlers
  for (uint16_t id : {(uint16_t)CFG_MODEL_NAME, (uint16_t)CFG_GEN_AUX1_MODE, (uint16_t)CFG_GEN_RTC_NOW, (uint16_t)96,
                      (uint16_t)CFG_OUT_BASE, (uint16_t)CFG_INPUT_BASE, (uint16_t)CFG_SWNAME_BASE, (uint16_t)CFG_TRN_BASE,
                      (uint16_t)(CFG_TRN_BASE | 0x12), (uint16_t)CFG_PRE_SW_BASE, (uint16_t)CFG_PRE_POT_BASE})
    CHECK(a(id) == AREA_CORE);
  // module fields: 0-3 core, 4-15 the module area, only for this build's modules
  for (uint8_t m = 0; m < 2; m++)
    for (uint8_t sub = 0; sub < 16; sub++)
      CHECK(a((uint16_t)(CFG_MOD_BASE | (m << 4) | sub)) == (sub >= MOD_PROTO ? AREA_MODULE : AREA_CORE));
  CHECK(areaOf((uint16_t)(CFG_MOD_BASE | 0x10 | MOD_PROTO), 1, 60) == AREA_RESERVED);   // a radio with one module
  CHECK(a((uint16_t)(CFG_MOD_BASE + 0x20)) == AREA_RESERVED);
  CHECK(a(0xB0FF) == AREA_RESERVED);
  // the new families, whole span each
  for (uint32_t id = 0xB100; id < 0xB200; id++) CHECK(a((uint16_t)id) == AREA_FAILSAFE);
  for (uint32_t id = 0xB200; id < 0xB300; id++) CHECK(a((uint16_t)id) == AREA_RESERVED);
  for (uint32_t id = 0xB300; id < 0xB400; id++) CHECK(a((uint16_t)id) == AREA_PORTS);
  for (uint32_t id = 0xB400; id < 0xBA00; id++) CHECK(a((uint16_t)id) == AREA_HW);
  for (uint32_t id = 0xBA00; id < 0xC000; id++) CHECK(a((uint16_t)id) == AREA_RESERVED);
  // nothing of the new block reaches the trainer: the first trainer id is core again
  CHECK(a(0xBFFF) == AREA_RESERVED && a(0xC000) == AREA_CORE);
  // sensors: TeSub 3-20 to the sensor area; 0-2 and the summary row stay core; past the last sensor nothing aliases teGet
  for (uint16_t s : {0, 1, 59})
    for (uint8_t sub = 0; sub < ITEM_STRIDE; sub++) {
      Area want = (sub >= 3 && sub <= 20) ? AREA_SENSORS : AREA_CORE;
      CHECK(a((uint16_t)(CFG_TELEM_BASE + s * ITEM_STRIDE + sub)) == want);
    }
  CHECK(a(0x8780) == AREA_RESERVED && a(0x9FFF) == AREA_RESERVED);        // 60 sensors: 0x8000 + 60 * 0x20
  CHECK(a(0x8500, 40) == AREA_RESERVED && a(0x84FF, 40) == AREA_CORE);    // 40 sensors
  CHECK(a(0x8C60, 99) == AREA_RESERVED && a(0x8C5F, 99) == AREA_CORE);    // 99 sensors, the largest build
  // the per-sensor stride leaves room: 99 sensors end below the switch names
  CHECK((uint32_t)CFG_TELEM_BASE + 99u * ITEM_STRIDE <= CFG_SWNAME_BASE);

  if (fails) { std::printf("ue_cfg_route_test: %d FAILED\n", fails); return 1; }
  std::printf("ue_cfg_route_test: all passed\n");
  return 0;
}
