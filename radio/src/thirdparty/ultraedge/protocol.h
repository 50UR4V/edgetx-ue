// UltraEdge Companion Protocol — core codec (embedded-safe C++11)
//
// Design constraints (so this same code compiles into EdgeTX firmware AND builds
// standalone on a desktop/CI):
//   * No dynamic allocation, no STL containers, no exceptions, no RTTI.
//   * Caller owns all buffers; the codec never allocates.
//   * Pure logic — no USB/OS/target dependencies. The transport (USB-CDC on the
//     radio, Android USB host on the phone) feeds bytes in and takes bytes out.
//
// See docs/01-companion-protocol.md for the design rationale. This header is the
// authoritative wire definition for Phase 2 (structured path).
//
// Copyright (c) 2026 Sourav Karmakar (UltraEdge). Released under the MIT License — the same reference codec is
// published at github.com/50UR4V/ue-protocol. MIT code is GPL-2.0 compatible, so it builds into EdgeTX firmware.
// SPDX-License-Identifier: MIT

#ifndef ULTRAEDGE_PROTOCOL_H
#define ULTRAEDGE_PROTOCOL_H

#include <stdint.h>
#include <stddef.h>

namespace ultraedge {

// ---- Protocol version -------------------------------------------------------
// Bump PROTO_VERSION on any wire-breaking change. Handshake negotiates to the
// lowest common version; mismatched frames are dropped (never half-applied).
//   v1: flat self-describing pages (Model Setup, 8-ch Outputs)
//   v2: generalized UI engine (docs/10) — 16-bit page ids, LINK rows for
//       list->detail navigation, server-side conditional visibility, and an
//       ACK "restructure" hint so the app re-describes when a write changes
//       which rows are visible. Mirrors EdgeTX colorlcd model menus.
//   v3: named-value catalogs (docs/12) — T_REF fields carry a catalog id; the
//       radio emits Source/Switch/Curve name catalogs (its own getSourceString
//       etc.) so the phone shows real EdgeTX names in a picker, not raw indices.
//   v4: typed value model (docs/protocol/PROTOCOL-V4.md) — self-describing TYPED value
//       model (one telemetry frame carries every value kind: scalar/text/gps/
//       datetime/cells/…), feature-bit capability negotiation via Hello.caps, and
//       (later phases) EVENT class, BULK transfer, model-file pull/push. Gated by
//       caps so a v3 peer still works. THIS phase: typed telemetry + caps.
static const uint8_t PROTO_VERSION = 4;

// ---- Framing constants (HDLC-style) ----------------------------------------
// Frame on the wire:  SOF  <escaped: VER TYPE SEQ LEN_L LEN_H PAYLOAD... CRC_L CRC_H>
// CRC16-CCITT is computed over the UNescaped header+payload (VER..PAYLOAD).
static const uint8_t SOF        = 0x7E; // start-of-frame flag
static const uint8_t ESC        = 0x7D; // escape byte
static const uint8_t ESC_XOR    = 0x20; // escaped byte = original ^ 0x20

static const size_t  MAX_PAYLOAD = 512;  // fits F205 USB-CDC comfortably (see rate assessment)
static const size_t  HEADER_LEN  = 5;    // VER TYPE SEQ LEN_L LEN_H
static const size_t  CRC_LEN     = 2;
// Worst case on the wire: SOF + fully-escaped (header+payload+crc)
static const size_t  MAX_FRAME_WIRE = 1 + 2 * (HEADER_LEN + MAX_PAYLOAD + CRC_LEN);

// ---- Message types ----------------------------------------------------------
enum MsgType : uint8_t {
  MSG_HELLO       = 0x01, // both directions: {proto_ver(1), fw_ver(4), role(1), caps(4)}
  MSG_HELLO_ACK   = 0x02, // reply to HELLO, same payload shape
  MSG_HEARTBEAT   = 0x03, // keepalive, empty payload

  MSG_CHANNELS    = 0x10, // radio->phone: {count(1), int16 value * count}
  MSG_TELEMETRY   = 0x11, // radio->phone. V2 (caps CAP_TELEM_TYPED): TYPED {u8 count, [u16 id, u8 kind,
                          //   u8 len, payload[len]]} — every value kind in one frame (docs/protocol §5).
                          //   Legacy (v3 peer): {u8 count, [u16 id, i32 value]}. Kind from ValueKind.
  MSG_LUA_DATA    = 0x12, // radio->phone: LUA-required superset (Phase 2+: fields TBD)
  MSG_SOURCES     = 0x15, // radio->phone: {u8 count, [u16 mixsrc, i16 value]} live sticks/pots/switches (docs/37)
  MSG_SF_FIRED    = 0x16, // radio->phone: {u8 sf_index, u8 func, i32 value, u8 nameLen, name} UX-plane SF fired (B4b, docs/37)
  MSG_TELEMETRY2  = 0x18, // DEPRECATED in V2 (folded into typed MSG_TELEMETRY). Kept for a v3 peer only.
                          //   radio->phone: {u8 count, [u16 id, u8 kind, u8 len, payload[len]]} compound+text
                          //   sensors (docs/ARCH §3, docs/40). kind=1 GPS: len=8 → i32 lat, i32 lon (deg×1e6).
                          //   kind=2 TEXT: len ASCII bytes (FM flight mode etc. — getValue() returns the string).
  MSG_AUDIO       = 0x17, // radio->phone: unified audio (P2, docs/ARCH §4). Taps AudioQueue::playFile/playTone so
                          //   EVERY EdgeTX sound (system prompts, number call-outs, SF, Lua playFile) funnels here
                          //   with a fully-resolved path. Payload: {u8 kind, ...} — see AudioKind below. Unbudgeted
                          //   (CLASS_CONTROL): low-volume + latency-sensitive, must not be dropped by the class-2 cap.
  MSG_UX_OWNER    = 0x53, // phone->radio: {u8 present} the app asserts it owns UX-plane SF output (B4b)
  MSG_TELEM_RAW   = 0x14, // radio->phone: {u8 proto, u8 len, bytes[len]} raw SPort/CRSF passthrough
                          // bytes from the radio's telemetry queue — the app replays them into its
                          // Lua sportTelemetryPop()/crossfireTelemetryPop() FIFO (docs/32). proto:
                          // 0=none 1=SPORT 2=CRSF. Transparent byte-pipe: framing is the app's Lua.
  MSG_HOME        = 0x13, // radio->phone: main-view telemetry for the app Home screen.
                          // Layout: {u8 nTrim, i16 trim*nTrim, u8 nStick, i16 stick*nStick,
                          //          u8 nTimer, i32 timerSec*nTimer, u8 nSw, i8 swPos*nSw,
                          //          u8 flags, u8 rssi, u8 txBattDeci(=V*10), u8 fmId, u8 stickMode}.
                          // trims are in DISPLAY-SLOT order LH,LV,RV,RH (mode already applied);
                          // sticks are physical slots LH,LV,RV,RH (throttle-reverse applied to the
                          // throttle vertical). EdgeTX internal units (±1024). App owns all
                          // labels/scaling — no strings on the wire (docs/13).

  MSG_KEY         = 0x20, // phone->radio: {keycode(1), event(1)}  -- GATED on ATTACHED
  MSG_TOUCH       = 0x21, // phone->radio: TouchState mirror       -- GATED on ATTACHED

  MSG_CONFIG_READ = 0x30, // phone->radio: {u16 field_id}  request a config item
  MSG_CONFIG_WRITE= 0x31, // phone->radio: {u16 field_id, u8 type, u8 len, bytes} set -- GATED on ATTACHED
  MSG_CONFIG_VALUE= 0x32, // radio->phone: {u16 field_id, u8 type, u8 len, bytes} current value

  MSG_SUB_SET     = 0x50, // phone->radio: {u8 stream_id, u8 rate_hz} subscribe to a stream
  MSG_SUB_CLEAR   = 0x51, // phone->radio: {u8 stream_id} unsubscribe
  MSG_TELEM_PUSH  = 0x52, // phone->radio: {u8 proto, u8 len, bytes[len]} inject a passthrough frame
                          // toward the RX (Lua sportTelemetryPush/crossfireTelemetryPush). GATED on
                          // ATTACHED. ACK payload {seq, avail} carries output-buffer availability.

  MSG_CONFIG_PAGES    = 0x33, // radio->phone: top-level page list {u8 count, [u16 page_id, u8 icon, str title]}  (v2: page_id u16)
  MSG_GET_PAGES       = 0x34, // phone->radio: request the top-level page list
  MSG_DESCRIBE_PAGE   = 0x35, // phone->radio: {u16 page_id} request rows for a page (v2: u16; any page incl. detail/sub-pages)
  MSG_FIELD_DESC      = 0x36, // radio->phone: one row descriptor (see FieldDesc layout below; v2 adds kind + link target)
  MSG_PAGE_DESC_END   = 0x37, // radio->phone: {u16 page_id} end-of-rows marker for a page  (v2: page_id u16)
  MSG_CONFIG_CHANGED  = 0x38, // radio->phone: {u16 field_id, u8 type, u8 len, bytes} value changed on radio (diff push)

  MSG_GET_CAPS    = 0x39, // phone->radio: request the model/hardware structure (docs/12)
  MSG_CAPS        = 0x3A, // radio->phone: {u8 count, [u8 key, i16 value]} value-space anchors

  MSG_LIST_OP     = 0x3B, // phone->radio: {u16 base, u16 index, u8 op, u16 arg}  -- GATED on ATTACHED
                          // structural list edit (docs/13). base = CFG_*_BASE of the list;
                          // index = item slot; op = ListOp; arg = op-specific (e.g. dest
                          // channel for a new mix). Replies ACK w/ ACK_RESTRUCTURE so the
                          // app re-describes the list, or NACK on range/duplicate error.

  MSG_GET_TELECAT = 0x3C, // phone->radio: request the telemetry sensor catalog (docs/15)
  MSG_TELE_DISCOVER = 0x44, // phone->radio: {u8 on} drive EdgeTX's own sensor discovery
                          //   (allowNewSensors) so found sensors register into the model + persist,
                          //   like the radio's Telemetry menu. ATTACHED-gated. (Bug-1, s11)
  MSG_SD_LIST      = 0x45, // phone->radio: {u8 pathLen, path} list a directory (e.g. /LOGS)   (FL-1, s12)
  MSG_SD_LIST_RESP = 0x46, // radio->phone: {u8 count, [u32 size, u8 nameLen, name]}            (FL-1, s12)
  MSG_SD_PULL      = 0x47, // phone->radio: {u8 pathLen, path, [u32 offset, u32 len]} stream that SD file (or only that
                          //   range, len 0 = to the end: s77, ADR-0069) via BULK(kind=LOG); a ranged BULK_BEGIN ends with
                          //   {u32 start, u32 count} and BULK_END's CRC covers the range (FL-1)
  MSG_SD_LIST_NEWEST      = 0x48, // phone->radio: {u8 pathLen, path, u8 max, u32 beforeTs, u8 nl, beforeName} (ADR-0031, s24)
  MSG_SD_LIST_NEWEST_RESP = 0x49, // radio->phone: {u8 count, u8 flags(b0=more), [u32 size, u32 ts, u8 nl, name]}
  MSG_GET_RADIO_INFO      = 0x4A, // phone->radio: {} request this radio's identity + SF catalog (ADR-0033, s30)
  MSG_GF_SET              = 0x4C, // phone->radio: {u8 index, yaml "customFn:\n  <index>:\n    ..."} one global function (ADR-0038, s36)
  MSG_SF_SET      = 0x4E, // s55 (ADR-0059) phone->radio: {u8 index, i16 swRaw(0x7FFF keep), i16 srcRaw(0x7FFF keep), yaml "customFn:\n  <index>:\n    ..."}
                          //   one MODEL special function through EdgeTX's own YAML parser (as MSG_GF_SET does for global ones)
  MSG_MOD_STATE   = 0x4D, // s45 (ADR-0048) radio->phone: NUM_MODULES x {u8 mode 0 normal/1 bind/2 range, u8 flags b0 telemetry streaming b1 MULTI bind finished b2 beeping, u8 caps b0 bind b1 range}
  // s54 (ADR-0059): the app's file manager on the radio's SD. Lists folders AND files; writes go through MODEL_PUSH_*
  // with kind BULK_SD_FILE (the same windowed, CRC-checked, temp-then-rename path as a model save); delete/mkdir answer
  // ACK/NACK. Writes only under /SOUNDS/ /SCRIPTS/ /WIDGETS/ /IMAGES/ /THEMES/ /LOGS/ (never MODELS/ or RADIO/, never onto a
  // folder's name, never a dot name); writes are ATTACHED-gated, listing is read-only and is not. A file a Lua script holds
  // open for writing is not known to the radio (FatFs has no locking here): don't change files a running script writes.
  MSG_SD_DIR       = 0x56, // phone->radio: {u8 pathLen, path, u16 start} one page of a folder, entries in folder order
  MSG_SD_DIR_RESP  = 0x57, // radio->phone: {u8 reqSeq, u8 count, u8 flags(b0 more, b1 no such folder), u16 next, [u8 attr(b0 dir, b1 name cut), u32 size, u8 nl, name]}
  MSG_SD_DELETE    = 0x59, // phone->radio: {u8 pathLen, path} delete a file or an EMPTY folder -> ACK / NACK
  MSG_SD_MKDIR     = 0x5A, // phone->radio: {u8 pathLen, path} make a folder -> ACK / NACK
  // s56 (ADR-0059): the radio's own hardware names for the app's source/switch pickers — what EdgeTX's menus show
  MSG_GET_HW       = 0x5B, // phone->radio: {} request the switch and analog list
  MSG_HW           = 0x5C, // radio->phone: {u8 reqSeq, u16 firstMultiposSwsrc, u8 nSw, [u8 idx, u8 type(SwitchConfig), u8 nl, name],
                           //   u8 nAn, [u8 kind(0 stick, 1 flex), u8 idx, u8 type(FlexAnalogConfig; 0xFF for sticks), u8 nl, label]}
  // ue3x-alerts (see the UltraEdge 3.x notes): the radio's alert table as state, and the
  // acknowledge of one alert by id and generation. (see the UltraEdge 3.x notes) holds the layout.   // ue3x-alerts
  MSG_ALERTS       = 0x5D, // radio->phone: {u16 seq, u8 count, [u8 id, u8 level, u8 flags, u8 gen, u32 p0, u16 p1]}   // ue3x-alerts
  MSG_ALERT_ACK    = 0x5E, // phone->radio: {u8 id, u8 gen, u8 flags(b0 confirmed)} -> ACK / NACK. GATED   // ue3x-alerts
  MSG_MODEL_CHANGED = 0x55, // s50 (ADR-0053) radio->phone: {u8 nameLen, filename} the active model changed (radio menu, Lua, app select/new)
  MSG_RADIO_INFO          = 0x4B, // radio->phone: {u8 ver=2, u8 uidLen, uid[], u8 n, [u8 func, u8 nl, yamlName], v2: u8 nf, [u8 len, str] (fw, ueVer, ueGit, ueDate, edgetxVer, edgetxGit; s38)}
  MSG_TELECAT     = 0x3D, // radio->phone. V2: {u8 count, [u16 id, u8 value_kind, u8 unit, u8 prec,
                          //   u8 nameLen, name]} — value_kind (ValueKind) added so the app knows each
                          //   sensor's shape. Legacy (v3): no value_kind byte. id = sensor index. The
                          //   app owns the unit->string table + kind->renderer (no strings on wire).

  MSG_AUDIO_EVENT = 0x40, // radio->phone: {event_id(2), param(2)} -- phone owns sound files
  // Calibration (PRD-radio-settings Set 4): drive EdgeTX's own adcCalib* routine. GATED on ATTACHED.
  MSG_CAL      = 0x41, // phone->radio: {u8 op}  0=start(snapshot) 1=set-midpoint 2=store 3=cancel
  MSG_CAL_LIVE = 0x42, // radio->phone: {u8 count, i16[count] raw}  live analog values during calibration
  MSG_MOD_ACTION = 0x43, // phone->radio: {u8 module, u8 action}  0=normal/stop 1=bind 2=range (Set 3c). GATED.
  // s68 (ADR-0066, CAP_TRIMS): the trim commands of EdgeTX's own menus, run with EdgeTX's own functions. GATED.
  MSG_TRIM_OP    = 0x4F, // phone->radio: {u8 op (TrimOp), u8 arg} -> ACK {seq} / NACK {seq, reason}

  // ---- V2 BULK transfer + model file (docs/protocol/PROTOCOL-V4.md §8-9) -----
  // Reliable, chunked transfer for anything bigger than one payload: model/radio YAML (source of
  // truth), later bitmaps/logs. Paced by the BULK byte budget so it can't starve telemetry. On a
  // reliable CDC link we stream + verify a whole-transfer CRC32 at END; a mismatch → app re-pulls.
  MSG_MODEL_PULL  = 0x60, // phone->radio: {u8 which} 0=active model, 1=radio.yml → triggers a BULK xfer
  MSG_BULK_BEGIN  = 0x61, // radio->phone: {u16 xfer_id, u8 kind, u32 total_len, u8 nameLen, name}
  MSG_BULK_DATA   = 0x62, // radio->phone: {u16 xfer_id, u32 offset, u16 len, bytes[len]}
  MSG_BULK_END    = 0x63, // radio->phone: {u16 xfer_id, u8 status, u16 crc16}  status 0=ok (CRC16-CCITT)
  MSG_BULK_ACK    = 0x64, // phone->radio: {u16 xfer_id, u32 next_offset}  flow-control/retransmit (future)
  MSG_BULK_ABORT  = 0x65, // both: {u16 xfer_id, u8 reason}

  // ---- V2 model PUSH (phone->radio; Phase 3, docs/PRD-phase3-model-push) ------
  // The app writes an edited model YAML back as ONE whole checksummed file. The radio streams it into
  // a TEMP file, verifies the whole-file CRC16 (CRC16-CCITT), keeps the previous model as .bak, then
  // atomically renames temp->live and reloads. Any mismatch/IO error -> ACK with a NACK reason, original
  // untouched. Gated on link ATTACHED. Mirrors the pull (MSG_MODEL_PULL/BULK_*) in the other direction.
  MSG_MODEL_PUSH_BEGIN = 0x66, // phone->radio: {u16 xfer_id, u8 kind, u32 total_len, u16 crc16, u8 nameLen, name=pulled model filename}
  MSG_MODEL_PUSH_DATA  = 0x67, // phone->radio: {u16 xfer_id, u32 offset, u16 len, bytes[len]}  (sequential)
  MSG_MODEL_PUSH_END   = 0x68, // phone->radio: {u16 xfer_id}  -> radio verifies + commits (or aborts)
  MSG_MODEL_PUSH_ACK   = 0x69, // radio->phone: {u16 xfer_id, u8 status}  status 0=committed, else NackReason
                               //   R-COMPANION-GAPS (F): a committed save of the active model may end {.., u8 0, u8 flags}
                               //   (byte 3 = 0: no filename; byte 4 = PUSH_ACK_* bits). An older app reads it as plain success.

  // Set 6 — model radio-ops (ADR-0025). ATTACHED-gated; ACK {ref_seq} / NACK {ref_seq, reason}. No PROTO bump.
  MSG_MODEL_SELECT = 0x6A, // phone->radio: {u8 nameLen, filename}  switch active model (native safety-gate)
  MSG_MODEL_COPY   = 0x6B, // phone->radio: {u8 nameLen, filename}  duplicate that model (auto-named copy)
  MSG_MODEL_NEW    = 0x6D, // phone->radio: {} create a blank model (EdgeTX defaults) and make it active (ADR-0038, s36)
  MSG_MODEL_DELETE = 0x6C, // phone->radio: {u8 nameLen, filename}  delete that model (refused if active)

  MSG_ACK         = 0x70, // {ref_seq(1)}
  MSG_NACK        = 0x71, // {ref_seq(1), reason(1)}
};

// BULK transfer content kinds (MSG_BULK_BEGIN.kind).
enum BulkKind : uint8_t {
  BULK_MODEL_YAML = 1,   // active model /MODELS/<curr>.yml
  BULK_RADIO_YAML = 2,   // radio.yml
  BULK_BITMAP     = 3,   // model image (future)
  BULK_LOG        = 4,   // SD log (future)
  BULK_MODEL_NEW  = 5,   // ADR-0027: MODEL_PUSH restores a NEW model file (not the active-model overwrite)
  BULK_SD_FILE    = 6,   // s54 (ADR-0059): MODEL_PUSH writes any file in a writable SD folder; BEGIN's name = the full path
};

// ---- MSG_AUDIO payload kinds (P2 unified audio, docs/ARCH §4) ---------------
// One AudioKind per event, matching the single EdgeTX audio choke point:
//   AUDIO_FILE — AudioQueue::playFile(filename,flags,id): a fully-resolved WAV path (system prompt,
//                number call-out fragment, SF track, or Lua playFile). Payload after kind:
//                {u8 flags, u8 id, u8 nameLen, char name[nameLen]}. flags = EdgeTX PLAY_* low bits
//                (bit PLAY_NOW jumps the queue; PLAY_BACKGROUND = looping background music). id lets
//                the phone honour stopPlay(id) for repeating prompts.
//   AUDIO_TONE — AudioQueue::playTone(freq,len,pause,flags,freqIncr): a beep the phone synthesises.
//                Payload: {u8 flags, u16 freq, u16 len, u16 pause, i8 freqIncr}. (freq is already
//                pitch-adjusted radio-side; the phone just plays it.)
//   AUDIO_STOP_ID   — stopPlay(id): {u8 id}         cancel queued/playing prompt(s) with this id.
//   AUDIO_STOP_ALL  — stopAll():    {}              clear priority+normal contexts.
//   AUDIO_FLUSH     — flush():      {}              clear the fragments FIFO + background/vario.
//   AUDIO_STOP_ID with id AUDIO_BG_STOP / AUDIO_BG_PAUSE / AUDIO_BG_RESUME (s42): background music off / paused /
//                   resumed — EdgeTX has no stop call for background music, so the companion tick derives these.
enum AudioKind : uint8_t {
  AUDIO_FILE     = 1,
  AUDIO_TONE     = 2,
  AUDIO_STOP_ID  = 3,
  AUDIO_STOP_ALL = 4,
  // s42: background music has no stop call in EdgeTX (the mixer just stops mixing when the SF turns off), so the
  // companion tick watches FUNCTION_BACKGND_MUSIC / _PAUSE and sends AUDIO_STOP_ID with these reserved ids
  // (above any SF prompt id). Older apps ignore them (no queued item matches).
  AUDIO_FLUSH    = 5,
};
static const uint8_t AUDIO_BG_STOP   = 0xFE;   // s42: background music switched off
static const uint8_t AUDIO_BG_PAUSE  = 0xFD;   // s42: background music paused (BACKGND_MUSIC_PAUSE on)
static const uint8_t AUDIO_BG_RESUME = 0xFC;   // s42: background music resumed

// ---- Traffic classes (QoS over the single CDC pipe; see docs/08) ------------
// Class derived from message type. Firmware scheduler services 0 > 1 > 2, with a
// byte-budget cap on class 2 so streaming never starves control/config.
enum TrafficClass : uint8_t {
  CLASS_CONTROL = 0, // HELLO/ACK, HEARTBEAT, SUB_*   — tiny, highest priority
  CLASS_CONFIG  = 1, // CONFIG_*                       — reliable, ACKed, rare
  CLASS_STREAM  = 2, // CHANNELS/TELEMETRY/LUA_DATA    — best-effort, subscribed, capped
};

inline TrafficClass trafficClassOf(uint8_t type) {
  switch (type) {
    case MSG_CHANNELS: case MSG_TELEMETRY: case MSG_LUA_DATA: case MSG_HOME:
    case MSG_TELEM_RAW: return CLASS_STREAM;
    case MSG_CONFIG_READ: case MSG_CONFIG_WRITE: case MSG_CONFIG_VALUE:
    case MSG_LIST_OP: return CLASS_CONFIG;
    default: return CLASS_CONTROL;
  }
}

// ---- Stream ids (class-2 subscriptions) ------------------------------------
enum StreamId : uint8_t {
  STREAM_CHANNELS  = 1, // live channel outputs
  STREAM_TELEMETRY = 2, // (later) telemetry sensors
  STREAM_LUA       = 3, // (later) LUA script data
  STREAM_HOME      = 4, // main-view telemetry (trims/sticks/timers) for the Home screen
  STREAM_TELEM_RAW = 5, // raw SPort/CRSF passthrough bytes for ecosystem Lua (docs/32)
  STREAM_MODSTATE  = 7, // s45 (ADR-0048): MSG_MOD_STATE while an RF page is open
  STREAM_SOURCES   = 6, // live input sources: sticks/pots/switches (docs/37) — for getValue('thr'…) + auto-select
};

// ---- Typed value model (UE Protocol v4, docs/protocol/PROTOCOL-V4.md §5) --------
// Every live value is TYPED so the app decodes by kind with ONE decoder — instead of "scalar + a
// special message per exception" (the GPS/text/cells/datetime bug family). The telemetry CATALOG
// (MSG_TELECAT) carries value_kind per sensor; the value frame carries {id, len, payload} where
// payload is this kind's encoding. Unknown kinds are skipped by length (forward-compat).
enum ValueKind : uint8_t {
  VK_I32      = 1, // int32 LE; formatting from catalog {unit, prec}
  VK_TEXT     = 2, // ASCII/UTF-8 bytes (FM flight mode, model name, …)
  VK_GPS      = 3, // i32 lat, i32 lon (deg×1e6); optional i32 pilot-lat, i32 pilot-lon
  VK_DATETIME = 4, // u16 year, u8 mon, day, hour, min, sec
  VK_CELLS    = 5, // u8 n, u16 mv[n]  (per-cell millivolts)
  VK_BITFIELD = 6, // u32 flags (catalog may carry bit labels)
  VK_ATTITUDE = 7, // i16 pitch, roll, yaw (centideg) — HUD/GCS
  // 8..127 reserved for future EdgeTX/CRSF kinds; 128..255 vendor/experimental
};

// ---- Config field registry (typed-field access; see docs/06 + docs/07) -----
// Field ids the phone can read/write. The firmware exposes a getter + validating
// setter + a self-describing descriptor per id — this list IS the safety
// boundary (only settings, never the control path). Grows field-by-field; the
// app renders whatever the radio describes (no per-field app code).
enum ConfigField : uint16_t {
  CFG_MODEL_NAME    = 1,  // T_STR   g_model.header.name
  CFG_TIMER1_START  = 2,  // T_U16   g_model.timers[0].start (seconds)
  CFG_THR_REVERSED  = 3,  // T_BOOL  g_model.throttleReversed
  CFG_THR_TRIM      = 4,  // T_BOOL  g_model.thrTrim
  CFG_TRIM_INC      = 5,  // T_ENUM  g_model.trimInc (Expo/ExFine/Fine/Medium/Coarse)
  CFG_EXTENDED_TRIMS= 6,  // T_BOOL  g_model.extendedTrims
  CFG_DISPLAY_TRIMS = 7,  // T_ENUM  g_model.displayTrims (No/Change/Yes)
  CFG_TIMER1_MODE   = 8,  // T_ENUM  timers[0].mode (OFF/ON/Strt/THs/TH%/THt)
  CFG_TIMER1_PERSIST= 9,  // T_ENUM  timers[0].persistent (OFF/Flight/Manual)
  CFG_TIMER1_MINBEEP=10,  // T_BOOL  timers[0].minuteBeep
  CFG_TIMER2_MODE   =11,  // T_ENUM  timers[1].mode
  CFG_TIMER2_START  =12,  // T_U16   timers[1].start
  CFG_TIMER3_MODE   =13,  // T_ENUM  timers[2].mode
  CFG_TIMER3_START  =14,  // T_U16   timers[2].start
  CFG_THR_WARNING   =15,  // T_BOOL  !disableThrottleWarning
  CFG_JITTER_FILTER =16,  // T_ENUM  jitterFilter (Global/Off/On)

  // ---- Radio (g_eeGeneral) scalar settings — PRD-radio-settings Set 2. Direct raw fields only (no
  // CUST transform): the write sets g_eeGeneral.<field> and storageDirty(EE_GENERAL). ids 17.. stay
  // below CFG_OUT_BASE so they route through cfgGet/cfgSet like the model scalars.
  CFG_GEN_BL_MODE    =17,  // T_ENUM  backlightMode (Off/Keys/Sticks/All/On)
  CFG_GEN_BL_BRIGHT  =18,  // T_U16   backlightBright 0..100
  CFG_GEN_KEYS_BL    =19,  // T_BOOL  keysBacklight
  CFG_GEN_INACTIVITY =20,  // T_U16   inactivityTimer (minutes) 0..250
  CFG_GEN_STICK_MODE =21,  // T_ENUM  stickMode 0..3 (Mode 1..4)
  CFG_GEN_TIMEZONE   =22,  // T_I16   timezone -16..15
  CFG_GEN_ADJUST_RTC =23,  // T_BOOL  adjustRTC
  CFG_GEN_UNITS      =24,  // T_ENUM  imperial (Metric/Imperial)
  CFG_GEN_GPS_FORMAT =25,  // T_ENUM  gpsFormat (DMS/NMEA)
  CFG_GEN_USB_MODE   =26,  // T_ENUM  USBMode 0..3
  CFG_GEN_JACK_MODE  =27,  // T_ENUM  jackMode 0..3
  CFG_GEN_COUNTRY    =28,  // T_ENUM  countryCode 0..2
  CFG_GEN_BATT_WARN  =29,  // T_U16   vBatWarn (0.1V) 40..120
  CFG_GEN_SILENT_BOOT=30,  // T_BOOL  dontPlayHello
  CFG_GEN_AUDIO_MUTE =31,  // T_BOOL  audioMuteEnable
  CFG_GEN_RTC_WARN   =32,  // T_BOOL  disableRtcWarning
  // Sound "feel" (CUST-transformed raw fields — Set 2b). App shows friendly units; cfgSet stores raw.
  CFG_GEN_VOLUME     =33,  // T_U16   speakerVolume 0..VOLUME_LEVEL_MAX (raw = v - VOLUME_LEVEL_DEF)
  CFG_GEN_PITCH      =34,  // T_U16   speakerPitch raw 0..20
  CFG_GEN_BEEP_VOL   =35,  // T_I16   beepVolume -2..2 (raw)
  CFG_GEN_WAV_VOL    =36,  // T_I16   wavVolume  -2..2 (raw)
  CFG_GEN_BEEP_MODE  =37,  // T_ENUM  beepMode (Quiet/Alarms/No keys/All; raw = idx-2)
  CFG_GEN_HAPTIC_MODE=38,  // T_ENUM  hapticMode (same; raw = idx-2)
  CFG_GEN_HAPTIC_STR =39,  // T_I16   hapticStrength -2..2 (raw)
  CFG_GEN_HAPTIC_LEN =40,  // T_I16   hapticLength -2..2 (raw)
  CFG_GEN_BEEP_LEN   =41,  // T_I16   beepLength -2..2 (raw)
  // Hardware / connectivity / warnings — Set 3 (direct raw fields).
  CFG_GEN_CONTRAST   =42,  // T_U16   contrast (LCD_CONTRAST_MIN..MAX)
  CFG_GEN_BT_MODE    =43,  // T_ENUM  bluetoothMode (Off/Telemetry/Trainer)
  CFG_GEN_FAI        =44,  // T_BOOL  fai
  CFG_GEN_WARN_MEM   =45,  // T_BOOL  disableMemoryWarning
  CFG_GEN_WARN_ALARM =46,  // T_BOOL  disableAlarmWarning
  CFG_GEN_WARN_RSSI  =47,  // T_BOOL  disableRssiPoweroffAlarm
  CFG_GEN_ALARMS_FLASH=48, // T_BOOL  alarmsFlash
  CFG_GEN_TRN_MODE   =49,  // T_ENUM  g_model.trainerData.mode (TrainerMode 0..9) — future MODEL trainer page
  CFG_GEN_TRN_CALIB  =50,  // write-trigger: snapshot trainerInput[] -> g_eeGeneral.trainer.calib[] (EdgeTX "Cal")
  // Model trainer (ADR-0034, s31) — EdgeTX MODEL SETUP › Trainer, on PAGE_MTRAINER. Friendly units on the wire.
  CFG_MTRN_MODE      =51,  // T_ENUM  index into THIS build's available trainer modes (isTrainerModeAvailable)
  CFG_MTRN_CHSTART   =52,  // T_U16   first trainer channel, 1-based (trainerData.channelsStart + 1)
  CFG_MTRN_CHCOUNT   =53,  // T_U16   channel count 4..16 (8 + trainerData.channelsCount)
  CFG_MTRN_FRAME     =54,  // T_U16   PPM frame length in us (22500 + 500 * frameLength)
  CFG_MTRN_DELAY     =55,  // T_U16   PPM delay in us (300 + 50 * delay)
  CFG_MTRN_POL       =56,  // T_ENUM  PPM polarity (Negative/Positive)
  // Pre-flight checks (ADR-0035, s32) — EdgeTX MODEL SETUP › Pre-start checks, on PAGE_PREFLIGHT.
  CFG_PRE_SETALL     =57,  // write-trigger: setAllPreflightSwitchStates() (checked switches take their current positions)
  CFG_PRE_THRCUST    =58,  // T_BOOL  enableCustomThrottleWarning
  CFG_PRE_THRPOS     =59,  // T_I16   customThrottleWarningPosition (-100..100 %)
  CFG_PRE_POTMODE    =60,  // T_ENUM  potsWarnMode (Off / Manual / Auto) — s33
  // Telemetry alarms (ADR-0037, s35) — EdgeTX MODEL › TELEMETRY › RSSI/RQly alarms, on PAGE_TELEM_ALARMS.
  CFG_TEL_WARN       =61,  // T_U16   rfAlarms.warning  (0..rxStat.max, in the link's own unit)
  CFG_TEL_CRIT       =62,  // T_U16   rfAlarms.critical
  CFG_TEL_NOALARM    =63,  // T_BOOL  disableTelemetryWarning ("Disable telemetry alarms")
  // Vario + use-global-functions (ADR-0038, s36)
  CFG_VAR_SOURCE     =64,  // T_ENUM  index into "None" + vario-capable sensors (varioData.source = sensor + 1)
  CFG_VAR_MIN        =65,  // T_I16   range low,  m/s  (-10 + varioData.min, -17..-3)
  CFG_VAR_MAX        =66,  // T_I16   range high, m/s  (10 + varioData.max, 3..17)
  CFG_VAR_CMIN       =67,  // T_I16   centre band low,  0.1 m/s (-5 + centerMin)
  CFG_VAR_CMAX       =68,  // T_I16   centre band high, 0.1 m/s (5 + centerMax)
  CFG_VAR_CTONE      =69,  // T_ENUM  centre: Tone / Silent
  CFG_USE_GF         =70,  // T_BOOL  this model uses the global functions (!noGlobalFunctions)
  CFG_GEN_AUX1_MODE  =71,  // s59 (ADR-0062): T_ENUM AUX1 port 0 Off / 1 UltraEdge (wireless) / 2 another mode (read-only); radio saves it
  // 72: RETIRED, never reuse (s69 draft CFG_GEN_AUX_ARM_SW, 2026-11-14, never shipped; the arm switch is in /UE/WIRELESS.TXT)
  CFG_GEN_RTC_NOW    =73,  // R-RADIO-CLOCK: T_STR "YYYY-MM-DD HH:MM:SS" the radio clock (local time); a write sets it (ue_clock.h)
  // ---- R-COMPANION-GAPS id registry (foundation F, 2026-12-08; docs/analysis/COMPANION-GAPS-PLAN.md §2) ----------------
  // Reserved once here; each batch (a)-(f) fills in its behaviour in its own ue_cfg_<area>.cpp. Until it does, the radio
  // describes none of them and answers NACK_UNKNOWN_FIELD. "refused" = ue3xsec::cfgRefusedWhileLive while the model may be live.
  CFG_CHECKLIST_SHOW        =74,  // (a) T_BOOL  displayChecklist
  CFG_CHECKLIST_INTERACTIVE =75,  // (a) T_BOOL  checklist must be ticked through
  CFG_CHECKLIST_FILE        =76,  // (a) T_STR   read-only: the checklist file the radio would open (modelHasNotes() rule)
  CFG_FS_SET_ALL            =77,  // (a) write-trigger T_U8 module: "Channels => failsafe" for that module (setCustomFailsafe); refused while live
  CFG_GEN_BATT_CAL          =78,  // (d) T_I16   txVoltageCalibration
  CFG_GEN_BATT_NOW          =79,  // (d) T_U16   battery voltage now, 0.01 V; a write = the voltmeter reading, calibrates (no row)
  CFG_GEN_TTS_LANG          =80,  // (d) T_STR 2 ttsLanguage
  CFG_GEN_TEMPLATE          =81,  // (d) T_ENUM  templateSetup (default channel order)
  CFG_GEN_LIGHT_OFF         =82,  // (d) T_U16   lightAutoOff, s
  CFG_GEN_INT_MODULE        =83,  // (f) T_ENUM  internal module type; refused while live
  CFG_GEN_INT_BAUD          =84,  // (f) T_ENUM  internal module baud rate; refused while live
  CFG_GEN_BT_NAME           =85,  // (f) T_STR 10 Bluetooth name
  CFG_GEN_ANTENNA           =86,  // (f) T_ENUM  external antenna (X-Lite builds only); refused while live
  // 87-95: spare for these batches (UE_CFG_GAPS_SPARE_FIRST..LAST)

  // ---- Outputs (docs/10) --------------------------------------------------
  // Per-channel detail field id = CFG_OUT_BASE | (channel<<4) | OutSub.
  // Channel list-row (summary/link) id  = CFG_OUTROW_BASE | channel.
  CFG_OUT_BASE      = 0x1000,
  CFG_OUTROW_BASE   = 0x1F00,

  // ---- Timers (docs/10) ---------------------------------------------------
  // Per-timer detail field id = CFG_TMR_BASE | (timer<<4) | TmrSub.
  // Timer list-row (summary/link) id = CFG_TMRROW_BASE | timer.
  CFG_TMR_BASE      = 0x2000,
  CFG_TMRROW_BASE   = 0x2F00,

  // Model Setup section LINK rows (Trims / Throttle / Other) id = base | section.
  CFG_SECROW_BASE   = 0x3000,

  // ---- Per-item subsystems (docs/11) --------------------------------------
  // Each item occupies ITEM_STRIDE ids: detail field id = <BASE> + item*STRIDE + sub.
  // The list-page LINK/summary row for item i uses sub = SUB_SUMMARY.
  CFG_INPUT_BASE    = 0x4000,   // Inputs   (MAX_EXPOS)
  CFG_MIX_BASE      = 0x4800,   // Mixes    (MAX_MIXERS)
  CFG_CURVE_BASE    = 0x5000,   // Curves   (MAX_CURVES)
  CFG_LS_BASE       = 0x5800,   // Logical switches (MAX_LOGICAL_SWITCHES)
  CFG_SF_BASE       = 0x6000,   // Special functions (MAX_SPECIAL_FUNCTIONS)
  CFG_GVAR_BASE     = 0x6800,   // Global variables (MAX_GVARS)
  CFG_FM_BASE       = 0x7000,   // Flight modes (MAX_FLIGHT_MODES)
  CFG_TELEM_BASE    = 0x8000,   // Telemetry sensors (MAX_TELEMETRY_SENSORS; wider span)
  CFG_SWNAME_BASE   = 0xA000,   // Set 3b: per-physical-switch custom name; id = base + switchIndex
  CFG_MOD_BASE      = 0xB000,   // Set 3c: per-module RF config; id = base | (module<<4) | ModSub
  // R-COMPANION-GAPS families (F). All inside 0xB100-0xB9FF: above the module span, below CFG_TRN_BASE, so the explicit
  // range checks in cfgGet/cfgSet (ue_cfg_route.h) catch them before the trainer (>= 0xC000) and telemetry fallthroughs.
  CFG_FS_BASE       = 0xB100,   // (a) + channel (0..31): T_I16 failsafe value (failsafeChannels[], per model); refused while live
  CFG_FS_LINK_BASE  = 0xB1F0,   // (a) + module: the RF page's LINK row to PAGE_FAILSAFE (no value; inside the FS span)
  CFG_SER_BASE      = 0xB300,   // (f) + port<<4 | SerSub: serial port mode / power; refused while live
  CFG_FLEX_BASE     = 0xB400,   // (e) + flex<<4 | FlexSub (to 0xB7FF): flex input type / invert (refused while live) / name
  CFG_STICKNAME_BASE= 0xB800,   // (e) + stick: T_STR stick name (analogSetCustomLabel)
  CFG_SWTYPE_BASE   = 0xB900,   // (e) + switch: T_ENUM switch type (switchConfig[].type); refused while live
  CFG_TRN_BASE      = 0xC000,   // Set 5: per-channel trainer mix; id = base | (channel<<4) | TrnSub
  CFG_PRE_SW_BASE   = 0xD000,   // s32: per-switch pre-flight position; id = base + switch index (T_ENUM, see OPTS_SWW*)
  CFG_PRE_POT_BASE  = 0xD040,   // s33: per-pot/slider pre-flight check on/off; id = base + flex-input index (T_BOOL)
};
// Model Setup section rows (each opens a sub-page of existing model fields).
enum SecRow : uint8_t { SEC_TRIMS = 0, SEC_THROTTLE = 1, SEC_OTHER = 2, SEC_RF_INT = 3, SEC_RF_EXT = 4, SEC_TRAINER = 5, SEC_PREFLIGHT = 6 };
// Set 3c — per-module RF config: detail field id = CFG_MOD_BASE | (module<<4) | ModSub.
enum ModSub : uint8_t { MOD_TYPE = 0, MOD_CHANNELS = 1, MOD_CHSTART = 2, MOD_FAILSAFE = 3,
  // R-COMPANION-GAPS (b), reserved by F; 14-15 spare (e.g. MULTI no-telemetry / no-mapping). Refused while live like 0-3.
  MOD_PROTO = 4, MOD_SUBTYPE = 5, MOD_RXNUM = 6, MOD_POWER = 7, MOD_OPTION = 8, MOD_AUTOBIND = 9, MOD_LOWPOWER = 10,
  MOD_PPM_FRAME = 11, MOD_PPM_DELAY = 12, MOD_PPM_POL = 13 };
// R-COMPANION-GAPS (f) / (e) sub-fields of the new families (F).
enum SerSub  : uint8_t { SER_MODE = 0, SER_POWER = 1 };
enum FlexSub : uint8_t { FX_TYPE = 0, FX_INVERT = 1, FX_NAME = 2 };

// Set 5 — per-channel trainer mix: detail field id = CFG_TRN_BASE | (channel<<4) | TrnSub.
enum TrnSub : uint8_t { TRN_SRC = 0, TRN_MUX = 1, TRN_WEIGHT = 2 };

// Per-item id layout (docs/11).
static const uint16_t ITEM_STRIDE = 0x20;   // ids reserved per list item
static const uint8_t  SUB_SUMMARY = 0x1F;   // list-row summary/link sub-id

// Subfields within an item's detail page (per subsystem).
enum InputSub : uint8_t { IN_NAME=0, IN_WEIGHT=1, IN_OFFSET=2, IN_SWITCH=3, IN_CURVE=4, IN_SRC=5, IN_LINE_CH=6 };
enum MixSub   : uint8_t { MX_NAME=0, MX_WEIGHT=1, MX_OFFSET=2, MX_SWITCH=3, MX_MULT=4, MX_SRC=5, MX_DESTCH=6, MX_CURVE=7 };
enum CurveSub : uint8_t { CV_NAME=0, CV_TYPE=1, CV_SMOOTH=2, CV_POINTS=3, CV_PT0=4 };
// Curve point Y-values occupy subs CV_PT0..CV_PT0+16 (up to 17 points, docs/13).
// Read/written as T_I16 in ±100. Fits within ITEM_STRIDE (0x20) before SUB_SUMMARY.
enum LsSub    : uint8_t { LS_FUNC=0, LS_V1=1, LS_V2=2, LS_V3=3, LS_AND=4, LS_DELAY=5, LS_DURATION=6 };
enum SfSub    : uint8_t { SF_SWITCH=0, SF_FUNC=1, SF_PARAM=2, SF_REPEAT=3, SF_ENABLE=4, SF_PARAM2=5 };
enum GvSub    : uint8_t { GV_NAME=0, GV_MIN=1, GV_MAX=2, GV_POPUP=3, GV_PREC=4, GV_UNIT=5 };
enum FmSub    : uint8_t { FM_NAME=0, FM_SWITCH=1, FM_FADEIN=2, FM_FADEOUT=3,
                          FM_GV0=0x10 };   // s34 (ADR-0036): FM_GV0+gv = GVar gv's value in this mode (T_I16, EdgeTX gvar_t)
enum TeSub    : uint8_t { TE_LABEL=0, TE_UNIT=1, TE_PREC=2,
  // R-COMPANION-GAPS (c): the rest of EdgeTX's sensor editor (gui/128x64/model_telemetry_sensor.cpp SensorFields), in its
  // order. The PARAM rows are shaped by the sensor's type, formula and unit as the menu shapes them (ue_sensors.h):
  // custom = Ratio (0.1) or Blades (rpm) / Offset (in the sensor's precision) or Multiplier (rpm); calculated = Source 1-4
  // (T_I16, EdgeTX's int8 encoding: 0 none, +-sensor+1, +-(MAX_TELEMETRY_SENSORS+1+gvar)), or Cells / GPS / Current sensor
  // and Cell index / Alt sensor for the Cell, Distance and Consumption formulas. Allowed while live (as EdgeTX).
  TE_TYPE=3, TE_ID=4, TE_INSTANCE=5, TE_FORMULA=6, TE_PARAM1=7, TE_PARAM2=8, TE_PARAM3=9, TE_PARAM4=10,
  TE_AUTOOFFSET=11, TE_ONLYPOS=12, TE_FILTER=13, TE_PERSISTENT=14, TE_LOGS=15 };
// TeSub 16..20: spare (R-COMPANION-GAPS). The subs stay inside the per-sensor stride (ITEM_STRIDE 0x20, SUB_SUMMARY 0x1F):
// CFG_TELEM_BASE + MAX_TELEMETRY_SENSORS * 0x20 is 0x8500 (40 sensors), 0x8780 (60) or 0x8C60 (99, the largest build), all
// below CFG_SWNAME_BASE (0xA000).
// Output detail subfields (mirror EdgeTX output_edit.cpp).
enum OutSub : uint8_t {
  OUT_REVERSE = 0, OUT_SUBTRIM = 1, OUT_MIN = 2, OUT_MAX = 3,
  OUT_NAME = 4, OUT_CURVE = 5, OUT_PPMCENTER = 6, OUT_SUBTRIMMODE = 7,
};
// Timer detail subfields (mirror EdgeTX timer_setup.cpp).
enum TmrSub : uint8_t {
  TMR_NAME = 0, TMR_MODE = 1, TMR_START = 2, TMR_MINBEEP = 3,
  TMR_COUNTDOWN = 4, TMR_PERSIST = 5, TMR_DIR = 6, TMR_SWITCH = 7,   // TMR_SWITCH: ADR-0034 (s31)
};
static const uint8_t OUT_CHANNELS = 32;   // real output channels (MAX_OUTPUT_CHANNELS)
static const uint8_t NUM_TIMERS   = 3;

// Config value types. T_LINK (v2) is a navigation row, not an editable value.
enum ConfigType : uint8_t {
  T_U8 = 1, T_I8 = 2, T_U16 = 3, T_I16 = 4, T_I32 = 5, T_STR = 6,
  T_BOOL = 7, T_ENUM = 8, T_LINK = 9,
  T_REF = 10,   // reference to a source/switch/curve — value is the raw index;
                // the APP names it from CAPS anchors (docs/12), so a future
                // stringless MCU needs no name tables. Descriptor carries a domain.
};

// T_REF domains: which name space the value indexes. The app owns the naming.
enum RefDomain : uint8_t { DOM_SOURCE = 1, DOM_SWITCH = 2, DOM_CURVE = 3 };

// Structural list edits (MSG_LIST_OP, docs/13). INSERT_BEFORE / INSERT_AFTER add a
// new line adjacent to `index` on the SAME channel/input; APPEND adds after the last
// used item; DELETE removes `index`. Lists enumerate only USED items, so `index`
// always refers to a real line (EdgeTX-like), and the ACK re-describes.
enum ListOp : uint8_t {
  LIST_INSERT = 0,        // = INSERT_BEFORE (kept as 0 for back-compat)
  LIST_APPEND = 1,        // mixes/inputs: arg 0 = on the channel after the last line's; arg n (s57, CAP_LIST_ON_CH) = on channel n-1
  LIST_DELETE = 2,
  LIST_INSERT_AFTER = 3,
  LIST_COPY = 4,          // R-COMPANION-GAPS (c): sensors, copy slot `index` to the first free slot (CAP_SENSOR_OPS)
  LIST_DELETE_ALL = 5,    // R-COMPANION-GAPS (c): sensors, delete every sensor (CAP_SENSOR_OPS)
  // Sensors (CFG_TELEM_BASE, CAP_SENSOR_OPS): `index` is the sensor slot. Slots never move: APPEND (arg 0 custom, 1
  // calculated) and COPY fill the first free slot, DELETE clears one. A full list = NACK_OUT_OF_RANGE (EdgeTX: telemetry full).
};
// NOTE (docs/13): LS/SF *function* pickers are deferred to a function-catalog
// mechanism (a CAPS-like one-shot list the firmware sends for its OWN compiled
// function set) — the Functions enum is build-variant (#if COLORLCD/VIDEO_SWITCH/
// FUNCTION_SWITCHES…), so a hardcoded app-side table would mis-index on this X7
// build. Kept raw this pass rather than shipped with an approximate mapping.

// CAPS keys (MSG_CAPS): value-space anchors the app names from (docs/12). Each is
// a base index or a count; the app generates "CH3" / "SA↑" / "L2" / "CV3" etc.
// from these. A future MCU with its own value space sends its own anchors — no
// strings ever cross the wire.
enum CapKey : uint8_t {
  CAP_SRC_NONE=1, CAP_SRC_INPUT=2, CAP_N_INPUT=3, CAP_SRC_STICK=4, CAP_N_STICK=5,
  CAP_SRC_POT=6, CAP_N_POT=7, CAP_SRC_MAX=8, CAP_SRC_TRIM=9, CAP_N_TRIM=10,
  CAP_SRC_SW=11, CAP_N_SW=12, CAP_SRC_LS=13, CAP_N_LS=14, CAP_SRC_CH=15,
  CAP_N_CH=16, CAP_SRC_GV=17, CAP_N_GV=18, CAP_SRC_TELE=19, CAP_N_TELE=20,
  CAP_SRC_LAST=21,
  CAP_SW_SW=30, CAP_SW_TRIM=31, CAP_SW_LS=32, CAP_SW_ON=33, CAP_SW_LAST=34,
  CAP_N_CURVE=40,
  CAP_TELEM_PROTO=50,   // passthrough protocol on the active module: 0=none 1=SPORT 2=CRSF (docs/32)
};

// Row kind (v2 FieldDesc). FIELD = editable widget; LINK = opens target page.
// ROW_HEADER = a channel/input group header (docs/14): carries the 0-based group
//   index in `min`; the app names it (CHn / input name) and can draw a live bar.
// ROW_LINE   = an EdgeTX-style mix/input line (docs/14): like ROW_LINK it carries a
//   target detail page, but its CONFIG_VALUE is a LINE BLOB the app formats itself:
//   {i16 src, i16 weight, i8 mplex(-1 if n/a), i16 swtch, i16 curve, u8 active,
//    u8 nameLen, char name[]}. Keeps app-owned naming (source/switch/curve).
// ROW_TRN    = a trainer stick row (Set 5): opts carry the multiplex modes, vmin..vmax the source-channel
//              range; the app renders [stick label | mode | source | weight] inline and derives the three
//              editable ids from the row id (CFG_TRN_BASE|stick<<4) | {TRN_MUX,TRN_SRC,TRN_WEIGHT}.
enum RowKind : uint8_t { ROW_FIELD = 0, ROW_LINK = 1, ROW_HEADER = 2, ROW_LINE = 3, ROW_TRN = 4 };

// Icon ids (v2). Mirror EdgeTX colorlcd icons (radio/src/bitmaps/800x480 masks);
// the app carries the matching tinted glyphs. 0 = none.
enum IconId : uint8_t {
  IC_NONE = 0, IC_SETUP, IC_OUTPUTS, IC_TIMERS, IC_INPUTS, IC_MIXER,
  IC_CURVES, IC_LS, IC_SF, IC_TELEM, IC_GVARS, IC_FLIGHTMODES,
  IC_GENERAL, IC_THROTTLE, IC_TRIMS, IC_MONITOR, IC_CHANNEL,
};

// ---- Config pages (16-bit; mirrors EdgeTX colorlcd model menus; docs/10) ----
// Top-level pages appear in GET_PAGES and become tabs. Detail/sub pages are
// reached by tapping a LINK row and are addressed by base+index.
enum ConfigPage : uint16_t {
  PAGE_MODEL_SETUP = 0x0001,  // form: fields + timer/section LINK rows
  PAGE_OUTPUTS     = 0x0002,  // list: 32 channel LINK rows -> output detail
  PAGE_INPUTS      = 0x0003,  // list of input lines -> input detail
  PAGE_MIXES       = 0x0004,  // list of mix lines -> mix detail
  PAGE_CURVES      = 0x0005,  // list of curves -> curve detail
  PAGE_LS          = 0x0006,  // list of logical switches -> LS detail
  PAGE_SF          = 0x0007,  // list of special functions -> SF detail
  PAGE_GVARS       = 0x0008,  // list of global variables -> GVar detail
  PAGE_FMODES      = 0x0009,  // list of flight modes -> FM detail
  PAGE_TELEM       = 0x000A,  // list of telemetry sensors -> sensor detail
  PAGE_RADIO_SETUP = 0x0010,  // form: editable g_eeGeneral scalars (PRD-radio-settings Set 2)
  PAGE_RADIO_HW    = 0x0011,  // form: hardware / connectivity / warnings (Set 3)
  PAGE_RADIO_SWITCHES = 0x0012, // form: name each physical switch (Set 3b)
  PAGE_RADIO_TRAINER  = 0x0013, // form: trainer mode + per-channel mix (Set 5)
  PAGE_RADIO_PORTS    = 0x0014, // R-COMPANION-GAPS (f), reserved by F: serial ports, internal module, Bluetooth name
  PAGE_RADIO_ANALOGS  = 0x0015, // R-COMPANION-GAPS (e), reserved by F: flex inputs (type, invert, name), stick names
  PAGE_MTRAINER    = 0x0F00,  // form: model trainer mode (+ slave PPM params) — ADR-0034 (s31)
  PAGE_TELEM_ALARMS= 0x0F02,  // form: RSSI/RQly low + critical alarms, disable telemetry alarms (ADR-0037, s35)
  PAGE_PREFLIGHT   = 0x0F01,  // form: pre-flight checks — throttle warning + per-switch positions (ADR-0035, s32)
  PAGE_FAILSAFE    = 0x0F03,  // R-COMPANION-GAPS (a), reserved by F: custom failsafe value per channel (CFG_FS_BASE)
  PAGE_MOD_BASE    = 0x0E00,  // + module(0/1): RF detail form — type/channels/failsafe + bind (Set 3c)

  PAGE_TIMER_BASE  = 0x0100,  // + timer(0..2): timer detail form
  PAGE_OUT_BASE    = 0x0200,  // + channel(0..31): output detail form
  PAGE_TRIMS       = 0x0300,  // sub-page: trim increment / display / extended
  PAGE_THROTTLE    = 0x0400,  // sub-page: reversed / trim / warning
  PAGE_OTHER       = 0x0500,  // sub-page: ADC jitter filter (+ future)
  PAGE_INPUT_BASE  = 0x0600,  // + input line: input detail form
  PAGE_MIX_BASE    = 0x0700,  // + mix line:   mix detail form
  PAGE_CURVE_BASE  = 0x0800,  // + curve:      curve detail form
  PAGE_LS_BASE     = 0x0900,  // + logical switch: LS detail form
  PAGE_SF_BASE     = 0x0A00,  // + special function: SF detail form
  PAGE_GVAR_BASE   = 0x0B00,  // + gvar:       GVar detail form
  PAGE_FM_BASE     = 0x0C00,  // + flight mode: FM detail form
  PAGE_TELEM_BASE  = 0x0D00,  // + sensor:     telemetry sensor detail form
};

// FieldDesc wire layout v2 (MSG_FIELD_DESC payload):
//   u16 field_id, u16 page_id, u8 kind, u8 type, u8 icon,
//   i32 min, i32 max, i32 step,
//   u8 label_len, char label[],
//   u8 unit_len,  char unit[],
//   u8 opt_count, [u8 opt_len, char opt[]] * opt_count            (T_ENUM)
//   if kind==ROW_LINK or ROW_LINE: u16 target_page_id              (navigation/edit)
//   if type==T_REF:    u8 domain (RefDomain)                       (named picker)
// The app renders by kind then type: LINK=tappable summary row (value carries a
// T_STR summary); FIELD: STR=text, U*/I*=stepper, BOOL=toggle, ENUM=dropdown.
// Conditional visibility is server-side: the radio only emits rows currently
// visible (EdgeTX isVisible() semantics). After a write that changes structure
// the ACK sets ACK_RESTRUCTURE and the app re-describes the current page.
static const uint8_t ACK_RESTRUCTURE = 0x01;  // ACK payload byte 2, bit0
// MSG_MODEL_PUSH_ACK flags (payload byte 4, after a 0 name length): R-COMPANION-GAPS Q1 (owner 2026-12-08).
// The save was applied, but the model may be live, so the radio kept its own RF module settings and failsafe
// (moduleData[], failsafeChannels[]) instead of the file's. Sent only when the file's values differed.
static const uint8_t PUSH_ACK_KEPT_RF = 0x01;

// NACK reason codes (payload byte 2 of MSG_NACK).
enum NackReason : uint8_t {
  NACK_UNKNOWN_FIELD = 1, NACK_BAD_TYPE = 2, NACK_BAD_LENGTH = 3,
  NACK_OUT_OF_RANGE = 4,  NACK_NOT_ATTACHED = 5,
  // Model-push (Phase 3) failures — original model left untouched on any of these.
  NACK_PUSH_STATE = 6,    // no active push / wrong xfer_id / bad sequence
  NACK_PUSH_IO    = 7,    // SD open/write/rename failed
  NACK_PUSH_CRC   = 8,    // whole-file CRC16 or length mismatch at END
  NACK_PUSH_MODEL = 9,    // BEGIN's filename isn't the active model (model switched since the pull)
  // Set 6 model radio-ops (ADR-0025)
  NACK_UNSAFE     = 10,   // model SELECT refused — throttle not idle / switch warnings (flight-safety gate)
  NACK_NOT_FOUND  = 11,   // named model file not found on the radio
  NACK_ACTIVE     = 12,   // refused: that's the active model (can't delete the one in use)
  NACK_UNSUPPORTED = 13,  // s45 (ADR-0048): this module type can't do that (e.g. range check on CRSF)
  NACK_SD_PATH    = 14,   // s54: that SD path may not be written (outside SOUNDS/SCRIPTS/WIDGETS/IMAGES/THEMES/LOGS, a
                          //   folder root, "..", or the flight log being recorded)
  NACK_SD_NOT_EMPTY = 15, // s54: the folder still has files in it
  NACK_AUX_IN_USE = 16,   // s59: AUX1 is set to another mode (trainer, telemetry, …); the app never overwrites it
  NACK_STALE      = 17,   // ue3x-alerts: MSG_ALERT_ACK names an alert that is no longer showing (passed, other generation)
  NACK_CONFIRM    = 18,   // ue3x-alerts: a throttle or switch check needs the confirmed acknowledge (hold-to-confirm)
};

// s68 (ADR-0066): MSG_TRIM_OP ops. Each runs the code path of the radio's own menu item, in the menus task (the same task
// EdgeTX's menus run in), and leaves the model dirty for EdgeTX's normal save. Ops 1-3 change subtrims and op 0 the trim
// modes (C1 data in the model file): the app re-pulls the model after an ACK, as it does after a typed write.
enum TrimOp : uint8_t {
  TRIM_RESET        = 0, // every trim of every flight mode cleared (Model Setup > Trims "Reset": memclear of each FM's trim[])
  TRIMS_TO_SUBTRIMS = 1, // Outputs "Trims => Subtrims": moveTrimsToOffsets() (arg ignored)
  TRIM_TO_SUBTRIM   = 2, // channel menu "Copy trim to subtrim": copyTrimsToOffset(arg), arg = channel 0..MAX_OUTPUT_CHANNELS-1
  STICK_TO_SUBTRIM  = 3, // channel menu "Copy stick to subtrim": copySticksToOffset(arg)
};
// NACK reasons for MSG_TRIM_OP: NACK_NOT_ATTACHED, NACK_BAD_LENGTH (< 2 bytes), NACK_OUT_OF_RANGE (unknown op or channel),
// NACK_PUSH_STATE (an app save of the active model is being received: retry after it commits, else its reload would bring
// the old subtrims back).


// ---- Roles & capability bits ------------------------------------------------
enum Role : uint8_t { ROLE_RADIO = 0, ROLE_PHONE = 1 };

// Capability/feature bits, exchanged in Hello.caps (docs/protocol/PROTOCOL-V4.md §3.1). Each optional
// capability is a bit so features ship independently without a version cliff; a peer uses only the
// INTERSECTION of both sides' bits. proto_ver is the wire major; caps is the feature negotiation.
enum Caps : uint32_t {
  CAP_STRUCTURED   = 1u << 0, // S1/S3 structured-state channel (MVP baseline)
  CAP_DISPLAY_SYNC = 1u << 1, // S2 raw display/touch mirror (future, no protocol break)
  CAP_LUA_FEED     = 1u << 2, // can produce/consume LUA_DATA
  CAP_AUDIO        = 1u << 3, // phone renders audio from its own sound files
  CAP_TELEM_TYPED  = 1u << 4, // V2: self-describing TYPED telemetry (one frame, all value kinds)
  CAP_EVENTS       = 1u << 5, // V2: unified EVENT class (audio/warnings/mode/…)  [later phase]
  CAP_BULK         = 1u << 6, // V2: chunked reliable BULK transfer                [later phase]
  CAP_MODEL_FILE   = 1u << 7, // V2: model/radio YAML pull+push (source of truth)  [later phase]
  CAP_PASSTHRU_CRSF= 1u << 8, // V2: first-class CRSF/MAVLink passthrough for GCS  [later phase]
  CAP_CALIB        = 1u << 10, // Set 4: MSG_CAL drives EdgeTX's stick/pot calibration from the phone
  CAP_PUSH_ACK     = 1u << 11, // ADR-0032 (s29): model-push DATA chunks are ACKed one by one (stop-and-wait)
  CAP_MODEL_EVENTS = 1u << 12, // s50 (ADR-0053): MSG_MODEL_CHANGED announces every change of the active model
  CAP_PUSH_WINDOW  = 1u << 13, // s53 (ADR-0058): 2 KB RX ring + one cumulative push ACK per tick — the phone may keep 1.5 KB in flight
  CAP_SF_SET       = 1u << 15, // s55 (ADR-0059): MSG_SF_SET sets one model special function (~40 B instead of the whole model file)
  CAP_HW_NAMES     = 1u << 16, // s56 (ADR-0059): MSG_GET_HW answers with the radio's switches (name, 2/3-pos) and sticks/pots/sliders/6-pos
  CAP_LIST_ON_CH   = 1u << 17, // s57: MSG_LIST_OP APPEND on mixes/inputs with arg = channel/input + 1 adds the line on that one, at EdgeTX's place
  CAP_AUX_WINDOW   = 1u << 18, // s52 (ADR-0057): AUX link RX buffer is 2 KB — over the wireless bridge the phone may keep 1.5 KB of a model push in flight
  CAP_AUX_MODE     = 1u << 19, // s59 (ADR-0062): this radio has an AUX1 port and takes CFG_GEN_AUX1_MODE (Off/UltraEdge) from the app
  CAP_FAST_STICKS  = 1u << 20, // s65 (ADR-0065): STREAM_SOURCES asked above 30 Hz adds sticks-only MSG_SOURCES frames every 10 ms (the full set stays at its normal pace)
  CAP_TRIMS        = 1u << 21, // s68 (ADR-0066): CAPS CAP_N_TRIM = this radio's trim count (keysGetMaxTrims), an app save of the
                               //   active model keeps the radio's live trim and GVar values, MSG_TRIM_OP is answered
  // bit 22: RETIRED, never reuse (s69 draft CAP_ARM_SWITCH, 2026-11-14, never shipped)
  CAP_ALERTS       = 1u << 23, // ue3x-alerts: MSG_ALERTS (the radio's alert table) and MSG_ALERT_ACK
  CAP_SENSOR_OPS   = 1u << 24, // R-COMPANION-GAPS (c): MSG_LIST_OP on CFG_TELEM_BASE takes APPEND/DELETE/COPY/DELETE_ALL. An app that
                               // advertises it in HELLO gets only the used sensor slots on PAGE_TELEM (EdgeTX's list)
  CAP_RADIO_PAGES  = 1u << 25, // R-COMPANION-GAPS (e, f), reserved: this radio describes PAGE_RADIO_ANALOGS and PAGE_RADIO_PORTS (plan §8)
  CAP_SD_FILES     = 1u << 14, // s54 (ADR-0059): MSG_SD_DIR / SD_DELETE / SD_MKDIR + MODEL_PUSH kind BULK_SD_FILE
};

// ---- Link state machine -----------------------------------------------------
// The hard requirement: when no phone is attached, the radio's physical nav
// buttons / scroll-wheel must NOT drive the companion config surface. Gating is
// centralised in companionInputAllowed(): callers check it before dispatching
// local KEY/TOUCH events to the companion GUI layer. This never touches the
// flight-control path — control runs regardless of link state.
enum LinkState : uint8_t {
  LINK_DETACHED    = 0, // no companion; buttons inert for config; radio flies normally
  LINK_HANDSHAKING = 1, // USB up, HELLO in progress; still inert for config
  LINK_ATTACHED    = 2, // handshake done + heartbeat alive; companion I/O active
};

// ---- Decoded message view (points into caller's buffer; no copy) ------------
struct Message {
  uint8_t  type;      // MsgType
  uint8_t  seq;
  const uint8_t* payload;
  uint16_t len;
};

// ---- HELLO payload helper ---------------------------------------------------
struct Hello {
  uint8_t  proto_ver;
  uint32_t fw_ver;
  uint8_t  role;
  uint32_t caps;
};

// ---- CRC16-CCITT (poly 0x1021, init 0xFFFF) — the ONE checksum used everywhere ----------------
// Per-frame integrity AND the BULK whole-transfer check reuse this single algorithm (consultant
// brief §4: "one CRC algorithm, reused everywhere"). No table, ~8 ops/byte — light on any MCU. On a
// USB-CDC link (which already has its own per-packet CRC + retransmit) plus per-frame CRC16, a
// whole-transfer CRC16 is ample; it mainly guards against a reassembly logic error.
uint16_t crc16(const uint8_t* data, size_t len);                          // one-shot (init 0xFFFF)
uint16_t crc16_update(uint16_t crc, const uint8_t* data, size_t len);     // incremental (seed 0xFFFF)

// ---- Encoding ---------------------------------------------------------------
// Encodes one frame (type+seq+payload) into `out` (size MAX_FRAME_WIRE).
// Returns the number of bytes written, or 0 on error (payload too big / null).
size_t encodeFrame(uint8_t type, uint8_t seq,
                   const uint8_t* payload, uint16_t payload_len,
                   uint8_t* out, size_t out_cap);

// Convenience encoders for common messages. Return frame length in `out`, or 0.
size_t encodeHello(uint8_t seq, const Hello& h, bool ack, uint8_t* out, size_t out_cap);
size_t encodeHeartbeat(uint8_t seq, uint8_t* out, size_t out_cap);
size_t encodeChannels(uint8_t seq, const int16_t* ch, uint8_t count,
                      uint8_t* out, size_t out_cap);
size_t encodeKey(uint8_t seq, uint8_t keycode, uint8_t event,
                 uint8_t* out, size_t out_cap);

// ---- Streaming decoder ------------------------------------------------------
// Feed received bytes; whenever a complete, CRC-valid, version-accepted frame is
// assembled, `onMessage` is invoked. Corrupt/oversize/out-of-version frames are
// dropped and the decoder resyncs on the next SOF. Zero allocation.
class Decoder {
 public:
  typedef void (*Callback)(const Message& msg, void* user);

  Decoder() { reset(); }
  void reset();

  void setCallback(Callback cb, void* user) { cb_ = cb; user_ = user; }

  // Push a block of received bytes through the decoder.
  void feed(const uint8_t* data, size_t len);

  // Stats (useful for tests + field diagnostics).
  uint32_t framesOk()      const { return frames_ok_; }
  uint32_t framesCrcErr()  const { return frames_crc_err_; }
  uint32_t framesVerErr()  const { return frames_ver_err_; }
  uint32_t framesOversize()const { return frames_oversize_; }

 private:
  void pushByte(uint8_t b);
  void finishFrame();

  bool     in_frame_;
  bool     escaping_;
  uint8_t  buf_[HEADER_LEN + MAX_PAYLOAD + CRC_LEN];
  size_t   buf_len_;
  Callback cb_;
  void*    user_;
  uint32_t frames_ok_, frames_crc_err_, frames_ver_err_, frames_oversize_;
};

// ---- Helpers to parse known payloads ---------------------------------------
bool parseHello(const Message& m, Hello& out);
// Parses CHANNELS payload into caller array; returns channel count (0 on error).
uint8_t parseChannels(const Message& m, int16_t* out, uint8_t max_count);

// ---- Link manager -----------------------------------------------------------
// Tracks link state from handshake + heartbeat, and exposes the gating decision.
// Time is supplied by the caller (monotonic ms) so this stays OS-independent.
class LinkManager {
 public:
  explicit LinkManager(uint8_t self_role)
    : role_(self_role), state_(LINK_DETACHED),
      last_rx_ms_(0), heartbeat_timeout_ms_(1000) {}

  LinkState state() const { return state_; }

  // Central gating decision for the button-inert requirement.
  // True only when a companion is actually ATTACHED.
  bool companionInputAllowed() const { return state_ == LINK_ATTACHED; }

  // Call when the USB transport connects / disconnects.
  void onTransportUp()   { if (state_ == LINK_DETACHED) state_ = LINK_HANDSHAKING; }
  // A real disconnect forces full re-negotiation (version re-check) on reconnect.
  void onTransportDown() { state_ = LINK_DETACHED; have_peer_ = false; }

  // Call for every successfully decoded inbound message, with current time.
  void onMessage(const Message& m, uint32_t now_ms);

  // Call periodically; drops to DETACHED if heartbeat lapses.
  void tick(uint32_t now_ms);

  void setHeartbeatTimeout(uint32_t ms) { heartbeat_timeout_ms_ = ms; }
  const Hello& peerHello() const { return peer_; }

 private:
  uint8_t   role_;
  LinkState state_;
  uint32_t  last_rx_ms_;
  uint32_t  heartbeat_timeout_ms_;
  Hello     peer_ = {0,0,0,0};
  // True once a version-matched HELLO has negotiated this session (until transport-down).
  // Lets resumed valid traffic re-attach after a keepalive lapse WITHOUT a fresh HELLO —
  // fixes the "write rejected: not attached after the UI blocked heartbeats" trap.
  bool      have_peer_ = false;
};

} // namespace ultraedge

#endif // ULTRAEDGE_PROTOCOL_H
