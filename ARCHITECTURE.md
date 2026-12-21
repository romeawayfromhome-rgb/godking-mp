# GodkingMP — 4-player private multiplayer for the GTA 6 PC port

Date: 2026-12-08. Status: **v0.2 built and protocol-verified (Dec 9).**
Server + client plugin compile clean (MSVC 19.44 on Randy Marsh) and the
server passes a 22/22 fake-client harness on the PC. **Nothing here has run
in-game yet** — the puppet/spawn path is the next live test (M1).

v0.2 (Dec 9, 2026) adopts the ViceOnline lessons
(`viceonline-sync-lessons.md`): session password, text chat (quick chat),
animation-state events, driver-owns-vehicle with real seat discovery,
divergence snap + dead reckoning. ViceOnline is P2P with no authority —
that is why its vehicles and animations desync. Our dedicated-server
model is the correct call, and v2 takes its one good idea (session ID +
password) plus the FiveM ownership rule as the fix for its exact failure.

Original code only. No Rockstar assets, no game files, no leaked builds,
no TeK code (TeK's 2-player build is private; we never saw it). Story mode,
offline/private only: clients talk to our own dedicated server over UDP on
LAN/Tailscale, never to any Rockstar service.

## 1. Verified facts this design stands on

- **ViceHook works in-game.** ViceHook.log, Dec 7 2026 20:44–21:07: ViceHook
  0.3.2 loaded all three staged plugins + ViceMenu, game build 1794606036
  (Xbox Series 1.0.2.1), 6,820 natives bound, scripts run in game thread 8.
  Legendary toggled the wheel mod off/on and ViceMenu gave a Gunslinger set.
  The plugin pipeline is proven; only the new MP plugin is unproven.
- **The script fiber is slow on the RTX 2080.** Same log: script ticks
  17.4/s, then 5.7–7.8/s over 10 s windows while the game ran ~15 FPS.
  Design consequence: the client sends snapshots at **fiber rate
  (~6–17 Hz, typically ~10 Hz), not 20 Hz**. The server still ticks at
  20 Hz; interpolation on the receiving side covers the gaps.
- **GTA 6 has no usable netcode of its own.** NativeDB (build 1.0.2.1,
  6,829 natives): the NETWORK namespace has 80 natives — handles, time,
  spawn config, a few entity-networked queries — but **no packet send /
  receive, no session create/join, no entity registration, no player
  count** (`NETWORK_GET_NETWORK_ID_FROM_ENTITY`,
  `NETWORK_REGISTER_ENTITY_AS_NETWORKED`, `GET_NUMBER_OF_PLAYERS` are all
  absent). GTA V had 882 network natives; VI has 80, and none of them move
  game state. Conclusion, checked against the DB, not assumed: **all
  multiplayer state movement must be custom-built** (our UDP protocol).
  TeK's Nov 26 two-player clip is consistent with this: same problem, same
  likely approach (puppets), private code.
- **The puppet primitives exist.** Corroborated or better in the NativeDB:
  `ENTITY::SET_ENTITY_COORDS` (verified-medium), `SET_ENTITY_HEADING`,
  `SET_ENTITY_VELOCITY`, `SET_ENTITY_ROTATION`, `GET/SET_ENTITY_HEALTH`,
  `IS_ENTITY_DEAD`, `SET_ENTITY_INVINCIBLE`, `SET_ENTITY_COLLISION`,
  `SET_ENTITY_VISIBLE`, `SET_ENTITY_AS_NO_LONGER_NEEDED`,
  `PED::SET_PED_INTO_VEHICLE`, `TASK::TASK_WARP_PED_INTO_VEHICLE`,
  `PED::IS_PED_IN_ANY_VEHICLE`, `PED::GET_VEHICLE_PED_IS_USING`,
  `VEHICLE::GET_PED_IN_VEHICLE_SEAT`, `ENTITY::GET_ENTITY_MODEL`,
  plus ViceHook SDK `spawnPed` / `spawnVehicle` (64-bit model keys).
  `PED::VI_CREATE_PED_ASYNC` and `VEHICLE::VI_CREATE_VEHICLE_ASYNC`
  exist but are inferred-medium with `any`-typed params, so v1 uses the
  ViceHook spawners instead.
- **The darner mods folder exists and is in use.**
  `%LOCALAPPDATA%\darner\mods` holds the three staged .asi files +
  ViceHook.dll + ViceMenu.asi (installed by Legendary Dec 7, ~20:40).
  A new file appeared on the Desktop staging folder the same evening,
  `worldsmith.dll` (7,007,232 bytes) — not ours, not touched.

## 2. Host / client model

```
  Player PC (game + GodkingMP.asi) ─┐
  Player PC (game + GodkingMP.asi) ─┼─ UDP 7777 ── GodkingMPServer.exe
  Player PC (game + GodkingMP.asi) ─┤   (dedicated, no game, any of the 5 PCs)
  Player PC (game + GodkingMP.asi) ─┘
```

- **Dedicated server, not listen-host.** `GodkingMPServer.exe` is a
  standalone console process with no game dependency. It runs on any PC —
  recommended: the ThinkPad or the MSI Claw as a dedicated host (no GPU
  needed, server load is ~5 KB/s per player), or Randy Marsh hosting while
  also playing (load is negligible). Legendary explicitly approved a
  separate host computer.
- **Host = first player to join** (slot 0), or the player named with
  `--host-name`. If the host leaves, the lowest active slot becomes host
  and everyone is told (host-change broadcast). Host is a session role,
  not a network role: the server is always the authority; the host is the
  only player allowed to change session-wide settings.
- **Session cap is 4** (Legendary's ask). The protocol ceiling is 8 slots;
  `--max-players` sets the cap (2–8). 128 players stays a roadmap target
  for a later design pass — 4 first, prove it, then scale.
- **No lobby / matchmaking / server browser in v1.** Direct connect by IP:
  the client reads `GodkingMP.cfg` next to the .asi
  (`server=<Tailscale IP>`, `port=7777`, `name=Legendary`) and Numpad8
  connects. A server browser is M2 polish, not a v1 need for 4 friends.

## 3. Transport

- **UDP, port 7777, over Tailscale.** All five PCs are on the Tailscale
  mesh (Randy Marsh is <host-tailscale-ip>), so clients connect to the host PC's
  `100.x` address. No port forwarding, no public exposure, no relay.
  LAN fallback: the host PC's `192.168.x.x` address works the same way.
- **Why UDP:** snapshots are perishable — a lost position update is
  replaced 50 ms later; TCP retransmits would add stale data and latency.
  Join/leave/kick/settings use the same datagrams with server-side
  acknowledgement by effect (WELCOME / SESSION broadcast), not by TCP.
- **Bandwidth (measured by design, not by hope):** STATE is 53 bytes +
  10-byte header = 63 bytes × ~10–20 Hz ≈ 1.3 KB/s up per client.
  SNAPSHOT with 3 remotes ≈ 10 + 3×53 = 169 bytes × 20 Hz ≈ 3.4 KB/s
  down. Voice (M2) adds ~32 KB/s per active talker (16 kHz mono 16-bit
  PCM). All trivial on LAN/Tailscale.
- **Timeouts:** no packet for 5 s → slot freed, others stop seeing the
  player. Heartbeats are the STATE packets themselves; PING/PONG every
  2 s measures RTT for the status line.

## 4. What syncs

| Field | Source native / path | Rate | Notes |
|---|---|---|---|
| Position (x, y, z) | `ENTITY::GET_ENTITY_COORDS` | fiber tick | Interpolated on receipt |
| Heading | `ENTITY::GET_ENTITY_HEADING` | fiber tick | Applied directly |
| Velocity | position deltas, fiber side | fiber tick | `GET_ENTITY_SPEED` is scalar only; vector is derived |
| Health / max health | `ENTITY::GET_ENTITY_HEALTH` / `GET_ENTITY_MAX_HEALTH` | fiber tick | Puppet health set from this |
| Dead flag | `ENTITY::IS_ENTITY_DEAD` | fiber tick | Puppet dropped once on flag |
| In vehicle? | `PED::IS_PED_IN_ANY_VEHICLE` | fiber tick | Drives vehicle sync |
| Vehicle model key | `ENTITY::GET_ENTITY_MODEL` on current vehicle | on change | 64-bit key in STATE |
| Vehicle seat | `PED::GET_SEAT_PED_IS_USING` (0xDDD5FF1AB18934A8, corroborated) | fiber tick | **v2: resolved.** -1 driver, 0+ passengers. Driver owns the vehicle; passengers send only their seat and ride in the driver's puppet car (matched by model key + 15 m proximity). M1 test must confirm the -1-driver convention in-game. |
| Anim state | `IS_PED_RAGDOLL`, `IS_PED_SHOOTING`, speed, vehicle/dead flags | on change | **v2:** PT_ANIM events (idle/moving/driving/shooting/ragdoll/dead). No `TASK_PLAY_ANIM` in the VI DB, so shooting has no puppet visual yet. |
| Ped model key | `ENTITY::GET_ENTITY_MODEL` on player ped | on change | For puppet spawn; 32/64-bit question, see §8. |
| Weather / hour / density / time scale | host REQUEST → server broadcast | on change | Session-wide, host-only (§6) |
| Money / inventory / mission state | — | — | **Not synced.** Money is impossible (no native). Missions are M3. |

What does **not** sync in v2 (deliberate): weapons held/fired, wanted
level (per-player local state), NPCs/peds/traffic (each client simulates
its own ambient world), radio, phone, mission progress. Animations now
sync as events (v2); shooting has no puppet visual yet. A remote player
is a puppet ped (+ their vehicle) that mirrors position, heading, health,
vehicle and animation state — enough to drive around Vice City together,
not a full GTA Online clone. Each item is a named M2/M3 item, not a
forgotten one.

## 5. Puppets — how a remote player appears in your game

1. Net thread receives a SNAPSHOT for slot N. Fiber sees a new slot.
2. Fiber calls ViceHook `spawnPed(modelKey, pos, heading, &ped)`.
   Model key = the sender's `pedModelKey` from STATE; if zero or refused,
   falls back to my own ped's model key (puppet looks like me — known
   limitation, §8).
3. Puppet is made invincible (`SET_ENTITY_INVINCIBLE`) and non-ragdoll
   (`SET_PED_CAN_RAGDOLL` FALSE) so local traffic/peds/cops can't kill a
   representation of a friend. PvP damage sync is M2; in v1 you cannot
   damage each other's puppets.
4. Every fiber tick the puppet is moved: `SET_ENTITY_COORDS` (interpolated
   between the last two snapshots), `SET_ENTITY_HEADING`,
   `SET_ENTITY_VELOCITY` (helps the game's animation blend; coords alone
   look slidey).
5. Vehicle: when the remote player is in a vehicle, the fiber spawns that
   vehicle model (`spawnVehicle`), warps the puppet in
   (`TASK_WARP_PED_INTO_VEHICLE`), and moves the **vehicle** each tick
   instead of the ped. When they exit, the puppet is moved by coords (out
   of the car) and the stale vehicle is hidden + marked no-longer-needed.
   **v2 passenger rule:** if the remote player reports a passenger seat,
   the fiber first looks for an existing puppet vehicle of the same model
   within 15 m (the driver's puppet car) and warps the puppet into that
   seat instead of spawning a second car. The driver is the sole sender
   of vehicle state; the passenger never moves the vehicle.
6. Disconnect/timeout: puppet hidden (`SET_ENTITY_VISIBLE` FALSE) +
   `SET_ENTITY_AS_NO_LONGER_NEEDED` and the game cleans it up.
   `DELETE_ENTITY` exists in the DB but takes a pointer argument whose
   calling convention is unproven here, so v1 does **not** call it — hide
   + release is the safe path. (Open question §8.) A shared (passenger)
   vehicle is never hidden by the passenger's cleanup — it belongs to
   the driver's slot.
7. **v2 resync:** if the last applied puppet position is more than 5 m
   from the authoritative snapshot position, the puppet hard-snaps to
   the authoritative position instead of interpolating. If the receiver
   is past the latest snapshot, the position is extrapolated from the
   last known velocity, capped at 0.5 s (dead reckoning — covers the
   slow 6–17 Hz fiber send rate). Numpad. forces a manual resync.

## 6. Menu integration — the mod menu in a multiplayer session

The menu layer already exists and is part of this build, not a separate
thing: **ViceMenu.asi** (F4, prebuilt v0.3.2) + **GodkingTrainer.asi**
(hotkeys + overlay) + **ExplosiveBalls.asi** (Numpad7).

**Hard limit, stated plainly:** ViceMenu.asi is a prebuilt binary from the
ViceHook release. There is no SDK menu API and no source. **We cannot add
entries to its F4 menu.** Its existing functions (e.g. giving a weapon
set — the log shows "Gave the Gunslinger set") keep working in-session as
local-only actions. If Legendary wants a real in-game MP menu, M2 builds
one on ViceHook's `drawText`/`drawRect` overlay — it is not an extension
of ViceMenu.

**MP menu surface in v2:** GodkingTrainer overlay (status line) +
GodkingMP overlay (slot/host/players/ping/session id/chat lines) +
hotkeys + notifications.
Numpad8 connect/disconnect, Numpad9 MP detail. Quick chat: Numpad*
"On my way!", Numpad/ "Follow me", Numpad- "Need backup", Numpad+
"LOL". Numpad. manual resync. **Known collision:** the trainer also
uses Numpad9 (spawn picked vehicle) — both handlers fire on one press.
Harmless, but known since v1; a dedicated MP menu (M2) ends it.

**Authority classes — every menu option classified:**

| Option | Class | Enforcement |
|---|---|---|
| God mode (F7), never wanted (F8), infinite ammo (F9), infinite stamina (Num1), health boost (F5), vehicle god/repair on *your* vehicle (F10), vehicle boost (F12), fly mode (Num0), radio skip (Num5), duplicate *your* vehicle (Num4), ExplosiveBalls (Num7), ViceMenu weapon sets (F4) | **LOCAL** — your ped/vehicle only, never synced | None needed. Server doesn't care; it only validates movement. God mode shows as full health to others, which is what it means. |
| Teleport blink 50 m (F11) | **LOCAL, declared** | Trainer writes the destination into the shared block *before* applying it; GodkingMP sends PT_TELEPORT; server exempts the next speed check. Undeclared jumps are speed violations (3 → kick). |
| Time of day (F2), weather (F3), ped/traffic density (Num2), slow motion (Num3) | **HOST** — session-wide, host only | Client gate in the trainer (see below) + server drops non-host REQUESTs. All clients apply the broadcast value. |
| Money / anything economy or save-touching | **DISABLED in MP** | Money spawning is not possible yet, period: no player-money native exists and ViceHook says so. Nothing to gate — the option does not exist in the trainer. If a money path ever appears, it stays server-side (M3), never client-trusted. |

**How the gate works (IPC, no game memory touched):** GodkingMP.asi
creates a named file mapping `GodkingMP_Session_v1` holding a versioned
`SessionBlock` (see `src/GodkingMPShared.h`): connected, my slot, am I
host, player count, ping, server address, current session settings, plus
two trainer→MP channels (setting request + teleport declare, each with a
sequence number and an ack). GodkingTrainer.asi (patched, see
`patches/godking-trainer-mp-gating.patch`) opens the mapping once and reads
it every script tick:

- Non-host presses F2/F3/Num2/Num3 → trainer shows
  "Host only — ask &lt;host&gt;" and does **not** apply anything locally.
- Host presses one → trainer writes the request into the block (does not
  apply locally either); GodkingMP's net thread sends PT_REQUEST; the
  server broadcasts; **all** clients (host included) apply the broadcast
  value through GodkingMP's fiber. One path, no divergence.
- In-session, the trainer **stops applying** density and time scale itself
  (its per-frame `SET_TIME_SCALE` / density calls would fight the MP
  plugin's broadcast application every tick). Offline, the trainer behaves
  exactly as today.
- The trainer's status line gains MP state (slot, host, players, ping)
  from the same block.

**Why the trainer must not apply host settings locally even for the host:**
if the host's trainer set weather locally and the broadcast later set it
again, the two paths could disagree after a dropped packet. Single source
of truth = server broadcast. The host's own game applies the setting when
its own broadcast comes back (~50 ms later — imperceptible).

## 7. Authority, validation, and anti-cheat (private session, light touch)

The server is authoritative for: membership, slot assignment, host
identity, session settings, and movement sanity. It is **not** a world
simulator and it does not trust clients for rewards — there is no reward
path at all in v1.

- **Speed clamp:** on foot 20 m/s, in vehicle 90 m/s (324 km/h), flying
  40 m/s. Exceeding it is a violation; 3 violations in 60 s → kick.
  The clamp is generous on purpose — this is four friends, not a public
  server. A declared PT_TELEPORT exempts the next check. A clock gap
  (dt > 2 s between STATEs) is not judged, so a lag spike can't kick you.
- **Health sanity:** health must be 0–1000 and max health 1–1000, else the
  STATE is dropped. God mode is allowed (it just reports full health).
- **Host-only settings:** server drops PT_REQUEST from any slot other than
  the host, and logs it.
- **Session password (v2):** server `--password` set → HELLO must carry
  it, else KICK(5). No password set → anyone on the mesh may join.
- **Version check:** wrong protocol version → packet ignored (HELLO with a
  bad version gets no WELCOME; it just never joins).
- **No client-trusted economy:** nothing in the protocol grants money,
  items, or mission progress. Missions (M3) will be server-owned state.

## 8. Open questions (blockers are named, not hidden)

1. **Puppet spawn with a remote model key.** `GET_ENTITY_MODEL` returns a
   32-bit hash; `spawnPed`/`spawnVehicle` take 64-bit keys. The trainer's
   vehicle-duplicate has the same open question. Fallback (local model
   key) is implemented; live test decides.
2. **Vehicle seat.** ~~No VI native for "which seat is this ped in" was
   found. v1 reports driver (-1).~~ **v2 resolved:** `PED::GET_SEAT_PED_IS_USING`
   (0xDDD5FF1AB18934A8, corroborated, (entity) → int) gives the seat.
   M1 test must confirm the -1-driver convention in-game (a passenger
   must report 0, not -1) and that the passenger-attach heuristic finds
   the driver's puppet car.
3. **Puppet visual correctness.** Remote player model keys for Lucia vs
   Jason, clothing, and held weapons are M2. v1 puppets may all look like
   the local player's model.
4. **Per-frame state race.** The game re-applies ped state every frame;
   our fiber (6–17 Hz) moves puppets between game ticks. Whether puppets
   glide or jitter is only answerable in-game.
5. **DELETE_ENTITY calling convention.** Exists (corroborated) but takes a
   pointer arg; unproven here, so cleanup is hide + no-longer-needed.
6. **Final-mission attestation.** The roadmap gates online access on
   final-mission completion. No VI stat hash for it is known yet, so M1
   accepts `ATTEST_NONE` with a log line. Enforcement is M3, after stat
   discovery (tracer/stat work, same as the lifestyle module's blocker).
7. **Voice.** M2. Design in §9; M1 stopgap is Discord.
8. **Hayden's PC.** The second player needs the same game build (1.0.2.1),
   ViceHook, GodkingMP.asi + GodkingMP.cfg, and a Tailscale connection.
   That setup is a user-side step, not something this build can do.

## 9. Voice (M2 design, not built)

- **M1 stopgap:** Discord / any external voice. The game has no voice
  natives to hook (`NETWORK` has no voice path; only an ambient voice-name
  hash and a ped voice-volume guide native exist).
- **M2 approach:** push-to-talk (hold V — free in the trainer) over the
  same UDP socket, new packet type PT_VOICE (reserved in the protocol).
  WASAPI capture in the net thread, 16 kHz mono 16-bit PCM, 20 ms frames.
  Server relays voice only to players within 60 m (proximity); the
  receiving client plays it via WASAPI render with volume scaled by
  distance. No Opus in M2 — building Opus from source is its own
  sub-project; PCM at ~32 KB/s per talker is affordable on LAN/Tailscale,
  and Opus becomes an M3 optimization if bandwidth ever matters.
- **M3:** Opus encode/decode, voice activity detection instead of PTT,
  server-side moderation hooks (mute/kick).

## 10. Host PC and network setup

- Server command: `GodkingMPServer.exe --port 7777 --max-players 4 --password godking`
  (add `--host-name Legendary` to pin the host instead of first-joiner).
  `--password` is optional but recommended; clients must carry the same
  `password=` in GodkingMP.cfg. It prints its session id and the port;
  clients connect to the host PC's Tailscale IP (e.g. Randy Marsh `<host-tailscale-ip>`) on that UDP port.
- Recommended: ThinkPad or MSI Claw as the dedicated host (no game, no
  GPU needed). Randy Marsh can host + play; the server's CPU/bandwidth
  load is negligible next to the game.
- Every player PC needs: same game build 1.0.2.1, ViceHook + GodkingMP.asi
  + GodkingMP.cfg in `%LOCALAPPDATA%\darner\mods`, Tailscale running.
- Firewall: allow `GodkingMPServer.exe` UDP inbound on the host PC
  (Windows Firewall prompt on first run); clients need no inbound rule.

## 11. File map

```
multiplayer/
  ARCHITECTURE.md            this file
  PROTOCOL.md                wire format + packet flows
  IMPLEMENTATION_PLAN.md     milestones M0–M3, test checklists
  src/
    GodkingMPShared.h        protocol + trainer IPC (shared by all)
    GodkingMPServer.cpp      dedicated server (portable C++17)
    GodkingMP.cpp            client plugin (ViceHook .asi, Windows)
    CMakeLists.txt           MSVC build for the plugin
    build-mp.bat             build GodkingMP.asi on Randy Marsh
    build-server.bat         build GodkingMPServer.exe on Randy Marsh
  tests/
    test_fake_clients.py     4-client protocol harness (15 checks)
  patches/
    godking-trainer-mp-gating.patch   trainer changes for §6 (apply at M1)
```

## 12. What was verified vs assumed

| Claim | Status | Evidence |
|---|---|---|
| ViceHook loads plugins in-game; fiber runs | Verified | ViceHook.log Dec 7 (6,820 natives, scripts in thread 8, wheel toggled, Gunslinger set given) |
| Fiber tick rate ~6–17 Hz on the 2080 | Verified | Same log (17.4 → 5.7–7.8 ticks/s over 10 s windows) |
| No Rockstar packet/session natives exist | Verified | NativeDB scan: 80 NETWORK natives listed in §1; session/packet natives absent |
| Puppet primitives exist by name | Verified (existence) | NativeDB ids + confidence in §1; behaviour unproven |
| Server: join/host/relay/teleport/kick/timeout/cap | Verified | 15/15 fake-client harness on Randy Marsh, MSVC build (v1) |
| Server v2: password/chat/anim/join-leave notices | Verified | 22/22 fake-client harness on Randy Marsh, MSVC build (Dec 9) |
| Server: --max-players actually caps | Verified (after a fix) | Harness caught the bug (cap ignored); fixed, re-tested 15/15 |
| Client plugin compiles + links vs ViceHook SDK | Verified | MSVC build OK, GodkingMP.asi 49,152 bytes (v1); v2 build verified below |
| Seat discovery native exists | Verified (existence) | `PED::GET_SEAT_PED_IS_USING` 0xDDD5FF1AB18934A8, corroborated; -1-driver convention unproven in-game |
| Anim-state natives exist | Verified (existence) | `IS_PED_RAGDOLL` 0xA7E3A4AAB81B1688, `IS_PED_SHOOTING` 0x32F80E5ECB9E97D7, corroborated; no `TASK_PLAY_ANIM` in the VI DB |
| Puppet spawn / movement in-game | **Assumed** | Needs M1 live test |
| Model-key 32→64-bit question | **Assumed** | Fallback implemented; live test decides |
| ViceMenu cannot be extended | Verified (by absence) | Prebuilt binary; SDK has no menu API; F4 menu is closed |
| Money in MP | Impossible (no native) | ViceHook: "money: not possible yet"; no player-money native in DB |
