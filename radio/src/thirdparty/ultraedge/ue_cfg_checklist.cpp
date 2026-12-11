// SPDX-License-Identifier: GPL-2.0-only
// R-COMPANION-GAPS (a): model checklist (CFG_CHECKLIST_SHOW / _INTERACTIVE / _FILE); rows after Model Setup's own.
//
// The hook contract, the ids this area owns (uecfg::areaOf, ue_cfg_route.h) and the pages whose rows it adds are in
// ue_cfg_core.h. Every setter calls what EdgeTX's own menu calls (COMPANION-GAPS-PLAN.md §1).
//
// The companion UI has no text viewer (s26 trims view_text.cpp): at model load the WCS_CHECK_CHECKLIST check holds
// (warning_checks.cpp:386; GUI is on in the `ue` build) until a key or the app's MSG_ALERT_ACK of alert 6, which takes
// the same acknowledgeWarningCheck() path (alerts.cpp:366). The app reads the text itself: CFG_CHECKLIST_FILE names the
// file modelHasNotes() would open (gui_common.cpp:1570) and the app pulls it with SD_PULL.
// "Interactive" (lines starting with '=' are ticked one by one before the viewer can be left, view_text.cpp:142) does
// nothing on the radio here (any key passes the check); the app honours it in its own viewer.
#include "ue_cfg_core.h"
#include "ue_checklist.h"

using namespace ultraedge;

// The checklist file the radio would open for the active model: its path into out; length 0 = none on the card.
static uint8_t ueChecklistFile(char* out)
{
  for (uint8_t k = 0;; ++k) {
    uint8_t n;
#if !defined(STORAGE_MODELSLIST)
    n = uechecklist::candidate(k, modelHeaders[g_eeGeneral.currModel].name, LEN_MODEL_NAME, STR_MODEL, g_eeGeneral.currModel, out);
#else
    char s[LEN_MODEL_NAME + 1];
    if (k < 2) { uechecklist::stem(g_model.header.name, LEN_MODEL_NAME, k == 0 ? (char)0 : ' ', nullptr, 0, s); n = uechecklist::path(s, out); }
    else if (k == 2) {   // gui_common.cpp:1586: the model file's stem
      uint8_t i = 0;
      for (; i < LEN_MODEL_NAME && g_eeGeneral.currModelFilename[i] && g_eeGeneral.currModelFilename[i] != '.'; ++i) s[i] = g_eeGeneral.currModelFilename[i];
      s[i] = 0; n = uechecklist::path(s, out);
    } else n = 0;
#endif
    if (!n) { out[0] = 0; return 0; }
    if (isFileAvailable(out)) return n;
  }
}

bool ueCfgChecklistGet(uint16_t id, uint8_t* out, size_t& n)
{
  switch (id) {
    case CFG_CHECKLIST_SHOW:        n = vBool(id, g_model.displayChecklist, out); return true;
    case CFG_CHECKLIST_INTERACTIVE: n = vBool(id, g_model.checklistInteractive, out); return true;
    case CFG_CHECKLIST_FILE: {
      char p[uechecklist::PATH_MAX_LEN + 1];
      uint8_t len = ueChecklistFile(p);
      n = cfgValuePayload(id, T_STR, (const uint8_t*)p, len, out);   // "" = this model has no checklist file
      return true;
    }
    default: return false;
  }
}

// model_setup.cpp:1232 / 1236: editCheckBox on the bit (checkIncDec marks the model dirty).
bool ueCfgChecklistSet(uint16_t id, uint8_t type, const uint8_t* d, uint8_t len, uint8_t& nack)
{
  if (id == CFG_CHECKLIST_FILE) { nack = NACK_BAD_TYPE; return true; }   // read-only
  if (id != CFG_CHECKLIST_SHOW && id != CFG_CHECKLIST_INTERACTIVE) return false;
  if (type != T_BOOL || len != 1) { nack = NACK_BAD_TYPE; return true; }
  if (id == CFG_CHECKLIST_SHOW) g_model.displayChecklist = d[0] ? 1 : 0;
  else g_model.checklistInteractive = d[0] ? 1 : 0;
  storageDirty(EE_MODEL);
  nack = 0;
  return true;
}

// Model Setup tail (EdgeTX: the two check boxes under Pre-flight checks, model_setup.cpp:1231). A 1.8.1 app draws a
// top-level T_BOOL as an On/Off item, so both rows work there too. CFG_CHECKLIST_FILE is never a row: an old app would
// draw a T_STR as an editable name box; the app asks for it with CONFIG_READ.
bool ueCfgChecklistRow(uint16_t page, uint16_t idx, RowDef& r, char* buf)
{
  (void)buf;
  if (page != PAGE_MODEL_SETUP) return false;
  switch (idx) {
    case 0: mkField(r, CFG_CHECKLIST_SHOW, T_BOOL, 0, 1, 1, "Display checklist", "", nullptr, 0, IC_GENERAL); return true;
    case 1: mkField(r, CFG_CHECKLIST_INTERACTIVE, T_BOOL, 0, 1, 1, "Interactive checklist", "", nullptr, 0, IC_GENERAL); return true;
    default: return false;
  }
}
