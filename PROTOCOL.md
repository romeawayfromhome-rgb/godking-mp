# GodkingMP wire protocol — version 2

Companion to `ARCHITECTURE.md`. The authoritative definition is
`src/GodkingMPShared.h`; this document is the readable version. All
multi-byte fields are **little-endian**. All structs are packed (no
compiler padding). Max UDP payload: 1200 bytes. Transport: UDP, default
port 7777, over Tailscale or LAN.

v2 changes (Dec 9, 2026 — ViceOnline lessons, see
`viceonline-sync-lessons.md`): HELLO carries a session password;
PT_CHAT is implemented (text chat + join/leave system lines); PT_ANIM
is new (discrete animation-state events); KICK reason 5 (wrong
password). v1 clients cannot join a v2 server (version check) and
vice versa — v1 was never live-tested with real players, so no live
session is broken by the bump.

## 1. Header (10 bytes, every packet)

| Offset | Size | Field | Value |
|---|---|---|---|
| 0 | 4 | magic | `"GKMP"` (0x47 0x4B 0x4D 0x50) |
| 4 | 1 | version | `2` |
| 5 | 1 | type | PacketType (below) |
| 6 | 4 | seq | per-sender sequence, increments per packet |

Packets with a bad magic or version are ignored silently. `seq` is used
for ordering/dup suppression on STATE/SNAPSHOT only in v2; the server
does not enforce strict sequencing (UDP reordering on LAN is rare and a
stale snapshot is replaced 50 ms later).

## 2. Packet types

| Type | Value | Direction | Purpose |
|---|---|---|---|
| HELLO | 1 | client → server | Join request (+ password, v2) |
| WELCOME | 2 | server → client | Slot assignment + current settings |
| STATE | 3 | client → server | My snapshot (~fiber rate, target 20 Hz) |
| TELEPORT | 4 | client → server | Declared position jump (before it happens) |
| REQUEST | 5 | client → server | Host-only session setting change |
| SESSION | 6 | server → all | Session setting broadcast (setting 0 = host changed) |
| PING | 7 | client → server | RTT probe (echoes client ms clock) |
| PONG | 8 | server → client | PING echo |
| LEAVE | 9 | client → server | Clean disconnect |
| VOICE | 10 | both | **Reserved for M2** proximity voice (PCM PTT) |
| KICK | 11 | server → client | Removed, with reason code |
| CHAT | 12 | both | Text chat (v2: implemented) |
| SNAPSHOT | 13 | server → client | All other players' states, one packet per tick |
| ANIM | 14 | both | Animation-state event, on change only (v2) |

## 3. Payloads

### HELLO (68 bytes)
| Field | Type | Notes |
|---|---|---|
| name | char[32] | UTF-8 display name, NUL-terminated |
| attest | u8 | 0 = no claim, 1 = claims final mission done (M1: accepted, logged, unenforced) |
| wantsHost | u8 | 1 = would like host if free (advisory; M1 ignores it — host is first joiner or `--host-name`) |
| reserved | 2 bytes | zero |
| password | char[32] | v2: session password, NUL-terminated (empty = none) |

A server started with `--password` rejects a HELLO whose password does
not match with KICK reason 5 (BAD_PASSWORD), before assigning a slot.
A server with no password accepts any HELLO (v1 behaviour).

### WELCOME (8 bytes + settings)
| Field | Type | Notes |
|---|---|---|
| slot | u8 | my slot 0–7 (slot 0 is host unless `--host-name` says otherwise) |
| sessionId | u32 | changes per server run; clients display it, don't depend on it |
| tickHz | u8 | server tick (20) |
| maxPlayers | u8 | session cap for this server |
| isHost | u8 | 1 if I am the host |
| reserved | u8 | zero |

Then current session settings follow as `(settingId u8, value u32)` pairs,
terminated by a `0` byte. Settings: weather (joaat u32), hour (0–23),
density (float bits), timescale (float bits). A client that joins
mid-session learns the current weather/time from this block. The client
shows the session id in its detail line so the host can share it as an
invite code (mirrors ViceOnline's share-a-code flow).

### STATE (53 bytes) — `PlayerState`
| Field | Type | Notes |
|---|---|---|
| slot | u8 | sender slot (server rejects STATEs for other slots) |
| x, y, z | f32 ×3 | world position, metres |
| heading | f32 | degrees |
| vx, vy, vz | f32 ×3 | velocity m/s, sender-computed from position deltas |
| health | i16 | current health |
| maxHealth | i16 | max health (200 normal, 250 boosted) |
| inVehicle | u8 | 1 = in a vehicle |
| vehModelKey | u64 | 64-bit model key of the vehicle (0 if on foot) |
| vehSeat | i8 | -1 driver, 0+ passengers (**v2: real seat** from `PED::GET_SEAT_PED_IS_USING`, corroborated 0xDDD5FF1AB18934A8; v1 always sent -1) |
| pedModelKey | u64 | 64-bit model key of my ped (for puppet spawn) |
| flags | u8 | bit0 = dead |
| reserved | u8 | zero |

**Vehicle ownership rule (v2):** the driver is the sole sender of
vehicle state. A passenger sends only their seat index (vehSeat >= 0)
and is rendered attached to the driver's puppet vehicle on the receiving
side (matched by model key + proximity, 15 m). This is FiveM's ownership
rule, adopted as the direct fix for ViceOnline's vehicle desync — in
P2P with no owner, both consoles simulated the same car and fought over
it.

### SNAPSHOT (1 + 53×N bytes)
| Field | Type | Notes |
|---|---|---|
| count | u8 | number of `PlayerState` records that follow |
| states | PlayerState[count] | every OTHER player with a live state |

Sent once per server tick per client, only when count > 0. This 20 Hz
full-state relay **is** the periodic resync: a client that drifted gets
the authoritative state 20 times a second. The receiving client also
hard-snaps a puppet whose rendered position is more than 5 m from the
authoritative one (see §7).

### TELEPORT (16 bytes)
| Field | Type | Notes |
|---|---|---|
| x, y, z | f32 ×3 | declared destination |
| reason | u8 | 0 = trainer blink, 1 = other |
| reserved | 3 bytes | zero |

Must be sent **before** the local position jump. It arms a one-shot
exemption for the next STATE's speed check.

### REQUEST (5 bytes) / SESSION (8 bytes)
| Field | Type | Notes |
|---|---|---|
| setting | u8 | 1 weather, 2 hour, 3 density, 4 timescale (0 in SESSION = host changed) |
| valueBits | u32 | float bits, or u32 for weather joaat / hour |
| hostSlot | u8 | (SESSION only) slot that issued the change |
| reserved | 2 bytes | (SESSION only) zero |

REQUEST from any slot other than the host is dropped and logged.
SESSION is broadcast to all clients (and included in WELCOME for joiners).

### PING (8 bytes) / PONG (8 bytes)
| Field | Type | Notes |
|---|---|---|
| clientMs | u64 | client millisecond clock; server echoes it verbatim |

### KICK (4 bytes)
| Field | Type | Notes |
|---|---|---|
| reason | u8 | 1 speed, 2 protocol, 3 slot full, 4 admin (M3), **5 wrong password (v2)** |
| reserved | 3 bytes | zero |

### CHAT (128 bytes) — v2, implemented
| Field | Type | Notes |
|---|---|---|
| slot | u8 | sender slot; 0xFF = server system line |
| text | char[127] | NUL-terminated UTF-8 |

Flow: a client sends its line; the server prefixes the sender's display
name (`"Legendary: hello"`) and relays it to all OTHER clients (the
sender shows its own line locally). System lines (join/leave notices)
are broadcast verbatim with slot 0xFF. v2 clients send quick-chat
preset lines only (Numpad*, /, -, +); free-text typing needs an input
UI and is an M2 item — the wire already carries arbitrary text.

### ANIM (4 bytes) — v2, new
| Field | Type | Notes |
|---|---|---|
| slot | u8 | sender slot |
| state | u8 | AnimState: 0 idle, 1 moving, 2 driving, 3 shooting, 4 ragdoll, 5 dead |
| reserved | 2 bytes | zero |

Sent client → server **only when the state changes**; the server relays
it immediately to all other clients. Animations are discrete state, not
continuous state: syncing position alone leaves puppets gliding or
T-posing (ViceOnline's animation desync). The receiver applies ragdoll
and dead directly; moving/idle/driving ride on velocity + coords.
Shooting is sent and recorded but has no puppet visual in v2 (no
`TASK_PLAY_ANIM` in the VI native DB — M2 via scripted anims).

## 4. Flows

### Join
```
client                          server
  -- HELLO(name, attest, pw) ------>   (wrong pw -> KICK(5), no slot)
  <---------- WELCOME(slot, settings)
  -- STATE (fiber rate) ----------->
  <---------- SNAPSHOT (20 Hz tick, when others exist)
  -- PING (every 2 s) ------------>
  <---------- PONG
  (server broadcasts "X joined the session" as a system CHAT line)
```

### Host-only setting change
```
host client                     server                     other clients
  -- REQUEST(weather) ------------>
                          (only slot == host accepted)
                                  -- SESSION(weather) ---------->
  <---------- SESSION(weather) --   (host applies it too, from broadcast)
```

### Teleport
```
client                          server
  -- TELEPORT(dest) -------------->   (arms one-shot exemption)
  -- STATE(dest) ----------------->   (speed check exempted once)
```

### Chat
```
client A                        server                     client B
  -- CHAT("hello") --------------->
                                  -- CHAT("Legendary: hello") --->
  (A shows its own line locally; B shows the relayed line)
```

### Animation event
```
client A                        server                     client B
  -- ANIM(ragdoll) --------------->   (on change only)
                                  -- ANIM(ragdoll, slot A) ---->
  (B lets physics run A's puppet; A keeps sending position as usual)
```

### Leave / timeout / kick
- Clean: client sends LEAVE; server frees the slot immediately and
  broadcasts a system CHAT line ("X left (left)"). Others stop
  receiving the player in SNAPSHOTs.
- Timeout: no packet for 5 s → server frees the slot; a system CHAT
  line ("X left (timeout)") is broadcast. The client is not told (it
  finds out when its STATEs stop producing SNAPSHOTs / its PINGs stop
  answering).
- Kick: server sends KICK(reason) then frees the slot. Client shows the
  reason and stops sending. A system CHAT line is broadcast.

## 5. Server validation rules (authoritative)

1. **Membership:** unknown senders (no HELLO) get nothing; their packets
   are logged and dropped.
2. **Password:** if the server has `--password`, a HELLO with a
   mismatched password is rejected with KICK(5) and no slot.
3. **Slot binding:** a STATE whose `slot` field is not the sender's
   assigned slot is ignored.
4. **Health sanity:** health 0–1000, max health 1–1000, else STATE dropped.
5. **Speed clamp:** on foot 20 m/s, in vehicle 90 m/s, flying 40 m/s
   (mostly-vertical moves use the fly cap). Computed from distance / dt
   between accepted STATEs. dt ≤ 0 or dt > 2 s is not judged (clock gap).
   A declared TELEPORT exempts the next check. 3 violations in 60 s →
   KICK(1).
6. **Host-only settings:** REQUEST accepted only from the host slot.
7. **Session cap:** HELLO when full → KICK(3) immediately, no slot.
8. **Version:** non-`2` version or bad magic → ignored.

## 6. Client-side resync (v2)

The server's 20 Hz SNAPSHOT is a full-state relay every tick. The
receiving client adds two mechanisms on top:

- **Divergence snap:** the client tracks the last position it applied
  per puppet. If that is more than 5 m from the authoritative position
  in the latest snapshot, the puppet is snapped hard to the
  authoritative position instead of interpolated. This is what pulls a
  drifted puppet back instead of leaving it desynced forever.
- **Dead reckoning:** when the receiver's clock is past the latest
  snapshot (sender fiber is slow, ~6–17 Hz on the 2080), the puppet's
  position is extrapolated from the last known velocity, capped at
  0.5 s past the snapshot.
- **Manual resync:** Numpad. restarts interpolation from the latest
  snapshot for all puppets (snap on the next tick).

## 7. Versioning

- `version` is in every header. A v2 server ignores v1 packets (client
  never joins — visible failure, not silent mismatch).
- New packet types and new STATE fields are additive: v1 clients ignore
  unknown types. STATE grows only in a new protocol version.
- The `SessionBlock` IPC version (trainer ↔ plugin) is separate and
  versioned with its own `version` field (currently 1, unchanged in
  protocol v2).

## 8. Test evidence

`tests/test_fake_clients.py` drives the real server binary with scripted
UDP clients (no game). **22/22 checks pass** on Randy Marsh (MSVC build):

join + host assignment (slot 0 host, slot 1 not) · join notice broadcast
· state relay both directions · CHAT relay with sender name · ANIM relay
· non-host REQUEST dropped · host REQUEST broadcast to all · declared
teleport accepted · 3 undeclared jumps → KICK_SPEED · kicked player
disappears from SNAPSHOTs · PING → PONG · silent client visible then
gone after the 5 s timeout · leaver visible before LEAVE · LEAVE
broadcasts a system CHAT line · 3rd player on a cap-2 server gets
KICK_SLOT_FULL · wrong password gets KICK_BAD_PASSWORD · correct
password joins.

The harness caught one real server bug during v1 development (the session
cap was not enforced — loops used the compile-time 8 instead of the
runtime cap); it was fixed and the suite re-run green. The harness itself
had two bugs along the way (full-duration recv waits let clients hit the
5 s timeout; first-packet-wins read stale buffered snapshots); both are
fixed in the current harness, and the fixes are documented in its comments.
