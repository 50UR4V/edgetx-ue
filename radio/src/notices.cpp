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

#include "notices.h"

#include <atomic>

// A slot is empty, being written or read (busy), or holds a notice. It
// changes hands with a compare-and-swap, so several tasks can post while the
// presenter takes, with no lock and no critical section.
enum : uint8_t { SLOT_EMPTY, SLOT_BUSY, SLOT_FULL };

struct NoticeSlot {
  std::atomic<uint8_t> state;
  Notice notice;
};

static NoticeSlot slots[NOTICE_LEVELS];

bool noticePost(const Notice& notice)
{
  if (notice.level >= NOTICE_LEVELS) return false;
  if (notice.id == ALERT_NONE) return false;

  NoticeSlot& slot = slots[notice.level];
  uint8_t expected = SLOT_EMPTY;
  if (!slot.state.compare_exchange_strong(expected, SLOT_BUSY)) return false;

  slot.notice = notice;
  slot.state.store(SLOT_FULL);
  return true;
}

bool noticeTake(Notice& notice)
{
  for (int level = NOTICE_LEVELS - 1; level >= 0; level--) {
    NoticeSlot& slot = slots[level];
    uint8_t expected = SLOT_FULL;
    if (slot.state.compare_exchange_strong(expected, SLOT_BUSY)) {
      notice = slot.notice;
      slot.state.store(SLOT_EMPTY);
      return true;
    }
  }
  return false;
}

uint8_t noticesPending()
{
  uint8_t n = 0;
  for (auto& slot : slots) n += (slot.state.load() == SLOT_FULL);
  return n;
}

void noticesReset()
{
  Notice n;
  while (noticeTake(n)) {}
}
