// UltraEdge 3.x: the alert table on the companion link (ue3x-alerts).
//
// Design: (see the UltraEdge 3.x notes) §3.4; owner decisions 2026-11-23 (§5). The radio's alert table
// (radio/src/alerts.h) travels as state: MSG_ALERTS carries the whole table on attach, on every change and every
// second while it is not empty; MSG_ALERT_ACK names one alert by id and generation. Plain logic on bytes, kept out of
// companion_emit.cpp so that the native tests (radio/src/tests/ue3x_alerts.cpp) run it; the overlay only calls it.
#pragma once

#include <stdint.h>
#include <stddef.h>
#include "../../radio/src/alerts.h"
#include "../../radio/src/thirdparty/ultraedge/protocol.h"

namespace ue3xalerts {

// One entry on the wire: {u8 id, u8 level, u8 flags, u8 gen, u32 p0, u16 p1}, little endian. Text never leaves.
static const size_t ENTRY_BYTES = 10;
static const size_t HEADER_BYTES = 3;   // {u16 seq, u8 count}
static const size_t MAX_BYTES = HEADER_BYTES + MAX_ALERTS * ENTRY_BYTES;

// The flags on the wire are the radio's AlertFlags, bit for bit (the app reads them as documented in §3.4)
static_assert(ALERT_F_HOLDS_RF == 1 && ALERT_F_CHECK == 2 && ALERT_F_ACKABLE == 4 && ALERT_F_CONFIRM == 8 &&
              ALERT_F_CONDITION == 16, "MSG_ALERTS flag bits are part of the protocol");
static_assert(MAX_BYTES <= ultraedge::MAX_PAYLOAD, "the whole table fits one frame");

inline void putU16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
inline void putU32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

// MSG_ALERTS payload of the table; returns its length, 0 if cap is too small
inline size_t encode(const AlertTable& t, uint8_t* out, size_t cap)
{
  uint8_t n = t.count > MAX_ALERTS ? MAX_ALERTS : t.count;
  size_t len = HEADER_BYTES + n * ENTRY_BYTES;
  if (cap < len) return 0;
  putU16(out, t.seq);
  out[2] = n;
  uint8_t* p = out + HEADER_BYTES;
  for (uint8_t i = 0; i < n; i++, p += ENTRY_BYTES) {
    const AlertEntry& e = t.entries[i];
    p[0] = e.id; p[1] = e.level; p[2] = e.flags; p[3] = e.gen;
    putU32(p + 4, e.p0);
    putU16(p + 8, e.p1);
  }
  return len;
}

// MSG_ALERT_ACK {u8 id, u8 gen, [u8 flags: b0 confirmed (hold-to-confirm done on the phone)]}
struct Ack { AlertId id; uint8_t gen; bool confirmed; };

inline bool decodeAck(const uint8_t* payload, size_t len, Ack& out)
{
  if (len < 2) return false;
  out.id = (AlertId)payload[0];
  out.gen = payload[1];
  out.confirmed = len >= 3 && (payload[2] & 1);
  return true;
}

// The answer to MSG_ALERT_ACK: 0 = ACK, else the NACK reason
inline uint8_t nackReason(AlertAckResult r)
{
  switch (r) {
    case ALERT_ACK_DONE:        return 0;
    case ALERT_ACK_STALE:       return ultraedge::NACK_STALE;
    case ALERT_ACK_UNCONFIRMED: return ultraedge::NACK_CONFIRM;
    case ALERT_ACK_REFUSED:
    default:                    return ultraedge::NACK_UNSAFE;
  }
}

// When the table goes out: on attach at once; after a change, at most every 200 ms (a condition at its threshold,
// RSSI hovering, may change the table every cycle; the latest table goes out, nothing is lost); and again every
// second while it is not empty or for 2 s after a change, so a frame lost on the way (the overlay drops a frame whole
// when the TX ring is full) heals itself, the all-clear included
static const uint32_t MIN_GAP_MS = 200;
inline bool due(bool justAttached, bool changed, uint8_t count, uint32_t msSinceSent, uint32_t msSinceChange)
{
  if (justAttached) return true;
  if (changed) return msSinceSent >= MIN_GAP_MS;
  return msSinceSent >= 1000 && (count > 0 || msSinceChange < 2000);
}

// Who may acknowledge from the link (alertsSetRemoteAckPolicy). Owner 2026-11-23: every alert, now; a position check
// only as a confirmed acknowledge (the core enforces that). Once pairing on the radio (S-01) ships, this is where an
// unpaired peer is refused.
inline bool remoteAckAllowed(const AlertEntry&, bool peerPaired)
{
  (void)peerPaired;   // S-01 not built: any attached peer
  return true;
}

// E4 (owner decision Q3, 2026-11-23): the alarm sounds of level warning play on the radio as well as on the phone
// while the app owns the UX plane, so a muted or pocketed phone never silences them. The audio events of
// radio/src/edgetx.h that are warnings: the start-up check alarms, the link and receiver alarms, and the error sound
// (also the beep of a check passed from the phone, alertAck()). Everything else stays phone-only.
inline bool soundOnRadioToo(unsigned index, unsigned throttleAlert, unsigned switchAlert, unsigned badRadioData,
                            unsigned rssiRed, unsigned rasRed, unsigned telemetryLost, unsigned sensorLost,
                            unsigned servoKo, unsigned rxOverload, unsigned modelStillPowered, unsigned error)
{
  return index == throttleAlert || index == switchAlert || index == badRadioData || index == rssiRed ||
         index == rasRed || index == telemetryLost || index == sensorLost || index == servoKo ||
         index == rxOverload || index == modelStillPowered || index == error;
}

// The PLAY_ flag bit that marks a sound for the radio too (radio/src/edgetx.h: 0x0F repeat, 0x10 now,
// 0x20 background, 0x40 pure; 0x80 is free). Never sent to the phone.
static const uint8_t PLAY_RADIO_TOO = 0x80;

}  // namespace ue3xalerts
