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

#include "e2e.h"
#include "notices.h"

static const char* const CAUTION_TEXT = "e2e caution";
static const char* const WARNING_TEXT = "e2e warning";

// Notices posted from outside the UI task reach the screen through the UI
// task, the most urgent first, and posting never waits for the UI.
E2E_SCENARIO(notices_reach_the_ui_task)
{
  E2E_CHECK(noticesPending() == 0);

  // hold the UI's popup slot busy is not needed: both are posted back to back,
  // faster than one UI cycle, so the presenter sees both waiting
  E2E_CHECK(noticePost(CAUTION_TEXT, nullptr, NOTICE_CAUTION));
  E2E_CHECK(POPUP_WARNING_ON_UI_TASK(WARNING_TEXT));

#if defined(GUI) && !defined(COLORLCD)
  // B&W: the warning is shown first, the caution waits for the screen (in
  // the alert table, where a link sees it too)
  E2E_CHECK(e2eWaitFor([]() { return warningText == WARNING_TEXT; }));
  E2E_CHECK(noticesPending() == 0);
  // EXIT dismisses the popup; the caution follows
  simuSetKey(KEY_EXIT, true);
  e2eWaitTicks(10);
  simuSetKey(KEY_EXIT, false);
  E2E_CHECK(e2eWaitFor([]() { return warningText == CAUTION_TEXT; }));
#elif defined(COLORLCD)
  // colour: both reach the alert table; the UI task opens a dialog for the
  // warning
  E2E_CHECK(e2eWaitFor([]() { return noticesPending() == 0; }));
#else
  // no display: the presenter takes both (a sound each, the LED for the warning)
  E2E_CHECK(e2eWaitFor([]() { return noticesPending() == 0; }));
#endif

  // the mixer never stopped while the UI was showing them
  tmr10ms_t t0 = get_tmr10ms();
  e2eSticks(4095);
  E2E_CHECK(e2eWaitFor([]() { return channelOutputs[0] > 900 || channelOutputs[1] > 900; }));
  E2E_CHECK((tmr10ms_t)(get_tmr10ms() - t0) < 100);
}
