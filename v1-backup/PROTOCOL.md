# GodkingMP wire protocol — version 1

Companion to `ARCHITECTURE.md`. The authoritative definition is
`src/GodkingMPShared.h`; this document is the readable version. All
multi-byte fields are **little-endian**. All structs are packed (no
compiler padding). Max UDP payload: 1200 bytes. Transport: UDP, default
port 7777, over Tailscale or LAN.

## 1. Header (10 bytes, every packet)

| Offset | Size | Field | Value |
|---|---|---|---|
| 0 | 4 | magic | `"GKMP"` (0x47 0x4B 0x4D 0x50) |
| 4 | 1 | version | `1` |
| 5 | 1 | type | PacketType (below) |
| 6 | 4 | seq | per-sender sequence, increments per packet |

Packets with a bad magic or version are ignored silently. `seq` is used
for ordering/dup suppression on STATE/SNAPSHOT only in v1; the server
does not enforce strict sequencing (UDP reordering on LAN is rare and a
stale snapshot is replaced 50 ms later).

## 2. Packet types

| Type | Value | Direction | Purpose |
|---|---|---|---|
| HELLO | 1 | client → server | Join request |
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
| CHAT | 12 | both | **Reserved for M2** text chat |
| SNAPSHOT | 13 | server → client | All other players' states, one packet per tick |

## 3. Payloads

### HELLO (36 bytes)
| Field | Type | Notes |
|---|---|---|
| name | char[32] | UTF-8 display name, NUL-terminated |
| attest | u8 | 0 = no claim, 1 = claims final mission done (M1: accepted, logged, unenforced) |
| wantsHost | u8 | 1 = would like host if free (advisory; M1 ignores it — host is first joiner or `--host-name`) |
| reserved | 2 bytes | zero |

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
mid-session learns the current weather/time from this block.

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
| vehSeat | i8 | -1 driver, 0+ passengers (**v1 always -1**: no seat native confirmed) |
| pedModelKey | u64 | 64-bit model key of my ped (for puppet spawn) |
| flags | u8 | bit0 = dead |
| reserved | u8 | zero |

### SNAPSHOT (1 + 53×N bytes)
| Field | Type | Notes |
|---|---|---|
| count | u8 | number of `PlayerState` records that follow |
| states | PlayerState[count] | every OTHER player with a live state |

Sent once per server tick per client, only when count > 0.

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
| reason | u8 | 1 speed, 2 protocol, 3 slot full, 4 admin (M3) |
| reserved | 3 bytes | zero |

## 4. Flows

### Join
```
client                          server
  -- HELLO(name, attest) ---------->
  <---------- WELCOME(slot, settings)
  -- STATE (fiber rate) ----------->
  <---------- SNAPSHOT (20 Hz tick, when others exist)
  -- PING (every 2 s) ------------>
  <---------- PONG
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

### Leave / timeout / kick
- Clean: client sends LEAVE; server frees the slot immediately.
- Timeout: no packet for 5 s → server frees the slot; others stop
  receiving the player in SNAPSHOTs. The client is not told (it finds out
  when its STATEs stop producing SNAPSHOTs / its PINGs stop answering).
- Kick: server sends KICK(reason) then frees the slot. Client shows the
  reason and stops sending.

## 5. Server validation rules (authoritative)

1. **Membership:** unknown senders (no HELLO) get nothing; their packets
   are logged and dropped.
2. **Slot binding:** a STATE whose `slot` field is not the sender's
   assigned slot is ignored.
3. **Health sanity:** health 0–1000, max health 1–1000, else STATE dropped.
4. **Speed clamp:** on foot 20 m/s, in vehicle 90 m/s, flying 40 m/s
   (mostly-vertical moves use the fly cap). Computed from distance / dt
   between accepted STATEs. dt ≤ 0 or dt > 2 s is not judged (clock gap).
   A declared TELEPORT exempts the next check. 3 violations in 60 s →
   KICK(1).
5. **Host-only settings:** REQUEST accepted only from the host slot.
6. **Session cap:** HELLO when full → KICK(3) immediately, no slot.
7. **Version:** non-`1` version or bad magic → ignored.

## 6. Versioning

- `version` is in every header. A future v2 bumps it; a v1 server ignores
  v2 packets (client never joins — visible failure, not silent mismatch).
- New packet types and new STATE fields are additive: v1 clients ignore
  unknown types. STATE grows only in a new protocol version.
- The `SessionBlock` IPC version (trainer ↔ plugin) is separate and
  versioned with its own `version` field (currently 1).

## 7. Test evidence

`tests/test_fake_clients.py` drives the real server binary with scripted
UDP clients (no game). 15/15 checks pass on Randy Marsh (MSVC build):

join + host assignment (slot 0 host, slot 1 not) · state relay both
directions · non-host REQUEST dropped · host REQUEST broadcast to all ·
declared teleport accepted · 3 undeclared jumps → KICK_SPEED · kicked
player disappears from SNAPSHOTs · PING → PONG · silent client visible
then gone after the 5 s timeout · 3rd player on a cap-2 server gets
KICK_SLOT_FULL.

The harness caught one real server bug during development (the session cap
was not enforced — loops used the compile-time 8 instead of the runtime
cap); it was fixed and the suite re-run green. The harness itself had two
bugs along the way (full-duration recv waits let clients hit the 5 s
timeout; first-packet-wins read stale buffered snapshots); both are fixed
in the current harness, and the fixes are documented in its comments.
