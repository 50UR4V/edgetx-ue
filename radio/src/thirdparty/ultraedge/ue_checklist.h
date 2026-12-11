// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (a): the model checklist's file name, and the custom failsafe value encoding.
//
// Checklist: EdgeTX opens "/MODELS/<name>.txt" (modelHasNotes(), gui/gui_common.cpp:1570), the name spelled by
// strcat_currentmodelname (strhelpers.h:72 / strcat_zchar, strhelpers.cpp:93) twice: first as stored, then with spaces
// as '_'. On a radio without STORAGE_MODELSLIST (every B&W radio: taranis sets none) an empty name is the default
// "<STR_MODEL><currModel + 1, 2 digits>" ("MODEL02" for model01.yml: the file number is currModel itself). A radio with
// STORAGE_MODELSLIST has no default and tries the model file's stem third. The firmware answers CFG_CHECKLIST_FILE with
// the first that exists; the app applies the same rule itself on firmware without the field (1.3.0).
// KEEP IN SYNC with the app: shared/.../ModelChecklist.kt (fileCandidates) and its test vectors (same table as below,
// ue_checklist_test.cpp).
//
// Failsafe: failsafeChannels[] holds -lim..+lim (lim 1024, or 1536 with extended limits) or one of EdgeTX's two
// special values, HOLD 2000 and NO PULSES 2001 (dataconstants.h:403). Anything between +lim and HOLD is refused, as
// EdgeTX's own editor never stores it (model_failsafe.cpp:76 resets it to 0).
//
// Pure functions, host-tested (ue_checklist_test.cpp); the firmware calls them from ue_cfg_checklist.cpp and
// ue_cfg_failsafe.cpp.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace uechecklist {

static constexpr const char* DIR = "/MODELS/";
static constexpr const char* EXT = ".txt";
static constexpr uint8_t PATH_MAX_LEN = 63;   // fits a CONFIG_VALUE string (64 bytes)

// strcat_zchar(dest, name, size, spaceSym, defaultName, ...): the name up to its last non-NUL byte, each spaceSym in
// it as '_'; an empty name gives defaultName + two digits of defaultIdx (defaultName null = nothing). Writes a C string
// into out (cap >= size + 1 and >= strlen(defaultName) + 3); returns its length (to the first NUL, as fopen sees it).
inline uint8_t stem(const char* name, uint8_t size, char spaceSym, const char* defaultName, uint8_t defaultIdx, char* out)
{
  int len = 0;
  for (int i = size - 1; i >= 0; --i) if (name[i]) { len = i + 1; break; }
  for (int i = 0; i < len; ++i) out[i] = (name[i] == spaceSym) ? '_' : name[i];
  out[len] = 0;
  if (len == 0 && defaultName) {
    while (defaultName[len]) { out[len] = defaultName[len]; ++len; }
    out[len++] = (char)('0' + defaultIdx / 10);
    out[len++] = (char)('0' + defaultIdx % 10);
    out[len] = 0;
  }
  uint8_t n = 0; while (out[n]) ++n;
  return n;
}

// "/MODELS/" + stem + ".txt" into out[PATH_MAX_LEN + 1]; returns the length, 0 if it doesn't fit.
inline uint8_t path(const char* stemStr, char* out)
{
  uint8_t n = 0;
  for (const char* p = DIR; *p; ++p) out[n++] = *p;
  for (const char* p = stemStr; *p; ++p) { if (n + 4 >= PATH_MAX_LEN) return 0; out[n++] = *p; }
  for (const char* p = EXT; *p; ++p) out[n++] = *p;
  out[n] = 0;
  return n;
}

// Candidate k (0 = as stored, 1 = spaces as '_') of a radio without STORAGE_MODELSLIST. defaultName: STR_MODEL;
// currModel: g_eeGeneral.currModel (the file is model<currModel, 2 digits>.yml). Returns the path length, 0 if none.
inline uint8_t candidate(uint8_t k, const char* name, uint8_t size, const char* defaultName, uint8_t currModel, char* out)
{
  if (k > 1) return 0;
  char s[64];
  if (size > 48) size = 48;
  stem(name, size, k == 0 ? (char)0 : ' ', defaultName, (uint8_t)(currModel + 1), s);
  return path(s, out);
}

}  // namespace uechecklist

namespace uefailsafe {

static constexpr int16_t HOLD = 2000;      // FAILSAFE_CHANNEL_HOLD
static constexpr int16_t NOPULSE = 2001;   // FAILSAFE_CHANNEL_NOPULSE

// The editor's range: +-1024, +-1536 with extended limits (model_failsafe.cpp:51).
inline int16_t limit(bool extendedLimits) { return extendedLimits ? (int16_t)(512 * 150 / 100 * 2) : (int16_t)1024; }

// A value the failsafe editor can store.
inline bool valid(int16_t v, bool extendedLimits)
{
  if (v == HOLD || v == NOPULSE) return true;
  int16_t lim = limit(extendedLimits);
  return v >= -lim && v <= lim;
}

// Rows of PAGE_FAILSAFE: channels 0 .. the end of the furthest Custom-failsafe module's range (start + count), capped.
// ends[m] = channelsStart + sentModuleChannels for a module in Custom mode, else 0.
inline uint8_t pageChannels(const uint8_t* ends, uint8_t numModules, uint8_t maxChannels)
{
  uint8_t n = 0;
  for (uint8_t m = 0; m < numModules; ++m) if (ends[m] > n) n = ends[m];
  return n > maxChannels ? maxChannels : n;
}

}  // namespace uefailsafe
