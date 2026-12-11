// UltraEdge 3.x port: the rules the companion overlay applies to what arrives from the link (ue3x-sec).
//
// Security review 2026-11-21 (see the UltraEdge 3.x notes). Everything here is plain logic on
// numbers and bytes: which message needs an attached peer, which write is refused while the model may be live, the
// shape of a one-function YAML message, the name of a model file to restore. It is kept out of companion_emit.cpp so
// that the native tests (radio/src/tests/ue3x_model_access.cpp) run it; the overlay only supplies the inputs.
//
// Nothing here changes a message format or a constant of protocol.h.
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "../../radio/src/thirdparty/ultraedge/protocol.h"
#include "../../radio/src/thirdparty/ultraedge/ue_cfg_route.h"

namespace ue3xsec {

// ---- S-08 / S-28: what a peer may ask before it has said HELLO --------------------------------------------------------
// HELLO itself, the keepalive, three reads that describe the firmware and not the pilot (the page list, the value
// anchors, the radio info with its unique id blanked: see uidMayLeave), and the stream subscriptions. Every other
// request from the phone needs the ATTACHED state and is answered NACK_NOT_ATTACHED without it.
inline bool allowedBeforeAttach(uint8_t type)
{
  using namespace ultraedge;
  switch (type) {
    case MSG_HELLO: case MSG_HELLO_ACK: case MSG_HEARTBEAT:
    case MSG_GET_PAGES: case MSG_GET_CAPS: case MSG_GET_RADIO_INFO:
    case MSG_SUB_SET: case MSG_SUB_CLEAR:
      return true;
    default:
      return false;
  }
}

// A request of the phone that is refused (and answered) while not attached. Replies of the phone to our own
// transfers (ACK, NACK, BULK_ACK, BULK_ABORT) and message numbers we do not know are not answered: they are dropped.
inline bool isPhoneRequest(uint8_t type)
{
  using namespace ultraedge;
  switch (type) {
    case MSG_KEY: case MSG_TOUCH:
    case MSG_CONFIG_READ: case MSG_CONFIG_WRITE:
    case MSG_TELEM_PUSH: case MSG_UX_OWNER:
    case MSG_DESCRIBE_PAGE: case MSG_LIST_OP:
    case MSG_GET_TELECAT: case MSG_TELE_DISCOVER:
    case MSG_SD_LIST: case MSG_SD_PULL: case MSG_SD_LIST_NEWEST: case MSG_SD_DIR:
    case MSG_SD_DELETE: case MSG_SD_MKDIR:
    case MSG_GF_SET: case MSG_SF_SET:
    case MSG_GET_HW:
    case MSG_CAL: case MSG_MOD_ACTION: case MSG_TRIM_OP:
    case MSG_MODEL_PULL:
    // (not MODEL_PUSH_BEGIN / DATA / END: they answer with MODEL_PUSH_ACK, which carries the transfer id. BEGIN
    // refuses a peer that is not attached itself, and without a BEGIN there is no push for DATA and END to act on.)
    case MSG_MODEL_SELECT: case MSG_MODEL_COPY: case MSG_MODEL_NEW: case MSG_MODEL_DELETE:
    case MSG_ALERT_ACK:   // ue3x-alerts
      return true;
    default:
      return false;
  }
}

// True if the frame is to be refused with NACK_NOT_ATTACHED before any handler sees it.
inline bool refusedNotAttached(uint8_t type, bool attached)
{
  return !attached && isPhoneRequest(type) && !allowedBeforeAttach(type);
}

// S-28: the radio's unique id goes out only to an attached peer (the field keeps its place, filled with zeros).
inline bool uidMayLeave(bool attached) { return attached; }

// ---- S-19: work per tick ------------------------------------------------------------------------------------------------
// A request that walks a folder, opens a file or flushes the model to the card. The receive loop stops after one of
// these and goes on at the next tick; the frames behind it stay in the receive ring. A model push's DATA frames are not
// in this list: a save is many of them per tick by design.
inline bool isSdHeavy(uint8_t type)
{
  using namespace ultraedge;
  switch (type) {
    case MSG_SD_LIST: case MSG_SD_PULL: case MSG_SD_LIST_NEWEST: case MSG_SD_DIR:
    case MSG_SD_DELETE: case MSG_SD_MKDIR:
    case MSG_MODEL_PULL:
    case MSG_MODEL_PUSH_BEGIN: case MSG_MODEL_PUSH_END:
    case MSG_MODEL_SELECT: case MSG_MODEL_COPY: case MSG_MODEL_NEW: case MSG_MODEL_DELETE:
      return true;
    default:
      return false;
  }
}
// Frames handed to the handlers per tick at most (a windowed model save lands about 13 DATA frames per tick)
static const uint8_t MAX_FRAMES_PER_TICK = 24;

// ---- S-02: "may the model be live?" -------------------------------------------------------------------------------------
// A receiver may be listening to this radio right now: telemetry is coming in (a receiver is linked), or a module is
// binding or range-checking. Owner 2026-11-21: the stick position is no longer part of it. "Throttle not idle" made a
// centred stick on the bench count as live, which refused calibration and the app's saves; on-radio EdgeTX gates none
// of this.
inline bool modelMayBeLive(bool telemetryStreaming, bool moduleInBindOrRange)
{
  return telemetryStreaming || moduleInBindOrRange;
}

// S-02 / S-15 / S-23: the typed writes refused (NACK_UNSAFE) while the model may be live. "The dangerous few": what
// stops or redirects the RF, swaps or reverses a control, moves the test that says whether the throttle is idle, or
// changes how the radio is reached. Everything else (mixes, inputs, logical switches, special functions, curves,
// GVars, trims, names, sound, backlight) stays writable in flight.
//   numModules: NUM_MODULES of the build (module field ids are CFG_MOD_BASE | module << 4 | ModSub)
inline bool cfgRefusedWhileLive(uint16_t id, uint8_t numModules)
{
  using namespace ultraedge;
  switch (id) {
    case CFG_THR_REVERSED:    // throttle direction
    case CFG_GEN_STICK_MODE:  // which stick is which
    case CFG_PRE_THRCUST:     // the two settings that define "throttle idle" for the start-up check
    case CFG_PRE_THRPOS:
    case CFG_GEN_USB_MODE:    // S-23: how the radio is reached at the next plug
    case CFG_GEN_AUX1_MODE:   // S-23: the wireless port on or off
    // R-COMPANION-GAPS (reserved by F, filled by the batches): what redirects the RF or the link
    case CFG_FS_SET_ALL:      // (a) "channels => failsafe"
    case CFG_GEN_INT_MODULE:  // (f) internal module type
    case CFG_GEN_INT_BAUD:    // (f) internal module baud rate
    case CFG_GEN_ANTENNA:     // (f) external antenna
      return true;
    default:
      break;
  }
  // every module field: type (also the bay route), channel range, failsafe mode
  if (id >= CFG_MOD_BASE && id < (uint32_t)CFG_MOD_BASE + ((uint32_t)numModules << 4)) return true;
  // output reverse of any channel
  if (id >= CFG_OUT_BASE && id < CFG_OUTROW_BASE && (id & 0x0F) == OUT_REVERSE) return true;
  // R-COMPANION-GAPS families, refused over their whole span so a sub-field added later is refused by default:
  // failsafe values (a), serial port mode / power (f), switch type (e); flex inputs (e) except their name.
  if (uecfg::inSpan(id, CFG_FS_BASE, uecfg::FS_SPAN)) return true;
  if (uecfg::inSpan(id, CFG_SER_BASE, uecfg::SER_SPAN)) return true;
  if (uecfg::inSpan(id, CFG_SWTYPE_BASE, uecfg::SWTYPE_SPAN)) return true;
  if (uecfg::inSpan(id, CFG_FLEX_BASE, uecfg::FLEX_SPAN)) return (id & 0x0F) != FX_NAME;
  return false;
}

// R-COMPANION-GAPS Q1 (owner 2026-12-08): a whole-model save of the active model while it may be live goes through, but
// the radio keeps its own RF module settings and failsafe: a typed write of those is refused while live, and a model
// file must not be the way round that. take() before the file is read (with the live answer of that moment), putBack()
// after: true if the file's values differed and the radio's were put back (the caller marks the model dirty so the card
// gets the kept values, and flags the push ACK, PUSH_ACK_KEPT_RF). Model = ModelData (template so it is testable alone).
// Use it as a static instance only (no constructor; zero-initialised).
template <class Model>
struct LiveRfKeep {
  decltype(Model::moduleData) md;
  decltype(Model::failsafeChannels) fs;
  decltype(((Model*)nullptr)->header.modelId) rx;   // receiver numbers (R-COMPANION-GAPS b): not in moduleData
  bool armed;   // no initializer: a static instance is zero-initialised (no start-up code); use it as a static
  void take(const Model& m, bool live)
  {
    armed = live;
    if (!live) return;
    memcpy(md, m.moduleData, sizeof(md));
    memcpy(fs, m.failsafeChannels, sizeof(fs));
    memcpy(rx, m.header.modelId, sizeof(rx));
  }
  bool putBack(Model& m)
  {
    if (!armed) return false;
    armed = false;
    bool differed = memcmp(md, m.moduleData, sizeof(md)) != 0 || memcmp(fs, m.failsafeChannels, sizeof(fs)) != 0 ||
                    memcmp(rx, m.header.modelId, sizeof(rx)) != 0;
    memcpy(m.moduleData, md, sizeof(md));
    memcpy(m.failsafeChannels, fs, sizeof(fs));
    memcpy(m.header.modelId, rx, sizeof(rx));
    return differed;
  }
  void disarm() { armed = false; }
};

// S-02 amendment (owner 2026-12-01): Bind and Range test from the app work while a receiver is linked, as on the radio:
// a range check needs the receiver linked, and companion builds have no on-radio module page. Refused only while a module
// is already binding or range-checking (one at a time). Stop always works.
//   act: 0 stop, 1 bind, 2 range
inline bool modActionRefused(uint8_t act, bool moduleInBindOrRange)
{
  return act != 0 && moduleInBindOrRange;
}

// S-22: a module sends `count` channels from `start` (0-based): they must all exist.
inline bool channelRangeOk(unsigned start, unsigned count, unsigned maxChannels)
{
  return count >= 1 && start < maxChannels && count <= maxChannels - start;
}

// ---- S-07: the shape of an SF_SET / GF_SET text ---------------------------------------------------------------------------
// The message carries one special function as YAML and names its index. The text is handed to EdgeTX's YAML reader,
// which goes wherever the text leads: so the text may be nothing but
//     customFn:
//       <idx>:
//         <field>: <value>      (any number of these, all at one deeper indent)
// over all `n` bytes. Refused: a NUL, tab or carriage return anywhere; a second key at the top; an entry line that is
// not exactly "  <idx>:" or that appears twice; a field line before the entry line; field lines at different indents;
// a list item ("- ..."); an empty line with text behind it (empty lines at the very end are fine).
inline bool fnYamlShapeOk(const char* buf, size_t n, uint8_t idx)
{
  static const char head[] = "customFn:";
  const size_t headLen = sizeof(head) - 1;
  for (size_t i = 0; i < n; i++) {
    char c = buf[i];
    if (c == 0 || c == '\t' || c == '\r') return false;
  }
  // "  <idx>:"
  char want[8]; size_t wl = 0;
  want[wl++] = ' '; want[wl++] = ' ';
  if (idx >= 100) want[wl++] = (char)('0' + idx / 100);
  if (idx >= 10) want[wl++] = (char)('0' + (idx / 10) % 10);
  want[wl++] = (char)('0' + idx % 10);
  want[wl++] = ':';

  size_t pos = 0, lineNo = 0, fieldIndent = 0;
  bool entrySeen = false;
  while (pos < n) {
    size_t end = pos; while (end < n && buf[end] != '\n') end++;
    size_t L = end - pos;
    const char* line = buf + pos;
    if (lineNo == 0) {
      if (L != headLen) return false;
      for (size_t i = 0; i < headLen; i++) if (line[i] != head[i]) return false;
    } else {
      if (L == 0) {                                   // an empty line: only newlines may follow
        for (size_t i = end; i < n; i++) if (buf[i] != '\n') return false;
        break;
      }
      size_t ind = 0; while (ind < L && line[ind] == ' ') ind++;
      if (ind == L) return false;                     // spaces only
      if (line[ind] == '-') return false;             // a list item
      if (ind == 2) {
        if (entrySeen || L != wl) return false;
        for (size_t i = 0; i < wl; i++) if (line[i] != want[i]) return false;
        entrySeen = true;
      } else if (ind > 2) {
        if (!entrySeen) return false;
        if (fieldIndent == 0) fieldIndent = ind;
        else if (ind != fieldIndent) return false;
      } else {
        return false;                                 // indent 0 or 1: another key, or an entry in disguise
      }
    }
    lineNo++;
    pos = end + 1;                                    // past the newline (a text may end without one)
  }
  return lineNo >= 1;
}

// ---- S-16: the file name of a model to restore ------------------------------------------------------------------------------
// The name becomes a path under /MODELS and an entry of labels.yml. Accepted: 1 to (maxLen - 4) characters out of
// A-Z a-z 0-9 _ - and then ".yml". So no path separator, no "..", no second dot, no control byte, no quote.
inline bool restoreNameOk(const char* name, size_t len, size_t maxLen)
{
  if (len < 5 || len > maxLen) return false;
  size_t stem = len - 4;
  if (name[stem] != '.' || name[stem + 1] != 'y' || name[stem + 2] != 'm' || name[stem + 3] != 'l') return false;
  for (size_t i = 0; i < stem; i++) {
    char c = name[i];
    bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (!ok) return false;
  }
  return true;
}

// ---- S-14: the folders whose files the radio runs --------------------------------------------------------------------------
// /SCRIPTS and /WIDGETS stay writable (the app's file manager, ADR-0059, is a documented feature), but not while the
// model may be live: a script written there can be started by a special function or already be running.
inline bool isScriptPath(const char* p)
{
  static const char* const roots[] = { "/SCRIPTS/", "/WIDGETS/" };
  for (const char* r : roots) {
    size_t i = 0;
    for (; r[i]; i++) {
      char a = p[i]; if (a >= 'a' && a <= 'z') a = (char)(a - 32);
      if (a != r[i]) break;
    }
    if (!r[i]) return true;
  }
  return false;
}

// ---- S-20: a push that is too large, or was left open -----------------------------------------------------------------------
static const uint32_t MAX_MODEL_PUSH_BYTES = 256u * 1024u;         // a model file (a QX7 model with every list full is about 90 KB)
static const uint32_t MAX_FILE_PUSH_BYTES  = 16u * 1024u * 1024u;  // any other file (sounds, images)
static const uint32_t PUSH_IDLE_TIMEOUT_MS = 5000;                 // no DATA for this long: the push is dropped

inline bool pushSizeOk(uint32_t total, bool isModel)
{
  return total <= (isModel ? MAX_MODEL_PUSH_BYTES : MAX_FILE_PUSH_BYTES);
}
inline bool pushTimedOut(uint32_t nowMs, uint32_t lastDataMs)
{
  return (uint32_t)(nowMs - lastDataMs) > PUSH_IDLE_TIMEOUT_MS;
}

// ---- S-29: digits of a model number ("modelNN.yml") without running over an int ---------------------------------------------
// Returns the number, or -1 when there is none or it has more than 3 digits.
inline int modelNumberFromName(const char* fn)
{
  const char* p = fn; while (*p && (*p < '0' || *p > '9')) p++;
  if (!*p) return -1;
  int v = 0, digits = 0;
  while (*p >= '0' && *p <= '9') { if (++digits > 3) return -1; v = v * 10 + (*p - '0'); p++; }
  return v;
}

}  // namespace ue3xsec
