GodkingMP — 4-player private multiplayer for the GTA 6 PC port (v0.2)
================================================================
Original mod work. No Rockstar services, no public server, no assets.
v2 beats ViceOnline (PS5-only, 2-player, peer-to-peer, no authority) by
being a dedicated server on PC: the server is the authority, the driver
owns their vehicle, animations sync as events, and sessions are
passworded. See viceonline-sync-lessons.md for the full comparison.

WHAT'S HERE
  GodkingMP.asi         Client plugin (ViceHook). Numpad8 connect/disconnect,
                        Numpad9 detail line. Reads GodkingMP.cfg next to it.
  GodkingMPServer.exe   Dedicated server. Runs on ANY of your 5 PCs, even one
                        not running the game. No game dependency.
  GodkingMP.cfg         Client config: server IP, port, your display name,
                        session password (v2).
  MP-README.txt         This file.
  v1-backup\            The v0.1 binaries, kept for rollback. Do NOT copy
                        this folder into darner\mods — two GodkingMP.asi
                        files would both load and fight.

SETUP (about 5 minutes)
  1. HOST PC: run this on any PC (ThinkPad/Claw dedicated is best, or
     Randy Marsh while playing):
       GodkingMPServer.exe --port 7777 --max-players 4 --host-name Legendary --password godking
     The --password is optional but recommended: without it, anyone on
     your Tailscale mesh who knows the IP:port can join. With it, every
     player's GodkingMP.cfg must carry the same password= line.
     Allow the Windows Firewall prompt for UDP (first run only).
     Note the PC's Tailscale IP from the console (Randy Marsh: <host-tailscale-ip>).
     The console prints a session id (e.g. 9F3A21C0) — share it with
     friends so they know they're joining YOUR session, not a stranger's.
  2. EACH PLAYER PC: copy GodkingMP.asi + GodkingMP.cfg into
     %LOCALAPPDATA%\darner\mods  (same folder as ViceHook.dll).
     Edit GodkingMP.cfg: server=<host PC Tailscale IP>, name=<your name>,
     password=<same as the server's --password, or leave empty>.
  3. Launch the game on each PC. Check ViceHook.log shows
     "GodkingMP v2: loaded".
  4. In game, press Numpad8 to connect. First player in is the host.
     Status line shows slot, HOST, player count, ping. Numpad9 shows the
     detail line (session id, weather, hour, density, time scale).

CHAT (v2 — quick chat, no typing yet)
  Numpad*  "On my way!"      Numpad/  "Follow me"
  Numpad-  "Need backup"     Numpad+  "LOL"
  Lines show in-game for everyone and in the server log. Join/leave
  notices appear as system lines. Free-text typing needs an input UI
  and is an M2 item — quick chat is the cheap version that works now.
  Numpad.  manual resync: snaps all puppets to their latest snapshots
  (use it if a puppet ever looks stuck or drifted).

MENU IN A SESSION
  Your mod menu still works. Per-player stuff (god mode, never wanted,
  infinite ammo, teleport, fly, your own car) is yours only and never
  affects the others. Weather / time / density / slow-mo are HOST-ONLY:
  only the host can change them, and the change goes to everyone.
  A non-host pressing F2/F3/Num2/Num3 sees "Host only" and nothing changes.
  Money does not exist in multiplayer (and can't — no native for it).
  The trainer patch that enforces this (godking-trainer-mp-gating.patch)
  is NOT installed yet — it gets applied and built when we do the first
  live 2-player test, with you present. Until then, host-only rules are
  enforced by the server (it drops non-host requests).

WHAT v2 FIXED vs v1 (and vs ViceOnline)
  * Sessions are passworded (ViceOnline's one good idea). No password on
    the server = anyone on the mesh can join, same as v1.
  * The DRIVER owns their vehicle. Passengers send only their seat and
    ride in the driver's puppet car — no more two simulations fighting
    over one car (ViceOnline's exact failure).
  * Animations sync as events (idle/moving/driving/shooting/ragdoll/dead)
    instead of position-only, so puppets stop gliding and T-posing.
  * If a puppet drifts, the client hard-snaps it back past 5 m and
    dead-reckons up to 0.5 s past the last snapshot (slow fiber fix).
  * Join/leave notices so you know who's in the session.

FIRST TEST (2 players, ~15 min)
  Walk/drive toward each other — you should each see the other's puppet
  move. Enter a car and drive — the other should see you in the car.
  One player rides as PASSENGER — the other should see ONE car with two
  people in it, not two cars. Host presses F3 — both games' weather
  changes. F11 teleport — no kick. One player quits — their puppet
  disappears within ~5 seconds and the others see a "left" line.
  Report what the puppets do: smooth, jittery, wrong model, or absent.
  Known open questions: puppet model key (falls back to your own model),
  passenger seat semantics (driver must report -1, passenger 0 — the
  native is corroborated but unproven in-game), in-game behaviour
  unverified until this test.

KNOWN ISSUES
  * Numpad9 does two things: the trainer spawns your picked vehicle AND
    the MP plugin toggles its detail line. Both fire on one press.
    Harmless, but known since v1; a dedicated MP menu (M2) ends it.
  * Shooting has no puppet animation yet (no TASK_PLAY_ANIM in the VI
    native DB) — the event is sent and recorded, the visual comes in M2
    via scripted anims.

DO NOT
  Do not share these files publicly. Do not point the client at any
  server except your own. Do not expect 128 players yet — 4 first.
