// SPDX-License-Identifier: GPL-2.0-only
// Host test for the checklist name rule and the failsafe value encoding (ue_checklist.h). Not compiled into the firmware.
//   c++ -std=c++17 -Wall -Wextra -o /tmp/ue_checklist_test ue_checklist_test.cpp && /tmp/ue_checklist_test
#include "ue_checklist.h"
#include <cstdio>
#include <cstring>
#include <string>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

// SHARED TEST VECTORS — the same table is in the app (ModelChecklistTest.kt, CHECKLIST_VECTORS); change both together.
// name (as the model file / g_model.header.name holds it, NUL-padded to LEN_MODEL_NAME) | currModel | as stored | spaces as '_'
static const char* const VECTORS[] = {
  "Plane|1|/MODELS/Plane.txt|/MODELS/Plane.txt",
  "My Plane|1|/MODELS/My Plane.txt|/MODELS/My_Plane.txt",
  "|1|/MODELS/MODEL02.txt|/MODELS/MODEL02.txt",
  "|0|/MODELS/MODEL01.txt|/MODELS/MODEL01.txt",
  "|59|/MODELS/MODEL60.txt|/MODELS/MODEL60.txt",
  "Trailing  |3|/MODELS/Trailing  .txt|/MODELS/Trailing__.txt",
  " Lead|5|/MODELS/ Lead.txt|/MODELS/_Lead.txt",
  "   |2|/MODELS/   .txt|/MODELS/___.txt",
  "ABCDEFGHIJKLMNO|9|/MODELS/ABCDEFGHIJKLMNO.txt|/MODELS/ABCDEFGHIJKLMNO.txt",
  "a b c|0|/MODELS/a b c.txt|/MODELS/a_b_c.txt",
};

static std::string field(const char* row, int k)
{
  std::string s(row); size_t at = 0;
  for (int i = 0; i < k; ++i) at = s.find('|', at) + 1;
  size_t end = s.find('|', at);
  return s.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

int main()
{
  const uint8_t LEN = 15;   // LEN_MODEL_NAME (taranis X9D+/QX7)
  for (const char* row : VECTORS) {
    std::string nm = field(row, 0);
    char name[LEN] = {0};
    memcpy(name, nm.data(), nm.size());
    uint8_t cm = (uint8_t)std::stoi(field(row, 1));
    for (uint8_t k = 0; k < 2; ++k) {
      char out[uechecklist::PATH_MAX_LEN + 1];
      uint8_t n = uechecklist::candidate(k, name, LEN, "MODEL", cm, out);
      std::string want = field(row, 2 + k);
      if (want != out || n != want.size()) { std::printf("FAIL vector \"%s\" spelling %d: got \"%s\"\n", row, k, out); ++fails; }
    }
  }
  char out[uechecklist::PATH_MAX_LEN + 1];
  CHECK(uechecklist::candidate(2, "x", 1, "MODEL", 0, out) == 0);   // only two spellings on these radios
  // an internal NUL with spaces kept (spelling 0 makes it '_', spelling 1 leaves it: the name ends there)
  { char nm[15] = {'A', 0, 'B'}; CHECK(uechecklist::candidate(0, nm, 15, "MODEL", 0, out) && !strcmp(out, "/MODELS/A_B.txt"));
    CHECK(uechecklist::candidate(1, nm, 15, "MODEL", 0, out) && !strcmp(out, "/MODELS/A.txt")); }

  using namespace uefailsafe;
  CHECK(limit(false) == 1024 && limit(true) == 1536);
  CHECK(valid(0, false) && valid(1024, false) && valid(-1024, false) && !valid(1025, false) && !valid(-1025, false));
  CHECK(valid(1536, true) && !valid(1537, true) && valid(-1536, true));
  CHECK(valid(HOLD, false) && valid(NOPULSE, false) && !valid(1999, true) && !valid(2002, false) && !valid(-2000, false));
  { uint8_t e[2] = {0, 0}; CHECK(pageChannels(e, 2, 32) == 0); }
  { uint8_t e[2] = {8, 0}; CHECK(pageChannels(e, 2, 32) == 8); }
  { uint8_t e[2] = {8, 24}; CHECK(pageChannels(e, 2, 32) == 24); }
  { uint8_t e[2] = {40, 0}; CHECK(pageChannels(e, 2, 32) == 32); }

  if (fails) { std::printf("%d failed\n", fails); return 1; }
  std::printf("ue_checklist_test: all passed (%zu name vectors)\n", sizeof(VECTORS) / sizeof(VECTORS[0]));
  return 0;
}
