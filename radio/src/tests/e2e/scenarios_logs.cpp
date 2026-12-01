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

#include <filesystem>
#include <fstream>

static int logRows()
{
  namespace fs = std::filesystem;
  int rows = 0;
  std::error_code ec;
  for (auto& f : fs::recursive_directory_iterator(e2eSdPath(), ec)) {
    if (f.path().extension() != ".csv") continue;
    std::ifstream in(f.path());
    std::string line;
    while (std::getline(in, line)) rows++;
  }
  return rows;
}

// The "SD Logs" special function writes a header and then rows at its rate.
E2E_SCENARIO(sd_logging_writes_rows)
{
  E2E_CHECK(logRows() == 0);
  e2eWithModel([]() {
    CustomFunctionData* cfn = customFnAllocAt(0);
    memset(cfn, 0, sizeof(*cfn));
    cfn->swtch = SwitchRef_(SWITCH_TYPE_ON, 0);
    CFN_FUNC(cfn) = FUNC_LOGS;
    CFN_PARAM(cfn) = 2;   // a row every 0.2 s
    CFN_ACTIVE(cfn) = 1;
  });
  // header + rows; closing the file is what flushes it, so stop logging first
  e2eWaitTicks(250);
  e2eWithModel([]() { CFN_ACTIVE(customFnAddress(0)) = 0; });
  E2E_CHECK(e2eWaitFor([]() { return logRows() >= 6; }, 10000));
  // about 12 rows in 2.5 s; none are queued up while the UI task is busy
  E2E_CHECK(logRows() <= 20);
}

#if defined(GUI) && !defined(COLORLCD)
// A log error raised while the warning slot is taken (here: a warning on
// screen and a second one waiting) is not lost: it is posted again and shown
// once the slot is free. Before, it was marked as shown and never seen.
E2E_SCENARIO(log_error_is_shown_after_a_busy_warning_slot)
{
  static const char* const FIRST = "e2e first warning";
  static const char* const SECOND = "e2e second warning";

  // LOGS is a file, not a folder: the log cannot be opened
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::remove_all(fs::path(e2eSdPath()) / "LOGS", ec);
  { std::ofstream(fs::path(e2eSdPath()) / "LOGS") << "not a folder"; }

  E2E_CHECK(noticePost(FIRST, nullptr, NOTICE_WARNING));
  E2E_CHECK(e2eWaitFor([]() { return warningText == FIRST; }));
  E2E_CHECK(noticePost(SECOND, nullptr, NOTICE_WARNING));   // waits for the screen

  e2eWithModel([]() {
    CustomFunctionData* cfn = customFnAllocAt(0);
    memset(cfn, 0, sizeof(*cfn));
    cfn->swtch = SwitchRef_(SWITCH_TYPE_ON, 0);
    CFN_FUNC(cfn) = FUNC_LOGS;
    CFN_PARAM(cfn) = 2;
    CFN_ACTIVE(cfn) = 1;
  });
  // the log error is raised now; it waits behind SECOND in the alert table
  e2eWaitTicks(50);
  E2E_CHECK(warningText == FIRST);
  E2E_CHECK(noticesPending() == 0);

  auto pressExit = []() {
    simuSetKey(KEY_EXIT, true);
    e2eWaitTicks(10);
    simuSetKey(KEY_EXIT, false);
  };
  pressExit();
  E2E_CHECK(e2eWaitFor([]() { return warningText == SECOND; }));
  pressExit();
  // and then the log error, which is neither of the two
  E2E_CHECK(e2eWaitFor([]() {
    return warningText && warningText != FIRST && warningText != SECOND;
  }, 5000));
}
#endif
