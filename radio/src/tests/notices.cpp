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
#include "notices.h"
#include "alerts.h"

static const char* const A = "first";
static const char* const B = "second";
static const char* const C = "third";

TEST(Notices, emptySlots)
{
  noticesReset();
  Notice n;
  EXPECT_FALSE(noticeTake(n));
  EXPECT_EQ(noticesPending(), 0);
}

TEST(Notices, postAndTake)
{
  noticesReset();
  EXPECT_TRUE(noticePost(A, "info"));
  EXPECT_EQ(noticesPending(), 1);

  Notice n;
  ASSERT_TRUE(noticeTake(n));
  EXPECT_EQ(n.text, A);
  EXPECT_STREQ(n.info, "info");
  EXPECT_EQ(n.level, NOTICE_CAUTION);
  EXPECT_FALSE(noticeTake(n));
}

TEST(Notices, warningBeforeCautionBeforeAdvisory)
{
  noticesReset();
  EXPECT_TRUE(noticePost(A, nullptr, NOTICE_ADVISORY));
  EXPECT_TRUE(noticePost(B, nullptr, NOTICE_CAUTION));
  EXPECT_TRUE(POPUP_WARNING_ON_UI_TASK(C));
  EXPECT_EQ(noticesPending(), 3);

  Notice n;
  ASSERT_TRUE(noticeTake(n));
  EXPECT_EQ(n.text, C);
  EXPECT_EQ(n.level, NOTICE_WARNING);
  ASSERT_TRUE(noticeTake(n));
  EXPECT_EQ(n.text, B);
  ASSERT_TRUE(noticeTake(n));
  EXPECT_EQ(n.text, A);
}

TEST(Notices, oneWaitingPerLevel)
{
  noticesReset();
  EXPECT_TRUE(noticePost(A));
  // a second caution is refused while the first waits, whatever its text
  EXPECT_FALSE(noticePost(A));
  EXPECT_FALSE(noticePost(B));
  // another level is unaffected
  EXPECT_TRUE(noticePost(C, nullptr, NOTICE_WARNING));
  EXPECT_EQ(noticesPending(), 2);

  // once taken, the level is free again
  Notice n;
  ASSERT_TRUE(noticeTake(n));
  EXPECT_EQ(n.text, C);
  ASSERT_TRUE(noticeTake(n));
  EXPECT_EQ(n.text, A);
  EXPECT_TRUE(noticePost(B));
}

TEST(Notices, nullTextIsRefused)
{
  noticesReset();
  EXPECT_FALSE(noticePost(nullptr));
  EXPECT_EQ(noticesPending(), 0);
}

// A notice by id carries its numbers and no text: the presenter finds the
// words, and anything that relays it further needs only the id.
TEST(Notices, typedNoticeCarriesIdAndNumbers)
{
  noticesReset();
  EXPECT_TRUE(noticePost(ALERT_ANTENNA_BAD, NOTICE_WARNING, 0x12345678, 0xABCD));

  Notice n;
  ASSERT_TRUE(noticeTake(n));
  EXPECT_EQ(n.id, ALERT_ANTENNA_BAD);
  EXPECT_EQ(n.level, NOTICE_WARNING);
  EXPECT_EQ(n.p0, 0x12345678u);
  EXPECT_EQ(n.p1, 0xABCD);
  EXPECT_EQ(n.text, nullptr);
  EXPECT_EQ(n.info, nullptr);
  // the radio's own words, as the screens showed them before the ids
  EXPECT_STREQ(n.title(), STR_WARNING);
  EXPECT_STREQ(n.message(), STR_ANTENNAPROBLEM);
}

// A caller's own text is kept for the screen; the id still says what it is
TEST(Notices, typedNoticeWithTheCallersText)
{
  noticesReset();
  static const char* const why = "card error";
  EXPECT_TRUE(noticePost(ALERT_STORAGE_ERROR, NOTICE_WARNING, nullptr, why));

  Notice n;
  ASSERT_TRUE(noticeTake(n));
  EXPECT_EQ(n.id, ALERT_STORAGE_ERROR);
  EXPECT_STREQ(n.title(), STR_STORAGE_WARNING);
  EXPECT_EQ(n.message(), why);
}

// A notice with only a text is ALERT_TEXT, shown as it was
TEST(Notices, textNoticeIsAlertText)
{
  noticesReset();
  EXPECT_TRUE(noticePost(A, "info", NOTICE_ADVISORY));
  Notice n;
  ASSERT_TRUE(noticeTake(n));
  EXPECT_EQ(n.id, ALERT_TEXT);
  EXPECT_EQ(n.title(), A);
  EXPECT_STREQ(n.message(), "info");
}

TEST(Notices, noIdIsRefused)
{
  noticesReset();
  EXPECT_FALSE(noticePost(ALERT_NONE, NOTICE_WARNING));
  EXPECT_EQ(noticesPending(), 0);
}

#if defined(GUI) && !defined(COLORLCD)
// B&W presenter: an advisory (bind done, update done) is an information
// popup, anything more urgent a warning popup. It reads the alert table, so
// each notice is drained into the table first (alertsRun(), as the main loop
// does); one popup at a time, dismissing it acknowledges its notice.
TEST(Notices, bwPresenterShowsAdvisoryAsInformation)
{
  alertsReset();
  warningText = nullptr;
  popupMenuItemsCount = 0;

  EXPECT_TRUE(noticePost(A, nullptr, NOTICE_ADVISORY));
  alertsRun(false);
  presentNotices();
  EXPECT_EQ(warningText, A);
  EXPECT_EQ(warningType, WARNING_TYPE_INFO);

  // the screen is taken: the next notice waits for it, in the table
  EXPECT_TRUE(noticePost(B, "why", NOTICE_WARNING));
  alertsRun(false);
  presentNotices();
  EXPECT_EQ(warningText, A);
  EXPECT_EQ(noticesPending(), 0);
  EXPECT_NE(alertFind(ALERT_TEXT), nullptr);

  // dismissed: A is acknowledged and leaves, B follows
  warningText = nullptr;
  presentNotices();
  EXPECT_EQ(warningText, B);
  EXPECT_EQ(warningType, WARNING_TYPE_ASTERISK);

  // acknowledged elsewhere (a companion link): its popup closes
  const AlertEntry* b = alertFind(ALERT_TEXT);
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(alertAck(ALERT_TEXT, b->gen, ALERT_ACK_REMOTE), ALERT_ACK_DONE);
  presentNotices();
  EXPECT_EQ(warningText, nullptr);
  // no notice left (conditions, such as the test radio's battery, may be)
  for (uint8_t i = 0; i < alertsTable().count; i++)
    EXPECT_TRUE(alertsTable().entries[i].flags & ALERT_F_CONDITION);

  warningText = nullptr;
  popupFunc = nullptr;
  alertsReset();
}
#endif
