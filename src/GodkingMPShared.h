// GodkingMPShared.h — shared wire protocol + trainer IPC for GodkingMP.
// Godking 4-player private multiplayer for the GTA 6 PC port (ViceHook).
// Original code. No Rockstar assets, no game files, no leaked code.
// Included by GodkingMPServer.cpp (dedicated server, portable) and
// GodkingMP.cpp (ViceHook client plugin, Windows). Keep in sync with
// PROTOCOL.md. Protocol version 2.
//
// v2 changes (Dec 9, 2026 — lessons from ViceOnline, see
// viceonline-sync-lessons.md):
//   * HELLO carries an optional session password (server --password).
//     Wrong password -> KICK_BAD_PASSWORD. Unlisted sessions, like
//     ViceOnline's session ID + password flow.
//   * PT_CHAT (12) is implemented: server-relayed text chat, incl.
//     system lines (slot 0xFF) for join/leave notices.
//   * PT_ANIM (14): discrete animation-state events (idle / moving /
//     driving / shooting / ragdoll / dead), sent only on change.
//     The fix for ViceOnline's animation desync: animations are discrete
//     state, not continuous state — streaming position alone leaves
//     puppets gliding.
//   * Vehicle ownership rule (FiveM-style): the driver is the sole sender
//     of vehicle state; passengers send only their seat index and are
//     rendered attached. Seat comes from PED::GET_SEAT_PED_IS_USING
//     (0xDDD5FF1AB18934A8, corroborated) — v1 always reported driver.
//   * Client-side resync: divergence snap (>5 m) + dead reckoning
//     (extrapolate up to 0.5 s past the last snapshot). The server
//     already relays full state at 20 Hz; the snap is what pulls a
//     drifted puppet back instead of leaving it desynced forever.
#pragma once

#include <cstdint>
#include <cstring>

namespace gkmp {

// ---------------------------------------------------------------------------
// Wire protocol (UDP). All multi-byte fields little-endian. Max packet 1200.
// Header: magic "GKMP" (4 bytes) | version u8 | type u8 | seq u32.
// seq is per-sender, increments per packet; receivers use it for ordering
// and duplicate suppression on STATE/SNAPSHOT only.
// ---------------------------------------------------------------------------
inline constexpr char     kMagic[4]   = {'G', 'K', 'M', 'P'};
inline constexpr uint8_t  kProtoVer   = 2;
inline constexpr uint16_t kDefaultPort = 7777;
inline constexpr uint8_t  kMaxPlayers = 8;    // protocol ceiling
inline constexpr uint8_t  kSessionCap = 4;    // Legendary's v1 session size
inline constexpr uint8_t  kTickHz     = 20;   // server tick
inline constexpr uint32_t kTimeoutMs  = 5000; // no packet -> slot freed
inline constexpr size_t   kMaxPacket  = 1200;
inline constexpr size_t   kNameLen    = 32;
inline constexpr size_t   kPasswordLen = 32;  // session password, v2
inline constexpr size_t   kChatLen    = 128;  // chat text incl. NUL, v2

enum PacketType : uint8_t {
    PT_HELLO    = 1,  // client -> server: join request
    PT_WELCOME  = 2,  // server -> client: slot assignment + settings
    PT_STATE    = 3,  // client -> server: my snapshot (20 Hz target)
    PT_TELEPORT = 4,  // client -> server: declared position jump
    PT_REQUEST  = 5,  // client -> server: host-only session setting change
    PT_SESSION  = 6,  // server -> all: session setting broadcast
                       // (setting 0 = host changed; hostSlot = new host)
    PT_PING     = 7,  // client -> server: RTT probe (echoes client timestamp)
    PT_PONG     = 8,  // server -> client: PING echo
    PT_LEAVE    = 9,  // client -> server: clean disconnect
    PT_VOICE    = 10, // reserved for M2 proximity voice (PCM PTT)
    PT_KICK     = 11, // server -> client: removed (reason code)
    PT_CHAT     = 12, // both: text chat (v2: implemented; slot 0xFF = system)
    PT_SNAPSHOT = 13, // server -> client: all other players' states, 1 pkt/tick
    PT_ANIM     = 14, // both: animation-state event, sent only on change (v2)
};

// Session settings a host may change (PT_REQUEST / PT_SESSION settingId).
enum SettingId : uint8_t {
    SET_WEATHER   = 1, // value: 32-bit joaat of weather name (u32 bits)
    SET_HOUR      = 2, // value: hour 0..23
    SET_DENSITY   = 3, // value: float density multiplier 0.0..1.0
    SET_TIMESCALE = 4, // value: float time scale (0.4 slow-mo .. 1.0 normal)
};

// Attestation in HELLO: final-mission completion gate (roadmap objective 2).
// 0 = no claim. 1 = claims final mission done. M1 accepts 0 and 1 with a
// log line; enforcement waits on stat discovery (no VI stat hash known yet).
enum Attest : uint8_t { ATTEST_NONE = 0, ATTEST_FINAL_MISSION = 1 };

// Kick reasons (PT_KICK).
enum KickReason : uint8_t {
    KICK_SPEED       = 1, // repeated impossible movement
    KICK_PROTOCOL    = 2, // bad version / malformed packets
    KICK_SLOT_FULL   = 3, // session full
    KICK_ADMIN       = 4, // host/admin removal (M3)
    KICK_BAD_PASSWORD = 5, // session password mismatch (v2)
};

// Animation states (PT_ANIM). Discrete events, sent only when the state
// changes — animations are named state, not continuous state, so they are
// not streamed per tick. The receiver applies ragdoll/dead directly;
// moving/idle/driving are already covered by velocity + coords.
enum AnimState : uint8_t {
    ANIM_IDLE     = 0,
    ANIM_MOVING   = 1,
    ANIM_DRIVING  = 2,
    ANIM_SHOOTING = 3,
    ANIM_RAGDOLL  = 4,
    ANIM_DEAD     = 5,
};

// ---------------------------------------------------------------------------
// Packed wire structs. #pragma pack(1): the wire format must not depend on
// compiler padding. All floats are IEEE-754 little-endian.
// ---------------------------------------------------------------------------
#pragma pack(push, 1)

struct Header {
    char     magic[4]; // "GKMP"
    uint8_t  version;  // 2
    uint8_t  type;     // PacketType
    uint32_t seq;      // per-sender sequence
};

struct HelloPayload {
    char     name[kNameLen]; // UTF-8, NUL-terminated, display name
    uint8_t  attest;         // Attest
    uint8_t  wantsHost;      // 1 = would like host slot if free
    uint8_t  reserved[2];
    char     password[kPasswordLen]; // session password, NUL-terminated (v2)
    // sizeof == 32+1+1+2+32 == 68 bytes
};

struct WelcomePayload {
    uint8_t  slot;       // my slot 0..7 (slot 0 == host)
    uint32_t sessionId;  // server session id (changes per server run)
    uint8_t  tickHz;
    uint8_t  maxPlayers; // session cap for this server
    uint8_t  isHost;     // 1 if I am the host
    uint8_t  reserved;
    // Current session settings follow as (settingId u8, value u32) pairs,
    // terminated by settingId 0. Weather/time/density/timescale.
};

struct PlayerState {
    uint8_t  slot;        // sender slot
    float    x, y, z;     // world position (metres)
    float    heading;     // degrees
    float    vx, vy, vz;  // velocity m/s (sender-computed from deltas)
    int16_t  health;      // current health
    int16_t  maxHealth;   // max health (200 normal, 250 boosted)
    uint8_t  inVehicle;   // 1 = in a vehicle
    uint64_t vehModelKey; // 64-bit model key of vehicle (0 if on foot)
    int8_t   vehSeat;     // -1 driver, 0+ passenger seats (v2: real seat from
                          // PED::GET_SEAT_PED_IS_USING; v1 always sent -1)
    uint64_t pedModelKey; // 64-bit model key of my ped (for puppet spawn)
    uint8_t  flags;       // bit0 = dead
    uint8_t  reserved;
    // sizeof == 1+12+4+12+2+2+1+8+1+8+1+1 == 53 bytes
};

struct SnapshotPayload {
    uint8_t  count;       // number of PlayerState records that follow
    // PlayerState[count] — every OTHER player in the session.
};

struct TeleportPayload {
    float    x, y, z;     // destination (declared BEFORE the jump)
    uint8_t  reason;      // 0 = trainer blink, 1 = other
    uint8_t  reserved[3];
};

struct RequestPayload {
    uint8_t  setting;     // SettingId
    uint32_t valueBits;   // float bits, or u32 for weather/hour
};

struct SessionPayload {
    uint8_t  setting;     // SettingId
    uint32_t valueBits;   // float bits, or u32 for weather/hour
    uint8_t  hostSlot;    // slot that issued the change
    uint8_t  reserved[2];
};

struct PingPayload {
    uint64_t clientMs;    // client millisecond clock, echoed in PONG
};

struct KickPayload {
    uint8_t  reason;      // KickReason
    uint8_t  reserved[3];
};

// v2: text chat. slot = sender slot; 0xFF = server system line
// (join/leave notices). text is NUL-terminated UTF-8. The server relays
// a client's line to all OTHER clients, prefixing the sender's display
// name ("Legendary: hello"); the sender shows its own line locally.
struct ChatPayload {
    uint8_t  slot;        // sender slot, or 0xFF for system
    char     text[kChatLen - 1];
    // sizeof == 1+127 == 128 bytes
};

// v2: animation-state event. Sent client -> server on change only; the
// server relays it to all other clients immediately.
struct AnimPayload {
    uint8_t  slot;        // sender slot
    uint8_t  state;       // AnimState
    uint8_t  reserved[2];
    // sizeof == 4 bytes
};

#pragma pack(pop)

// ---------------------------------------------------------------------------
// Speed validation (server-side anti-teleport). Generous on purpose for a
// private friends session; the point is catching desync/cheat, not policing
// legitimate fast cars. A declared TELEPORT exempts the next check.
// ---------------------------------------------------------------------------
inline constexpr float kMaxFootSpeedMps = 20.0f;  // sprint + margin
inline constexpr float kMaxVehSpeedMps  = 90.0f;  // 324 km/h + margin
inline constexpr float kMaxFlySpeedMps  = 40.0f;  // trainer fly mode
inline constexpr int   kMaxViolations   = 3;      // in kViolationWindowMs
inline constexpr uint32_t kViolationWindowMs = 60000;

// ---------------------------------------------------------------------------
// Client-side resync (v2). The server already relays full state at 20 Hz,
// which IS the periodic full-state resync. These constants govern what the
// receiving client does when a puppet has drifted from the authoritative
// state: snap hard if it is further off than this, and extrapolate
// (dead reckoning) up to this far past the last snapshot when the sender's
// fiber is slow (~6-17 Hz on the 2080).
// ---------------------------------------------------------------------------
inline constexpr float kResyncDivergenceM = 5.0f; // snap if further off
inline constexpr float kDeadReckonMaxS    = 0.5f; // max extrapolation

// ---------------------------------------------------------------------------
// Trainer IPC: named shared memory between GodkingMP.asi (writer) and
// GodkingTrainer.asi (reader) in the SAME game process. No game memory is
// touched. The trainer reads this once per script tick and gates its
// host-only hotkeys; it writes REQUEST fields when the player presses a
// host-only hotkey in-session. GodkingMP's net thread polls requestSeq.
// IPC version stays 1 in protocol v2 (block layout unchanged).
// ---------------------------------------------------------------------------
inline constexpr char kIpcMapName[] = "GodkingMP_Session_v1";

#pragma pack(push, 1)
struct SessionBlock {
    uint32_t magic;       // 0x474B4D50 "GKMP"
    uint32_t version;     // 1
    uint32_t connected;   // 1 = in a session
    uint32_t slot;        // my slot
    uint32_t isHost;      // 1 = I am the host
    uint32_t playerCount; // players in session incl. me
    uint32_t pingMs;      // last RTT to server
    uint32_t serverIp;    // IPv4 of server (network byte order)
    uint16_t serverPort;  // host byte order
    uint16_t reserved16;
    char     hostName[kNameLen]; // host player's display name
    // Last known session settings (host broadcasts).
    uint32_t weatherHash; // joaat of weather name, 0 = unset
    uint32_t hour;        // 0..23
    float    density;     // 0.0..1.0
    float    timeScale;   // 0.4..1.0
    // Trainer -> MP request channel (trainer writes, MP sends + acks).
    uint32_t requestSeq;  // increments per new request (0 = none)
    uint32_t requestAck;  // last requestSeq the MP thread has sent
    uint8_t  requestSetting; // SettingId
    uint8_t  requestPad[3];
    uint32_t requestValueBits;
    // Trainer -> MP teleport declare (trainer writes BEFORE applying the
    // blink locally; MP sends PT_TELEPORT so the server exempts the jump).
    uint32_t teleportSeq; // increments per declared teleport (0 = none)
    uint32_t teleportAck; // last teleportSeq the MP thread has sent
    float    tx, ty, tz;  // declared destination
};
#pragma pack(pop)

inline constexpr uint32_t kIpcMagic = 0x474B4D50u; // "GKMP"

} // namespace gkmp
