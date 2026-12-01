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

#pragma once

#include <stdint.h>

#include "alerts.h"

// Notices: how code outside the UI tells the pilot something.
//
// Any task may post a notice. Posting never blocks, never allocates and does
// not touch the screen: it leaves the notice in a slot. Whatever presents
// notices on this radio (a GUI, or gui/none without a screen) takes them from
// its own task and decides how to show them.
//
// A notice is named by an AlertId (alerts.h), with up to two numbers. The
// presenter finds the words for it; nothing but the id has to leave the radio.
// Callers that only have a text post it as ALERT_TEXT.
//
// There is one slot per level: a second notice of a level is refused while
// the first one waits, and the caller may try again later. That keeps the
// most urgent notice from ever queueing behind others, and the whole thing
// small enough for the 512 KB radios.
//
// Texts must be string constants or otherwise outlive the notice: only the
// pointers are stored.

struct Notice {
  AlertId id;
  NoticeLevel level;
  uint16_t p1;
  uint32_t p0;
  const char* text;  // null: the presenter's words for the id
  const char* info;  // null: the presenter's words for the id

  // What a presenter shows
  const char* title() const { return text ? text : alertTitle(id); }
  const char* message() const { return info ? info : alertMessage(id); }
};

// Returns false when the notice was not taken in: one of that level is
// already waiting.
bool noticePost(const Notice& notice);

// A notice by id, with its numbers
inline bool noticePost(AlertId id, NoticeLevel level, uint32_t p0 = 0,
                       uint16_t p1 = 0)
{
  return noticePost(Notice{id, level, p1, p0, nullptr, nullptr});
}

// A notice by id with a text of the caller's (what went wrong): the text is
// shown on the radio, the id is what leaves it
inline bool noticePost(AlertId id, NoticeLevel level, const char* text,
                       const char* info)
{
  return noticePost(Notice{id, level, 0, 0, text, info});
}

// A notice that has only a text
inline bool noticePost(const char* text, const char* info = nullptr,
                       NoticeLevel level = NOTICE_CAUTION)
{
  if (!text) return false;
  return noticePost(Notice{ALERT_TEXT, level, 0, 0, text, info});
}

// For the presenter. Takes the most urgent notice waiting. Returns false
// when there is none.
bool noticeTake(Notice& notice);

// Number of notices waiting
uint8_t noticesPending();

// Empties the slots (tests, simulator restart)
void noticesReset();

// Implemented by whatever presents notices on this radio (each GUI family,
// or gui/none without a screen); called from the UI half of the main loop.
void presentNotices();

// Kept for existing callers: a warning from a task other than the UI task
inline bool POPUP_WARNING_ON_UI_TASK(const char* message,
                                     const char* info = nullptr)
{
  return noticePost(message, info, NOTICE_WARNING);
}
