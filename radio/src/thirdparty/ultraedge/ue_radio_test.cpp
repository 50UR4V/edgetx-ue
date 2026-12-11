// SPDX-License-Identifier: GPL-2.0-only
// Host test for the radio scalars' pure parts (ue_radio.h, R-COMPANION-GAPS d). Not compiled into the firmware.
//   c++ -std=c++17 -Wall -Wextra -o /tmp/ue_radio_test ue_radio_test.cpp && /tmp/ue_radio_test
#include "ue_radio.h"
#include <cstdio>
#include <cmath>
#include <initializer_list>
using namespace ueradio;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

// EdgeTX's getBatteryVoltage (battery_voltage.cpp) for a raw reading: (uint16_t)(100 * raw * (CAL + c) / CAL * k) + offset.
static uint16_t edgetxV(double rawTimesK, double cal, int c, int offset)
{
  return (uint16_t)(100.0 * rawTimesK * (cal + c) / cal) + offset;
}

// The pilot's flow: the radio reads `shown` with calibration c0; the voltmeter says `meter`. The firmware reads at -127 and
// +127, asks calibrationFor, and the radio then reads within one calibration step of the meter.
static void flow(double cal, int offset, double rawTimesK, uint16_t meter)
{
  const uint16_t lo = edgetxV(rawTimesK, cal, -127, offset), hi = edgetxV(rawTimesK, cal, 127, offset);
  int8_t c = 0;
  CHECK(calibrationFor(lo, hi, meter, c));
  const double step = 100.0 * rawTimesK / cal;                 // 0.01 V per calibration step
  const uint16_t now = edgetxV(rawTimesK, cal, c, offset);
  CHECK(std::fabs((double)now - meter) <= step / 2 + 1.01);    // nearest step, plus the (uint16_t) truncation
}

int main()
{
  // Taranis (BATT_SCALE: CAL 128, QX7 VOLTAGE_DROP-style offset 0..20) and the others (CAL 1000)
  flow(128.0, 0, 7.40, 742);   // already right
  flow(128.0, 0, 7.40, 760);   // reads low
  flow(128.0, 0, 7.40, 715);   // reads high
  flow(128.0, 20, 7.20, 760);
  flow(1000.0, 0, 7.40, 755);
  flow(1000.0, 35, 8.10, 830);
  flow(1000.0, 0, 3.90, 410);  // 1S radio

  int8_t c = 99;
  CHECK(!calibrationFor(500, 500, 500, c) && c == 99);          // battery not measured (simulator, no VBAT input)
  CHECK(!calibrationFor(600, 500, 550, c));                       // nonsense readings
  CHECK(calibrationFor(500, 754, 500, c) && c == -127);           // the ends are reachable
  CHECK(calibrationFor(500, 754, 754, c) && c == 127);
  CHECK(calibrationFor(500, 754, 627, c) && c == 0);              // the middle
  CHECK(!calibrationFor(500, 754, 490, c));                       // beyond -127: refused, never clamped
  CHECK(!calibrationFor(500, 754, 770, c));

  // voice language
  CHECK(TTS_COUNT == 22);
  for (const char* k : {"en", "de", "fr", "ua", "tw", "ar", "jp"}) CHECK(ttsKnown(k));
  for (const char* k : {"xx", "EN", "zz", "e "}) CHECK(!ttsKnown(k));
  char t[2] = {0, 0};
  CHECK(ttsFromWrite((const uint8_t*)"de", 2, t) && t[0] == 'd' && t[1] == 'e');
  CHECK(ttsFromWrite((const uint8_t*)"FR", 2, t) && t[0] == 'f' && t[1] == 'r');
  const uint8_t padded[4] = {'i', 't', 0, 0};
  CHECK(ttsFromWrite(padded, 4, t) && t[0] == 'i' && t[1] == 't');
  CHECK(!ttsFromWrite((const uint8_t*)"d", 1, t));
  CHECK(!ttsFromWrite((const uint8_t*)"deu", 3, t));
  CHECK(!ttsFromWrite((const uint8_t*)"xx", 2, t));

  // channel order names (EdgeTX's _channel_order_lut order)
  char n[5];
  const uint8_t reta[4] = {0, 1, 2, 3}, taer[4] = {2, 3, 1, 0}, aetr[4] = {3, 1, 2, 0};
  channelOrderName(reta, n); CHECK(!strcmp(n, "RETA"));
  channelOrderName(taer, n); CHECK(!strcmp(n, "TAER"));
  channelOrderName(aetr, n); CHECK(!strcmp(n, "AETR"));

  // backlight off delay
  uint8_t v = 77;
  CHECK(lightOffFromSeconds(0, v) && v == 0);
  CHECK(lightOffFromSeconds(10, v) && v == 2);       // EdgeTX default (lightAutoOff 2)
  CHECK(lightOffFromSeconds(600, v) && v == 120);
  CHECK(!lightOffFromSeconds(605, v));
  CHECK(!lightOffFromSeconds(12, v));

  if (fails) { std::printf("ue_radio_test: %d FAILED\n", fails); return 1; }
  std::printf("ue_radio_test: OK\n");
  return 0;
}
