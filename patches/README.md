# Trainer MP-gating patch

`godking-trainer-mp-gating.patch` — unified diff against
`mod-loader-package/GodkingTrainer.cpp` as of Dec 8, 2026.

What it does (7 hunks):
1. Includes `GodkingMPShared.h` + adds the session-block helpers
   (`mpInSession`, `mpIsHost`, `mpSendRequest`, `mpDeclareTeleport`).
   Copy `GodkingMPShared.h` into the trainer build dir before building.
2. F2 (time) / F3 (weather) in `onKey`: in-session they become host-only
   server requests instead of local changes. Non-host sees "Host only".
3. Numpad2 (density) / Numpad3 (slow-mo): same host-only request routing.
4. Teleport (F11): declares the jump into the shared block *before* the
   local coords set, so the server exempts it from the speed check.
5. Per-frame density + time-scale application in `scriptMain`: skipped
   while in a session (the MP plugin applies broadcast values; the
   trainer would fight it every tick).
6. Status line gains MP state (slot, HOST, players, ping).
7. `DllMain`: opens/closes the named file mapping.

Verified Dec 8, 2026:
- `patch --dry-run` applies cleanly to the current trainer source.
- Patched file compiles clean with MSVC 19.44 against the ViceHook v0.3.2
  SDK (built as GodkingTrainerMP.asi in a scratch dir on Randy Marsh;
  NOT staged or installed — the live trainer is untouched).

Apply at M1 install time, with Legendary present (see
IMPLEMENTATION_PLAN.md). Keep the current known-good trainer .asi as
backup in the staging folder. Offline behaviour is unchanged: when no
MP session is active, every hotkey works exactly as today.
