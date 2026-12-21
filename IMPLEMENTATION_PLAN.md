# GodkingMP implementation plan — 2-player proof-of-concept → 4-player session

## Milestone M0 — DONE (Dec 8, 2026): architecture, protocol, skeletons

- [x] Architecture doc, protocol doc, shared header (`GodkingMPShared.h`).
- [x] Dedicated server (`GodkingMPServer.cpp`, portable C++17, no game
      dependency). Builds clean with g++ (Linux) and MSVC 19.44 (Randy
      Marsh). 187,904-byte exe on the PC.
- [x] Client plugin skeleton (`GodkingMP.cpp`, ViceHook .asi). Builds clean
      with MSVC against the v0.3.2 SDK. 49,152-byte .asi on the PC.
      (One build fix along the way: winsock2.h must precede windows.h or
      ws2tcpip.h fails to compile — fixed in source.)
- [x] Fake-client harness (`tests/test_fake_clients.py`): **15/15 checks
      pass** on Randy Marsh against the MSVC server build. Covers join,
      host assignment, relay both ways, host-only gating, teleport declare,
      speed-kick, timeout, session cap, ping/pong.
- [x] One real server bug found by the harness and fixed: `--max-players`
      was not enforced (loops used the compile-time 8). Re-tested green.
- [x] Menu integration designed (§6 of ARCHITECTURE.md) + trainer patch
      written (`patches/godking-trainer-mp-gating.patch`, dry-run verified
      — see below). ViceMenu's F4 menu cannot be extended (prebuilt binary,
      no menu API); MP controls live in the trainer overlay + Numpad8/9.

**Not done in M0 (by design):** no in-game run of the MP plugin, no
trainer patch applied to the live trainer, nothing installed into
`darner\mods` for Legendary. Staging is on the Desktop only (see M1).

## Milestone M0.2 — DONE (Dec 9, 2026): v2, ViceOnline lessons adopted

- [x] Session password: `--password` on the server, `password=` in the
      client cfg, KICK_BAD_PASSWORD (5) on mismatch. Server without a
      password keeps v1 behaviour (anyone on the mesh may join).
- [x] Text chat: PT_CHAT implemented — server relays lines with the
      sender's name prefixed; join/leave system lines; client shows the
      last 3 lines in the overlay. Quick chat on Numpad*, /, -, +
      ("On my way!", "Follow me", "Need backup", "LOL"). Free-text
      typing still needs an input UI (M2).
- [x] Animation-state events: PT_ANIM (idle/moving/driving/shooting/
      ragdoll/dead), sent on change only, relayed immediately. Receiver
      lets physics run a ragdolling puppet instead of fighting it with
      coords. Shooting has no puppet visual yet (no TASK_PLAY_ANIM in
      the VI DB).
- [x] Driver owns the vehicle: real seat from
      `PED::GET_SEAT_PED_IS_USING` (corroborated 0xDDD5FF1AB18934A8);
      passengers send only their seat and ride in the driver's puppet
      car (model key + 15 m match). Shared vehicles are never hidden or
      moved by the passenger's client.
- [x] Resync: divergence snap past 5 m, dead reckoning up to 0.5 s past
      the last snapshot, manual resync on Numpad. (The server's 20 Hz
      full-state SNAPSHOT relay is the periodic resync.)
- [x] Session id shown in the client detail line (invite code, mirrors
      ViceOnline's share-a-code flow).
- [x] Protocol bumped to v2; harness extended to 22 checks (password,
      chat relay, anim relay, join/leave notices) — **22/22 pass** on
      Randy Marsh, MSVC build.
- [x] Post-harness review fixes (Dec 9): never hide a shared vehicle
      when a passenger becomes a driver (or the driver's vehicle is
      still syncing); re-warp the puppet when its seat changes
      (driver <-> passenger shuffle). Rebuilt client 60,416 B.
- [x] v2 staged in `C:\Users\legen\Desktop\Godking-Mods\` with v1
      binaries kept in `v1-backup\` for rollback. No game restart, no
      `darner\mods` changes — staging only.
- [ ] M1 live test still pending (see M1d): puppet spawn, seat
      convention (-1 driver / 0 passenger), passenger attach, ragdoll
      behaviour, and the 21/21 protocol checks are all unproven in-game
      until Legendary + Hayden connect for real.

## Milestone M1 — 2-player proof-of-concept (next)

Goal: Legendary + Hayden in one session, puppets visible and moving.
Everything here is a checklist, not a hope.

### M1a — Stage (agent, no approval needed — mirrors the Dec 7 pattern)
- [x] Build GodkingMP.asi + GodkingMPServer.exe on Randy Marsh (done M0,
      rebuilt as v2 in M0.2).
- [x] Copy `GodkingMP.asi`, `GodkingMPServer.exe`, `GodkingMP.cfg`,
      `MP-README.txt` into `C:\Users\legen\Desktop\Godking-Mods\`
      (staging only — Legendary installs into `darner\mods` himself, as
      he did Dec 7 with the trainer files). v2 staged Dec 9; v1 binaries
      kept in `v1-backup\` inside the staging folder.
- [ ] Apply the trainer patch to a **copy** of GodkingTrainer.cpp, build
      it as `GodkingTrainer.dll`-test? No — the trainer is a live,
      playtested build. Do NOT rebuild/replace it until the MP plugin's
      first in-game run is scheduled. The patch is applied and built as
      part of the M1 install session, with Legendary present, so a bad
      trainer build is caught immediately (Insert reloads plugins; the
      old .asi files are kept as backup in the staging folder).

### M1b — Host PC (Legendary, 5 minutes)
- [ ] Pick the host PC: ThinkPad or MSI Claw dedicated (recommended), or
      Randy Marsh hosting + playing.
- [ ] Run `GodkingMPServer.exe --port 7777 --max-players 4 --host-name Legendary`
      on the host PC. Note its Tailscale IP from the console line.
- [ ] Allow the Windows Firewall prompt for UDP inbound (first run only).

### M1c — Player PCs (Legendary + Hayden)
- [ ] Each PC: same game build 1.0.2.1, ViceHook + ViceMenu already
      installed (Legendary's is; Hayden's needs the same setup — his PC
      setup is a user-side step).
- [ ] Copy `GodkingMP.asi` + `GodkingMP.cfg` into
      `%LOCALAPPDATA%\darner\mods` on each PC.
- [ ] Edit `GodkingMP.cfg`: `server=<host PC Tailscale IP>`,
      `name=Legendary` / `name=Hayden`.

### M1d — Live test (Legendary + Hayden in-game, ~15 minutes)
- [ ] Both launch the game. Check ViceHook.log shows
      `GodkingMP: loaded` (proves the plugin loaded).
- [ ] Legendary presses Numpad8 (connect). Status line should read
      `slot 0 HOST | 1 players`. Hayden presses Numpad8: `slot 1 | 2 players`.
- [ ] Walk/drive apart, then toward each other. Each should see the
      other's puppet move. Note: smooth glide vs jitter vs frozen.
- [ ] One player enters a car and drives: the other should see the
      puppet in a car that moves with them.
- [ ] One player rides as PASSENGER (v2): the other should see ONE car
      with two people in it, not two cars. If two cars appear, the
      passenger-attach heuristic missed (note the distance/model).
- [ ] One player goes ragdoll (v2): the other's puppet should fall and
      stay down, not glide or snap back upright.
- [ ] Quick chat (v2): Numpad* sends "On my way!" — the other player
      sees the line in-game. Join/leave lines appear when someone
      connects/disconnects.
- [ ] Host presses F3 (weather): both games' weather changes. Non-host
      presses F3: sees "Host only" and nothing changes.
- [ ] One player presses F11 (teleport blink): no kick, puppet reappears
      50 m ahead.
- [ ] One player closes the game: the other's puppet disappears within
      ~5 s.
- [ ] Record: fiber tick rate from ViceHook.log during the session,
      ping from the MP status line, any ViceHook.log errors.

### M1e — Decide from evidence
- Puppet spawn works (model key question settled) → proceed to M2.
- Puppet spawns but looks wrong (wrong model) → fix model-key path
  (fallback already exists; try sender key vs local key explicitly).
- Puppet jitters/freezes → likely fiber-rate vs interpolation; tune
  snapshot rate and interpolation window from measured tick data.
- Plugin doesn't load / crashes → read ViceHook.log, Insert-reload,
  report the exact line. Do NOT keep retrying blindly.

## Milestone M2 — 4-player session + voice + MP menu

- [ ] 4 players (Legendary, Hayden + 2) in one session; 4-way relay
      verified; host failover tested (host leaves, next slot becomes host).
- [ ] Vehicle sync hardening: passenger seats proven in-game (v2
      heuristic), vehicle entry/exit edge cases, puppet vehicle cleanup.
- [ ] Free-text chat input UI (v2 has quick chat only) + nameplates.
- [ ] Proximity voice (PCM PTT, hold V, 16 kHz mono): net thread WASAPI
      capture/render, server relays within 60 m, distance attenuation.
      Discord remains the fallback.
- [ ] Puppet visuals: sender model key path proven, held-weapon sync
      (weapon hash in STATE — needs weapon-hash discovery, same class of
      problem as model keys), shooting puppet animation via scripted
      anims (no TASK_PLAY_ANIM in the VI DB — needs dict discovery).
      Nameplates via overlay (drawText over puppet screen position —
      `HUD::GET_HUD_SCREEN_POSITION_FROM_WORLD_POSITION` exists,
      corroborated).
- [ ] Dedicated in-game MP menu on the ViceHook overlay (drawText/drawRect):
      session list, connect/disconnect, host controls, player list with
      ping, mute/kick (host). This replaces hotkey-only control; it does
      not touch ViceMenu.
- [ ] Server: session log file, `--max-players 8` soak test with fake
      clients, bandwidth measurement at 8 players.

## Milestone M3 — gating, admin, scale

- [ ] Final-mission attestation enforced: stat discovery first (tracer /
      stat-hash work — same blocker class as the lifestyle module), then
      server rejects HELLO with `ATTEST_NONE` (new kick reason) unless
      the client claims + the server can verify. Until then the gate stays
      unenforced and logged, as in M1.
- [ ] Admin: host kick/ban (KICK reason 4), mute, session password /
      invite code, persistent ban list on the host PC.
- [ ] Opus voice (build from source) replacing PCM if bandwidth matters.
- [ ] Mission-state sync (server-owned objectives) — only after the
      mission system (roadmap objective 1) has host hooks; not before.
- [ ] 8-player soak test with real clients; 128-player target stays a
      separate design pass (interest management, NPC authority) per the
      roadmap — not a v1 promise.

## Menu integration work items (in M1, with the trainer patch)

1. Copy `GodkingMPShared.h` into the trainer build dir (or extend the
   trainer CMakeLists include path) — the patch includes it.
2. Apply `patches/godking-trainer-mp-gating.patch` to a copy of
   `GodkingTrainer.cpp`; verify with `patch --dry-run` first (already
   done here — see patch header).
3. Build the patched trainer alongside GodkingMP.asi; keep the current
   known-good trainer .asi as backup in the staging folder.
4. Install both .asi files + GodkingMP.cfg in `darner\mods` (Legendary).
5. In-game check: offline behaviour unchanged (trainer works exactly as
   today when not connected); in-session, F2/F3/Num2/Num3 are host-gated
   and F11 declares its teleport (server log shows "declared teleport",
   no kick).

## Risks (named, with the mitigation that exists)

| Risk | Mitigation |
|---|---|
| Puppet spawn fails (model-key question) | Fallback to local model key is implemented; live test decides; spawn failures are logged per slot (max 5 tries, then waits for rejoin) |
| Puppets jitter (fiber 6–17 Hz vs game 15 FPS) | Interpolation between snapshots is implemented; tune window from measured tick data in M1d |
| Trainer patch breaks the known-good trainer | Patch applies to a copy; old .asi kept as backup; Insert reloads plugins live |
| Host PC / Tailscale hiccup mid-session | Server is stateless per tick; clients re-HELLO and rejoin; host failover covers host disconnect |
| Take-Two / Rockstar attention | Private session, no public server, no Rockstar services touched, no assets distributed; same posture as the rest of the mod work |
| Scope creep to 128 players too early | M1/M2 prove 2 then 4; 128 stays a roadmap item with its own design pass |

## What Legendary needs to do (nothing else is waiting on him)

1. Pick the host PC (ThinkPad / Claw dedicated, or Randy Marsh host+play).
2. Install `GodkingMP.asi` + `GodkingMP.cfg` into `darner\mods` on his PC
   (and Hayden's), with `server=` set to the host PC's Tailscale IP.
3. Be present for the M1 live test (2 players, ~15 min) and report what
   the puppets do — smooth, jittery, wrong model, or absent.
4. Nothing about this build touches his save, his game files, or any
   Rockstar service.
