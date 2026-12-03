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
#include "alerts.h"
#include "notices.h"
#include "warning_checks.h"
#include "telemetry/telemetry.h"

static uint8_t noticeCount()
{
  uint8_t n = 0;
  const AlertTable& t = alertsTable();
  for (uint8_t i = 0; i < t.count; i++)
    n += !(t.entries[i].flags & (ALERT_F_CHECK | ALERT_F_CONDITION));
  return n;
}

class AlertsTest : public EdgeTxTest
{
 protected:
  void SetUp() override
  {
    EdgeTxTest::SetUp();
    alertsReset();
  }
  void TearDown() override { alertsReset(); }
};

// Two presenters both see one notice: reading never takes
TEST_F(AlertsTest, twoPresentersSeeOneNotice)
{
  uint16_t screen = alertsTable().seq, link = alertsTable().seq;
  EXPECT_TRUE(noticePost(ALERT_ANTENNA_BAD, NOTICE_WARNING));
  alertsRun(false);

  EXPECT_TRUE(alertsChanged(screen));
  EXPECT_TRUE(alertsChanged(link));
  EXPECT_FALSE(alertsChanged(screen));   // once per change
  ASSERT_NE(alertFind(ALERT_ANTENNA_BAD), nullptr);
  EXPECT_EQ(alertFind(ALERT_ANTENNA_BAD)->level, NOTICE_WARNING);

  // nothing new: the sequence stands still
  alertsRun(false);
  EXPECT_FALSE(alertsChanged(link));
}

// The most urgent notice comes first, then in the order they came
TEST_F(AlertsTest, mostUrgentFirst)
{
  alertRaise(ALERT_BIND_DONE, NOTICE_ADVISORY);
  alertRaise(ALERT_CURVES_REPAIRED, NOTICE_CAUTION);
  alertRaise(ALERT_ANTENNA_BAD, NOTICE_WARNING);
  alertsRun(false);
  const AlertTable& t = alertsTable();
  ASSERT_GE(t.count, 3);
  uint8_t first = 0;
  while (t.entries[first].flags & ALERT_F_CONDITION) first++;
  EXPECT_EQ(t.entries[first].id, ALERT_ANTENNA_BAD);
  EXPECT_EQ(t.entries[first + 1].id, ALERT_CURVES_REPAIRED);
  EXPECT_EQ(t.entries[first + 2].id, ALERT_BIND_DONE);
}

// An acknowledge names the showing: a stale generation is refused, the
// right one dismisses the notice
TEST_F(AlertsTest, acknowledgeNamesTheNotice)
{
  alertRaise(ALERT_ANTENNA_BAD, NOTICE_WARNING);
  alertsRun(false);
  const AlertEntry* e = alertFind(ALERT_ANTENNA_BAD);
  ASSERT_NE(e, nullptr);
  uint8_t gen = e->gen;

  EXPECT_EQ(alertAck(ALERT_ANTENNA_BAD, gen + 1, ALERT_ACK_REMOTE), ALERT_ACK_STALE);
  EXPECT_EQ(alertAck(ALERT_LOG_ERROR, gen, ALERT_ACK_REMOTE), ALERT_ACK_STALE);
  EXPECT_NE(alertFind(ALERT_ANTENNA_BAD), nullptr);

  uint16_t seq = alertsTable().seq;
  EXPECT_EQ(alertAck(ALERT_ANTENNA_BAD, gen, ALERT_ACK_REMOTE), ALERT_ACK_DONE);
  EXPECT_EQ(alertFind(ALERT_ANTENNA_BAD), nullptr);
  EXPECT_NE(alertsTable().seq, seq);
  // and once more: gone
  EXPECT_EQ(alertAck(ALERT_ANTENNA_BAD, gen, ALERT_ACK_REMOTE), ALERT_ACK_STALE);
}

// The same notice twice is two showings, acknowledged one by one
TEST_F(AlertsTest, sameNoticeTwiceIsTwoShowings)
{
  alertRaise(ALERT_LOG_ERROR, NOTICE_WARNING);
  alertRaise(ALERT_LOG_ERROR, NOTICE_WARNING);
  alertsRun(false);
  EXPECT_EQ(noticeCount(), 2);
  const AlertEntry* e = alertFind(ALERT_LOG_ERROR);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(alertAck(ALERT_LOG_ERROR, e->gen, ALERT_ACK_LOCAL), ALERT_ACK_DONE);
  EXPECT_EQ(noticeCount(), 1);
}

// More notices than places: the oldest of the least urgent goes, never a
// warning while a caution is there to go
TEST_F(AlertsTest, fullNoticesDropTheLeastUrgent)
{
  alertRaise(ALERT_ANTENNA_BAD, NOTICE_WARNING);
  alertRaise(ALERT_BIND_DONE, NOTICE_ADVISORY);
  alertRaise(ALERT_LOG_ERROR, NOTICE_WARNING);
  alertRaise(ALERT_STORAGE_ERROR, NOTICE_WARNING);
  alertRaise(ALERT_FW_UPDATE_FAILED, NOTICE_WARNING);
  alertsRun(false);
  EXPECT_EQ(noticeCount(), 4);
  EXPECT_EQ(alertFind(ALERT_BIND_DONE), nullptr);
  EXPECT_NE(alertFind(ALERT_ANTENNA_BAD), nullptr);
  EXPECT_NE(alertFind(ALERT_FW_UPDATE_FAILED), nullptr);
  EXPECT_LE(alertsTable().count, MAX_ALERTS);
}

// A condition is not acknowledged: it goes when its cause does
TEST_F(AlertsTest, failsafeNotSetIsACondition)
{
  g_model.moduleData[EXTERNAL_MODULE].type = MODULE_TYPE_R9M_PXX2;
  g_model.moduleData[EXTERNAL_MODULE].failsafeMode = FAILSAFE_NOT_SET;
  alertsRun(false);
  if (!isFailsafeWarningRequired()) GTEST_SKIP() << "no failsafe on this radio's modules";

  const AlertEntry* e = alertFind(ALERT_CHECK_FAILSAFE);
  ASSERT_NE(e, nullptr);
  EXPECT_TRUE(e->flags & ALERT_F_CONDITION);
  EXPECT_FALSE(e->flags & ALERT_F_HOLDS_RF);
  EXPECT_EQ(e->p0, 1u << EXTERNAL_MODULE);
  EXPECT_EQ(alertAck(ALERT_CHECK_FAILSAFE, e->gen, ALERT_ACK_REMOTE), ALERT_ACK_REFUSED);

  g_model.moduleData[EXTERNAL_MODULE].failsafeMode = FAILSAFE_HOLD;
  alertsRun(false);
  EXPECT_EQ(alertFind(ALERT_CHECK_FAILSAFE), nullptr);
  g_model.moduleData[EXTERNAL_MODULE].type = MODULE_TYPE_NONE;
}

// A remote peer can be refused altogether (a radio that pairs its peers)
static bool refuseAll(const AlertEntry&) { return false; }

TEST_F(AlertsTest, remotePolicyRefuses)
{
  alertRaise(ALERT_ANTENNA_BAD, NOTICE_WARNING);
  alertsRun(false);
  const AlertEntry* e = alertFind(ALERT_ANTENNA_BAD);
  ASSERT_NE(e, nullptr);
  uint8_t gen = e->gen;
  alertsSetRemoteAckPolicy(refuseAll);
  EXPECT_EQ(alertAck(ALERT_ANTENNA_BAD, gen, ALERT_ACK_REMOTE), ALERT_ACK_REFUSED);
  // the radio's own keys are not a remote peer
  EXPECT_EQ(alertAck(ALERT_ANTENNA_BAD, gen, ALERT_ACK_LOCAL), ALERT_ACK_DONE);
}

// The states behind the alarm sounds are conditions in the table: on while
// they last, and gone when they end, with no acknowledge
TEST_F(AlertsTest, alarmConditions)
{
  uint8_t savedState = telemetryState;
  telemetryState = TELEMETRY_KO;
  alertsRun(false);
  const AlertEntry* e = alertFind(ALERT_TELEMETRY_LOST);
  ASSERT_NE(e, nullptr);
  EXPECT_TRUE(e->flags & ALERT_F_CONDITION);
  EXPECT_EQ(e->level, NOTICE_WARNING);
  EXPECT_EQ(alertAck(ALERT_TELEMETRY_LOST, e->gen, ALERT_ACK_REMOTE), ALERT_ACK_REFUSED);

  uint16_t seq = alertsTable().seq;
  alertsRun(false);
  EXPECT_EQ(alertsTable().seq, seq);   // unchanged state: no change

  telemetryState = TELEMETRY_OK;
  alertsRun(false);
  EXPECT_EQ(alertFind(ALERT_TELEMETRY_LOST), nullptr);
  telemetryState = savedState;
}

TEST_F(AlertsTest, txBatteryLowIsACondition)
{
  uint8_t saved = g_vbat100mV;
  g_vbat100mV = 1;   // far below any warning level
  alertsRun(false);
  if (!IS_TXBATT_WARNING()) { g_vbat100mV = saved; GTEST_SKIP(); }
  const AlertEntry* e = alertFind(ALERT_TX_BATTERY_LOW);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->level, NOTICE_CAUTION);
  g_vbat100mV = 200;   // 20 V: above any warning level
  alertsRun(false);
  EXPECT_EQ(alertFind(ALERT_TX_BATTERY_LOW), nullptr);
  g_vbat100mV = saved;
}
