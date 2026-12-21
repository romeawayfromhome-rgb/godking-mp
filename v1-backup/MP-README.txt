GodkingMP — 4-player private multiplayer for the GTA 6 PC port (v0.1)
================================================================
Original mod work. No Rockstar services, no public server, no assets.

WHAT'S HERE
  GodkingMP.asi         Client plugin (ViceHook). Numpad8 connect/disconnect,
                        Numpad9 detail line. Reads GodkingMP.cfg next to it.
  GodkingMPServer.exe   Dedicated server. Runs on ANY of your 5 PCs, even one
                        not running the game. No game dependency.
  GodkingMP.cfg         Client config: server IP, port, your display name.
  MP-README.txt         This file.

SETUP (about 5 minutes)
  1. HOST PC: run this on any PC (ThinkPad/Claw dedicated is best, or
     Randy Marsh while playing):
       GodkingMPServer.exe --port 7777 --max-players 4 --host-name Legendary
     Allow the Windows Firewall prompt for UDP (first run only).
     Note the PC's Tailscale IP from the console (Randy Marsh: <host-tailscale-ip>).
  2. EACH PLAYER PC: copy GodkingMP.asi + GodkingMP.cfg into
     %LOCALAPPDATA%\darner\mods  (same folder as ViceHook.dll).
     Edit GodkingMP.cfg: server=<host PC Tailscale IP>, name=<your name>.
  3. Launch the game on each PC. Check ViceHook.log shows
     "GodkingMP: loaded".
  4. In game, press Numpad8 to connect. First player in is the host.
     Status line shows slot, HOST, player count, ping.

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

FIRST TEST (2 players, ~15 min)
  Walk/drive toward each other — you should each see the other's puppet
  move. Enter a car and drive — the other should see you in the car.
  Host presses F3 — both games' weather changes. F11 teleport — no kick.
  One player quits — their puppet disappears within ~5 seconds.
  Report what the puppets do: smooth, jittery, wrong model, or absent.
  Known open questions: puppet model key (falls back to your own model),
  passenger seats (v1 reports driver only), in-game behaviour unverified.

DO NOT
  Do not share these files publicly. Do not point the client at any
  server except your own. Do not expect 128 players yet — 4 first.
