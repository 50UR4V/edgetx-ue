// UltraEdge 3.x: tests of the alert table on the companion link (see the UltraEdge 3.x notes). The overlay
// itself is not built into the native tests; these run the layout, the answers and the send policy it uses.

#include "gtests.h"
#include "../thirdparty/ultraedge/compat/ue3x_alerts.h"

using namespace ultraedge;

TEST(Ue3xAlerts, numbersAreFree)
{
  EXPECT_EQ(MSG_ALERTS, 0x5D);
  EXPECT_EQ(MSG_ALERT_ACK, 0x5E);
  EXPECT_EQ(NACK_STALE, 17);
  EXPECT_EQ(NACK_CONFIRM, 18);
  EXPECT_EQ((uint32_t)CAP_ALERTS, 1u << 23);
  // no other capability uses its bit (bit 22 is retired)
  const uint32_t others = CAP_STRUCTURED | CAP_DISPLAY_SYNC | CAP_LUA_FEED | CAP_AUDIO | CAP_TELEM_TYPED | CAP_EVENTS |
                          CAP_BULK | CAP_MODEL_FILE | CAP_PASSTHRU_CRSF | CAP_CALIB | CAP_PUSH_ACK | CAP_MODEL_EVENTS |
                          CAP_PUSH_WINDOW | CAP_SD_FILES | CAP_SF_SET | CAP_HW_NAMES | CAP_LIST_ON_CH | CAP_AUX_WINDOW |
                          CAP_AUX_MODE | CAP_FAST_STICKS | CAP_TRIMS;
  EXPECT_EQ(others & CAP_ALERTS, 0u);
  EXPECT_EQ(others & (1u << 22), 0u);
}

TEST(Ue3xAlerts, emptyTableIsTheAllClear)
{
  AlertTable t = {};
  t.seq = 0x1234;
  uint8_t out[ue3xalerts::MAX_BYTES];
  ASSERT_EQ(ue3xalerts::encode(t, out, sizeof(out)), 3u);
  EXPECT_EQ(out[0], 0x34);
  EXPECT_EQ(out[1], 0x12);
  EXPECT_EQ(out[2], 0);
}

TEST(Ue3xAlerts, entryLayoutAndNoText)
{
  AlertTable t = {};
  t.seq = 7;
  t.count = 1;
  t.entries[0] = {ALERT_CHECK_SWITCHES, NOTICE_WARNING, ALERT_F_CHECK | ALERT_F_HOLDS_RF | ALERT_F_CONFIRM | ALERT_F_ACKABLE,
                  0x9A, 0xBEEF, 0x01020304, "radio only", "radio only"};
  uint8_t out[ue3xalerts::MAX_BYTES];
  ASSERT_EQ(ue3xalerts::encode(t, out, sizeof(out)), 13u);
  const uint8_t want[13] = {7, 0, 1, ALERT_CHECK_SWITCHES, NOTICE_WARNING, 0x0F, 0x9A, 0x04, 0x03, 0x02, 0x01, 0xEF, 0xBE};
  EXPECT_EQ(memcmp(out, want, sizeof(want)), 0);
}

TEST(Ue3xAlerts, fullTableFitsOneFrame)
{
  AlertTable t = {};
  t.count = MAX_ALERTS;
  for (uint8_t i = 0; i < MAX_ALERTS; i++) t.entries[i].id = ALERT_TEXT;
  uint8_t out[ue3xalerts::MAX_BYTES];
  EXPECT_EQ(ue3xalerts::encode(t, out, sizeof(out)), 3u + 10u * MAX_ALERTS);
  EXPECT_LE(ue3xalerts::MAX_BYTES, MAX_PAYLOAD);
  // too small a buffer: nothing, never a cut table
  EXPECT_EQ(ue3xalerts::encode(t, out, 50), 0u);
}

TEST(Ue3xAlerts, acknowledgeMessage)
{
  ue3xalerts::Ack a;
  const uint8_t one[1] = {ALERT_CHECK_THROTTLE};
  EXPECT_FALSE(ue3xalerts::decodeAck(one, 1, a));
  const uint8_t two[2] = {ALERT_CHECK_THROTTLE, 5};
  ASSERT_TRUE(ue3xalerts::decodeAck(two, 2, a));
  EXPECT_EQ(a.id, ALERT_CHECK_THROTTLE);
  EXPECT_EQ(a.gen, 5);
  EXPECT_FALSE(a.confirmed);
  const uint8_t three[3] = {ALERT_CHECK_THROTTLE, 5, 1};
  ASSERT_TRUE(ue3xalerts::decodeAck(three, 3, a));
  EXPECT_TRUE(a.confirmed);
  const uint8_t otherBit[3] = {ALERT_CHECK_THROTTLE, 5, 2};
  ASSERT_TRUE(ue3xalerts::decodeAck(otherBit, 3, a));
  EXPECT_FALSE(a.confirmed);
}

TEST(Ue3xAlerts, answers)
{
  EXPECT_EQ(ue3xalerts::nackReason(ALERT_ACK_DONE), 0);
  EXPECT_EQ(ue3xalerts::nackReason(ALERT_ACK_STALE), NACK_STALE);
  EXPECT_EQ(ue3xalerts::nackReason(ALERT_ACK_UNCONFIRMED), NACK_CONFIRM);
  EXPECT_EQ(ue3xalerts::nackReason(ALERT_ACK_REFUSED), NACK_UNSAFE);
}

TEST(Ue3xAlerts, sendPolicy)
{
  using ue3xalerts::due;
  EXPECT_TRUE(due(true, false, 0, 0, 0));      // attach, even all clear
  EXPECT_TRUE(due(false, true, 0, 200, 0));    // a change goes out...
  EXPECT_FALSE(due(false, true, 0, 199, 0));   // ...but not more often than every 200 ms (a flapping condition)
  EXPECT_FALSE(due(false, false, 1, 999, 5000));
  EXPECT_TRUE(due(false, false, 1, 1000, 5000));   // every second while not empty
  EXPECT_TRUE(due(false, false, 0, 1000, 1500));   // the all-clear once more
  EXPECT_FALSE(due(false, false, 0, 1000, 2000));  // then quiet
}

TEST(Ue3xAlerts, linkAcknowledgeThroughTheTable)
{
  alertsReset();
  alertRaise(ALERT_ANTENNA_BAD, NOTICE_WARNING);
  alertsRun(false);
  const AlertEntry* e = alertFind(ALERT_ANTENNA_BAD);
  ASSERT_NE(e, nullptr);
  uint8_t gen = e->gen;
  // what the overlay does with MSG_ALERT_ACK: decode, the remote acknowledge, the answer
  const uint8_t stale[2] = {ALERT_ANTENNA_BAD, (uint8_t)(gen + 1)};
  ue3xalerts::Ack a;
  ASSERT_TRUE(ue3xalerts::decodeAck(stale, 2, a));
  EXPECT_EQ(ue3xalerts::nackReason(alertAck(a.id, a.gen, ALERT_ACK_REMOTE, a.confirmed)), NACK_STALE);
  const uint8_t good[2] = {ALERT_ANTENNA_BAD, gen};
  ASSERT_TRUE(ue3xalerts::decodeAck(good, 2, a));
  EXPECT_EQ(ue3xalerts::nackReason(alertAck(a.id, a.gen, ALERT_ACK_REMOTE, a.confirmed)), 0);
  EXPECT_EQ(alertFind(ALERT_ANTENNA_BAD), nullptr);
  alertsReset();
}

// E4: which sounds also play on the radio while the app owns the UX plane
static bool radioToo(unsigned i)
{
  return ue3xalerts::soundOnRadioToo(i, AU_THROTTLE_ALERT, AU_SWITCH_ALERT, AU_BAD_RADIODATA, AU_RSSI_RED, AU_RAS_RED,
                                     AU_TELEMETRY_LOST, AU_SENSOR_LOST, AU_SERVO_KO, AU_RX_OVERLOAD,
                                     AU_MODEL_STILL_POWERED, AU_ERROR);
}

TEST(Ue3xAlerts, warningSoundsAlsoOnTheRadio)
{
  for (unsigned i : {AU_THROTTLE_ALERT, AU_SWITCH_ALERT, AU_RSSI_RED, AU_TELEMETRY_LOST, AU_ERROR})
    EXPECT_TRUE(radioToo(i)) << i;
  // cautions, information and everything a pilot chose stay on the phone
  for (unsigned i : {AU_RSSI_ORANGE, AU_TX_BATTERY_LOW, AU_TELEMETRY_BACK, AU_TRAINER_LOST, AU_WARNING1, AU_WARNING2, AU_TRIM_MIDDLE,
                     AU_TIMER1_ELAPSED, AU_INACTIVITY, AU_BYE})
    EXPECT_FALSE(radioToo(i)) << i;
  // the flag bit is free of every PLAY_ flag
  EXPECT_EQ(ue3xalerts::PLAY_RADIO_TOO & (0x0F | PLAY_NOW | PLAY_BACKGROUND | PLAY_PURE), 0);
}

#include "../thirdparty/ultraedge/compat/ue3x_sec.h"

// E6: an acknowledge from the link needs an attached peer, like every other request that changes something
TEST(Ue3xAlerts, acknowledgeNeedsAnAttachedPeer)
{
  EXPECT_TRUE(ue3xsec::isPhoneRequest(MSG_ALERT_ACK));
  EXPECT_FALSE(ue3xsec::allowedBeforeAttach(MSG_ALERT_ACK));
  // the table itself is the radio's message, never a request
  EXPECT_FALSE(ue3xsec::isPhoneRequest(MSG_ALERTS));
}

// E6: until pairing (S-01) exists every attached peer may acknowledge (owner decision Q1); the position checks still
// need the confirm, which the core enforces
TEST(Ue3xAlerts, remotePolicyUntilPairing)
{
  AlertEntry e = {ALERT_CHECK_THROTTLE, NOTICE_WARNING, ALERT_F_CHECK | ALERT_F_ACKABLE | ALERT_F_CONFIRM, 1, 0, 0,
                  nullptr, nullptr};
  EXPECT_TRUE(ue3xalerts::remoteAckAllowed(e, false));
  EXPECT_TRUE(ue3xalerts::remoteAckAllowed(e, true));
}
