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

// The table of voice language packs lives here, not in a GUI file
// UltraEdge 3.x port: the companion UI (gui/128x64/ui_companion_stubs.cpp, s26) brings its own
// one-language table to save flash, so the full table is not instantiated in those images.
#if !defined(UI_COMPANION)
#define LANGUAGE_PACKS_DEFINITION
#endif
#include "edgetx.h"
#include "translations/translation_def.h"

#if defined(TRANSLATIONS_AR)
#include "translations/i18n/ar.h"
#elif defined(TRANSLATIONS_CN)
#include "translations/i18n/cn.h"
#elif defined(TRANSLATIONS_CZ)
#include "translations/i18n/cz.h"
#elif defined(TRANSLATIONS_DA)
#include "translations/i18n/da.h"
#elif defined(TRANSLATIONS_DE)
#include "translations/i18n/de.h"
#elif defined(TRANSLATIONS_ES)
#include "translations/i18n/es.h"
#elif defined(TRANSLATIONS_FI)
#include "translations/i18n/fi.h"
#elif defined(TRANSLATIONS_FR)
#include "translations/i18n/fr.h"
#elif defined(TRANSLATIONS_HE)
#include "translations/i18n/he.h"
#elif defined(TRANSLATIONS_IT)
#include "translations/i18n/it.h"
#elif defined(TRANSLATIONS_JP)
#include "translations/i18n/jp.h"
#elif defined(TRANSLATIONS_KO)
#include "translations/i18n/ko.h"
#elif defined(TRANSLATIONS_NL)
#include "translations/i18n/nl.h"
#elif defined(TRANSLATIONS_PL)
#include "translations/i18n/pl.h"
#elif defined(TRANSLATIONS_PT)
#include "translations/i18n/pt.h"
#elif defined(TRANSLATIONS_SE)
#include "translations/i18n/se.h"
#elif defined(TRANSLATIONS_RU)
#include "translations/i18n/ru.h"
#elif defined(TRANSLATIONS_SK)
#include "translations/i18n/sk.h"
#elif defined(TRANSLATIONS_TW)
#include "translations/i18n/tw.h"
#elif defined(TRANSLATIONS_UA)
#include "translations/i18n/ua.h"
#else
#include "translations/i18n/en.h"
#endif

#if defined(USB_COMPANION)
// UltraEdge s75 (F-7, owner 2026-11-15): the USB mode that carries the UltraEdge app (USB_SERIAL_MODE, unchanged) is
// called "UltraEdge (Serial)" in every list a pilot sees: the USB popup on plug-in, the Radio settings USB mode field and
// the ULTRAEDGE page's Connect list (ueconn::NAME). Same label in every language. 128 px wide B&W: "UE (Serial)"
// (only a FULL B&W build has that field; companion builds have no Radio Setup page).
#undef TR_USB_SERIAL
#define TR_USB_SERIAL               "UltraEdge (Serial)"
#undef TR_USBMODES_4
#define TR_USBMODES_4               TR("UE (Serial)", "UltraEdge (Serial)")
#endif

uint8_t getLanguageId(const char* lang)
{
  for (uint8_t i = 0; languagePacks[i] != nullptr; i++) {
    if (!strncmp(lang, languagePacks[i]->id, 2)) {
      return i;
    }
  }
#if defined(UI_COMPANION)
  // UltraEdge 3.x: the companion image's table holds English only (ui_companion_stubs.cpp), so LANG_EN (5) would index
  // past it for any other stored code (a radio.yml from stock EdgeTX with ttsLanguage "de", or the app's voice language,
  // R-COMPANION-GAPS d). English is entry 0 there.
  return 0;
#else
  return LANG_EN;
#endif
}

#if !defined(ALL_LANGS) || defined(BOOT)

// Static string
#define STR(x) const char STR_##x[] = TR_##x;
// Static string array
#define STRARRAY(x) const char* const STR_##x[] = { TR_##x };

#include "string_list.h"

#undef STR
#undef STRARRAY

#else

bool isTextLangAvail(int lang)
{
#if defined(COLORLCD)
  // Skip languages with no translation files
  return lang != LANG_HU;
#else
  // Skip languages with no translation files or no unicode fonts
  return lang != LANG_AR && lang != LANG_CN && lang != LANG_HE &&
         lang != LANG_HU && lang != LANG_JP && lang != LANG_KO &&
         lang != LANG_SK && lang != LANG_TW;
#endif
}

// Order must match languagePack[]
#if defined(COLORLCD)
const LangStrings* const langStrings[] = {
  &arLangStrings,
  &cnLangStrings,
  &czLangStrings,
  &daLangStrings,
  &deLangStrings,
  &enLangStrings,
  &esLangStrings,
  &fiLangStrings,
  &frLangStrings,
  &heLangStrings,
  &enLangStrings,
  &itLangStrings,
  &jpLangStrings,
  &koLangStrings,
  &nlLangStrings,
  &plLangStrings,
  &ptLangStrings,
  &ruLangStrings,
  &seLangStrings,
  &skLangStrings,
  &twLangStrings,
  &uaLangStrings,
};
#else
const LangStrings* const langStrings[] = {
  &enLangStrings,
  &enLangStrings,
  &czLangStrings,
  &daLangStrings,
  &deLangStrings,
  &enLangStrings,
  &esLangStrings,
  &fiLangStrings,
  &frLangStrings,
  &enLangStrings,
  &enLangStrings,
  &itLangStrings,
  &enLangStrings,
  &enLangStrings,
  &enLangStrings,
  &plLangStrings,
  &ptLangStrings,
  &ruLangStrings,
  &seLangStrings,
  &enLangStrings,
  &enLangStrings,
  &uaLangStrings,
};
#endif
static_assert(DIM(langStrings) == LANG_COUNT,
              "langStrings[] must have one entry per RadioLanguage");
const LangStrings* currentLangStrings = &enLangStrings;

// Static string
#define STR(x) const char* STR_##x##_FN() { return STR_##x; }
// Static string array
#define STRARRAY(x) const char* const* STR_##x##_FN() { return STR_##x; }

#include "string_list.h"

#undef STR
#undef STRARRAY

#endif
