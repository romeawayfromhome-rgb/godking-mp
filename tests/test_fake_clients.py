#!/usr/bin/env python3
"""Fake-client harness for GodkingMPServer (protocol v2).

Drives the REAL server binary with scripted UDP clients — no game needed.
Constants must match src/GodkingMPShared.h; the struct formats below are
the packed wire layout (little-endian, no padding).

v2 additions over v1: HELLO carries a 32-byte session password;
PT_CHAT (12) is implemented (server relays lines, prefixed with the
sender's name; system lines for join/leave); PT_ANIM (14) relays
animation-state events; KICK reason 5 = wrong password.

Usage:
    python3 test_fake_clients.py [--server ./GodkingMPServer] [--port 17777]
Exit 0 = all checks pass. Prints PASS/FAIL per check.
"""
import argparse
import socket
import struct
import subprocess
import sys
import time

MAGIC = b"GKMP"
VER = 2
PT_HELLO, PT_WELCOME, PT_STATE, PT_TELEPORT = 1, 2, 3, 4
PT_REQUEST, PT_SESSION, PT_PING, PT_PONG = 5, 6, 7, 8
PT_LEAVE, PT_VOICE, PT_KICK, PT_CHAT, PT_SNAPSHOT = 9, 10, 11, 12, 13
PT_ANIM = 14
SET_WEATHER, SET_HOUR, SET_DENSITY, SET_TIMESCALE = 1, 2, 3, 4
KICK_BAD_PASSWORD = 5

HDR = struct.Struct("<4sBBI")                    # 10 bytes
HELLO = struct.Struct("<32sBB2s32s")             # 68 (v2: + password)
WELCOME = struct.Struct("<BIBBBB")               # 8
STATE = struct.Struct("<BfffffffhhBQbQBB")       # 53
TELEPORT = struct.Struct("<fffB3s")              # 16
REQUEST = struct.Struct("<BI")                   # 5
SESSION = struct.Struct("<BIB2s")               # 8
PING = struct.Struct("<Q")                       # 8
KICK = struct.Struct("<B3s")                     # 4
CHAT = struct.Struct("<B127s")                   # 128 (v2)
ANIM = struct.Struct("<BB2s")                    # 4 (v2)

CHECKS = []


def check(name, ok, detail=""):
    CHECKS.append((name, ok, detail))
    print(("PASS " if ok else "FAIL ") + name + (f" — {detail}" if detail else ""))


class Client:
    def __init__(self, name, port):
        self.name = name
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(0.5)
        self.addr = ("127.0.0.1", port)
        self.seq = 0
        self.slot = None
        self.is_host = None

    def send(self, ptype, payload=b""):
        self.seq += 1
        self.sock.sendto(HDR.pack(MAGIC, VER, ptype, self.seq) + payload, self.addr)

    def hello(self, password=""):
        self.send(PT_HELLO, HELLO.pack(self.name.encode()[:31], 0, 0, b"\0\0",
                                        password.encode()[:31]))

    def state(self, x, y, z, heading=0.0, in_vehicle=0, veh_key=0, health=200):
        self.send(PT_STATE, STATE.pack(
            self.slot if self.slot is not None else 0,
            x, y, z, heading, 0.0, 0.0, 0.0,
            health, 200, in_vehicle, veh_key, -1, 0x1234, 0, 0))

    def chat(self, text):
        self.send(PT_CHAT, CHAT.pack(self.slot if self.slot is not None else 0,
                                      text.encode()[:126]))

    def anim(self, state):
        self.send(PT_ANIM, ANIM.pack(self.slot if self.slot is not None else 0,
                                      state, b"\0\0"))

    def recv_all(self, seconds):
        """Collect packets for `seconds`; return list of (type, payload)."""
        out = []
        end = time.time() + seconds
        while time.time() < end:
            try:
                data, _ = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            if len(data) < HDR.size:
                continue
            magic, ver, ptype, _seq = HDR.unpack(data[:HDR.size])
            if magic != MAGIC or ver != VER:
                continue
            out.append((ptype, data[HDR.size:]))
        return out

    def recv_until(self, want, timeout=3.0):
        """Return payload of first packet of type `want`, or None on timeout."""
        end = time.time() + timeout
        while time.time() < end:
            try:
                data, _ = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            if len(data) < HDR.size:
                continue
            magic, ver, ptype, _seq = HDR.unpack(data[:HDR.size])
            if magic != MAGIC or ver != VER:
                continue
            if ptype == want:
                return data[HDR.size:]
        return None

    def wait_welcome(self, seconds=3.0):
        pl = self.recv_until(PT_WELCOME, seconds)
        if pl is not None and len(pl) >= WELCOME.size:
            slot, _sess, _hz, _cap, is_host, _r = WELCOME.unpack(pl[:WELCOME.size])
            self.slot, self.is_host = slot, bool(is_host)
            return True
        return False

    def snapshots(self, seconds=1.0):
        """Return {slot: PlayerState-dict} from the LATEST snapshot seen.

        Drains the socket buffer for the full window: the server relays at
        20 Hz, so the first datagram in the buffer is usually stale.
        Flushes buffered packets first, so a player who timed out is not
        reported from a snapshot that predates the timeout.
        """
        # Flush: read until the socket is momentarily empty.
        self.sock.settimeout(0.05)
        try:
            while True:
                self.sock.recvfrom(2048)
        except socket.timeout:
            pass
        self.sock.settimeout(0.5)
        latest = {}
        end = time.time() + seconds
        while time.time() < end:
            try:
                data, _ = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            if len(data) < HDR.size:
                continue
            magic, ver, ptype, _seq = HDR.unpack(data[:HDR.size])
            if magic != MAGIC or ver != VER or ptype != PT_SNAPSHOT:
                continue
            pl = data[HDR.size:]
            if len(pl) < 1:
                continue
            count = pl[0]
            off = 1
            snap = {}
            for _ in range(count):
                if off + STATE.size > len(pl):
                    break
                vals = STATE.unpack(pl[off:off + STATE.size])
                off += STATE.size
                snap[vals[0]] = {"x": vals[1], "y": vals[2], "z": vals[3]}
            latest = snap
        return latest

    def keepalive(self, seconds, state_fn):
        """Stay alive for `seconds`, sending state every second."""
        end = time.time() + seconds
        while time.time() < end:
            state_fn()
            time.sleep(1.0)

    def close(self):
        try:
            self.send(PT_LEAVE)
        except OSError:
            pass
        self.sock.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", default="./GodkingMPServer")
    ap.add_argument("--port", type=int, default=17777)
    args = ap.parse_args()

    srv = subprocess.Popen(
        [args.server, "--port", str(args.port), "--max-players", "4"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(0.5)
    if srv.poll() is not None:
        print("FAIL server exited early:\n", srv.stdout.read())
        return 1

    try:
        # --- 1. Join: first player is host -------------------------------
        a = Client("Legendary", args.port)
        a.hello()
        ok = a.wait_welcome()
        check("A joins, gets WELCOME", ok)
        check("A is host (slot 0)", a.slot == 0 and a.is_host is True,
              f"slot={a.slot} host={a.is_host}")

        b = Client("Hayden", args.port)
        b.hello()
        ok = b.wait_welcome()
        check("B joins, gets WELCOME", ok)
        check("B is not host (slot 1)", b.slot == 1 and b.is_host is False,
              f"slot={b.slot} host={b.is_host}")

        # --- v2: join notice ----------------------------------------------
        got = [pl for t, pl in a.recv_all(1.0)
               if t == PT_CHAT and b"joined" in pl]
        check("join broadcasts system CHAT to others", len(got) >= 1,
              f"chat={got}")

        # --- 2. State relay: A moves, B sees A; B moves, A sees B --------
        a.state(100.0, 200.0, 30.0)
        b.state(-50.0, -60.0, 30.0)
        time.sleep(0.3)
        a.state(101.0, 200.0, 30.0)
        b.state(-51.0, -60.0, 30.0)
        snap_b = b.snapshots(1.0)
        check("B sees A in SNAPSHOT", 0 in snap_b and abs(snap_b[0]["x"] - 101.0) < 1.0,
              f"snap={snap_b}")
        snap_a = a.snapshots(1.0)
        check("A sees B in SNAPSHOT", 1 in snap_a and abs(snap_a[1]["x"] + 51.0) < 1.0,
              f"snap={snap_a}")

        # --- v2: text chat relay ------------------------------------------
        a.chat("hello from A")
        got = [pl for t, pl in b.recv_all(1.0) if t == PT_CHAT]
        ok = (len(got) >= 1 and b"Legendary" in got[0]
              and b"hello from A" in got[0])
        check("CHAT relayed with sender name", ok, f"chat={got}")

        # --- v2: animation-state relay ------------------------------------
        a.anim(1)  # ANIM_MOVING
        got = [pl for t, pl in b.recv_all(1.0) if t == PT_ANIM]
        ok = (len(got) >= 1 and ANIM.unpack(got[0][:ANIM.size])[0] == 0
              and ANIM.unpack(got[0][:ANIM.size])[1] == 1)
        check("ANIM relayed to other clients", ok, f"anim={got}")

        # --- 3. Host-only setting: non-host request dropped ---------------
        # Keep B alive: B's next send is check 6, ~5 s of harness time
        # away — right at the server's 5 s timeout. A keepalive here (and
        # one per step of check 5's walk-back) keeps B's slot from timing
        # out mid-suite, which used to flake check 6.
        b.state(-51.0, -60.0, 30.0)
        b.send(PT_REQUEST, REQUEST.pack(SET_HOUR, 3))
        time.sleep(0.3)
        got = [t for t, _ in a.recv_all(0.8) if t == PT_SESSION]
        check("non-host REQUEST dropped (no SESSION)", len(got) == 0)

        # --- 4. Host request broadcast ------------------------------------
        a.send(PT_REQUEST, REQUEST.pack(SET_HOUR, 22))
        time.sleep(0.3)
        sess_a = [pl for t, pl in a.recv_all(0.8) if t == PT_SESSION]
        sess_b = [pl for t, pl in b.recv_all(0.8) if t == PT_SESSION]
        ok = (len(sess_a) >= 1 and len(sess_b) >= 1
              and SESSION.unpack(sess_a[0][:SESSION.size])[0] == SET_HOUR
              and SESSION.unpack(sess_a[0][:SESSION.size])[1] == 22)
        check("host REQUEST broadcast to all", ok)

        # --- 5. Declared teleport accepted --------------------------------
        a.send(PT_TELEPORT, TELEPORT.pack(5000.0, 5000.0, 30.0, 0, b"\0\0\0"))
        a.state(5000.0, 5000.0, 30.0)
        time.sleep(0.2)
        snap_b = b.snapshots(1.0)
        check("declared teleport accepted (A at 5000,5000)",
              0 in snap_b and abs(snap_b[0]["x"] - 5000.0) < 1.0, f"snap={snap_b}")
        # Walk A back near origin in small steps so later checks are sane.
        for i in range(1, 6):
            a.send(PT_TELEPORT, TELEPORT.pack(5000.0 - i * 1000.0, 5000.0, 30.0, 0, b"\0\0\0"))
            a.state(5000.0 - i * 1000.0, 5000.0, 30.0)
            b.state(-51.0, -60.0, 30.0)  # keep B alive (see check 3 note)
            time.sleep(0.15)

        # --- 6. Undeclared impossible jumps -> kick -----------------------
        # Each jump must land somewhere NEW: re-sending the same position
        # has zero speed and is not a violation. One fresh STATE first, so
        # the speed check's dt>2s "cannot judge" rule does not swallow
        # the first jump (B has been silent since the relay test).
        b.state(-51.0, -60.0, 30.0)
        time.sleep(0.05)
        for i in range(3):
            b.state(9000.0 + i * 9000.0, 9000.0, 30.0)
            time.sleep(0.12)
        kicked = any(t == PT_KICK for t, _ in b.recv_all(1.0))
        check("3 undeclared jumps -> KICK_SPEED", kicked)
        time.sleep(0.3)
        snap_a = a.snapshots(1.0)
        check("kicked player disappears from SNAPSHOT", 1 not in snap_a, f"snap={snap_a}")

        # --- 7. Ping/pong RTT ----------------------------------------------
        t0 = time.time()
        a.send(PT_PING, PING.pack(int(t0 * 1000)))
        got = [t for t, _ in a.recv_all(1.0) if t == PT_PONG]
        check("PING -> PONG", len(got) >= 1)

        # --- 8. Timeout: silent client disappears --------------------------
        d = Client("Ghost", args.port)
        d.hello()
        d.wait_welcome()
        d.state(10.0, 10.0, 30.0)
        time.sleep(0.3)
        snap_a = a.snapshots(1.0)
        check("silent client visible before timeout", d.slot in snap_a, f"snap={snap_a}")
        # Keep A alive while Ghost is silent (server timeout is 5 s).
        a.keepalive(6.0, lambda: a.state(0.0, 5000.0, 30.0))
        snap_a = a.snapshots(1.0)
        check("silent client gone after timeout", d.slot not in snap_a, f"snap={snap_a}")
        d.close()

        # --- v2: clean LEAVE broadcasts a system CHAT line ----------------
        e = Client("Leaver", args.port)
        e.hello()
        e.wait_welcome()
        e.state(20.0, 20.0, 30.0)
        time.sleep(0.3)
        snap_a = a.snapshots(1.0)
        check("leaver visible before LEAVE", e.slot in snap_a, f"snap={snap_a}")
        e.close()
        got = [pl for t, pl in a.recv_all(1.0)
               if t == PT_CHAT and b"left" in pl]
        check("LEAVE broadcasts system CHAT to others", len(got) >= 1,
              f"chat={got}")

        # --- 9. Session cap on a 2-player server ---------------------------
        srv2 = subprocess.Popen(
            [args.server, "--port", str(args.port + 1), "--max-players", "2"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        time.sleep(0.4)
        c1 = Client("One", args.port + 1)
        c2 = Client("Two", args.port + 1)
        c3 = Client("Three", args.port + 1)
        c1.hello(); c1.wait_welcome()
        c2.hello(); c2.wait_welcome()
        c3.hello()
        got_kick = [pl for t, pl in c3.recv_all(1.5) if t == PT_KICK]
        ok = len(got_kick) >= 1 and KICK.unpack(got_kick[0][:KICK.size])[0] == 3
        check("3rd player on cap-2 server gets KICK_SLOT_FULL", ok)
        c1.close(); c2.close(); c3.close()
        srv2.terminate()
        try:
            out2, _ = srv2.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            srv2.kill()
            out2, _ = srv2.communicate()
        print("--- cap-2 server log ---")
        print(out2 or "(empty)")

        # --- v2: session password on a passworded server -------------------
        srv3 = subprocess.Popen(
            [args.server, "--port", str(args.port + 2), "--max-players", "4",
             "--password", "godking"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        time.sleep(0.4)
        w = Client("Wrong", args.port + 2)
        w.hello(password="nope")
        got_kick = [pl for t, pl in w.recv_all(1.5) if t == PT_KICK]
        ok = (len(got_kick) >= 1
              and KICK.unpack(got_kick[0][:KICK.size])[0] == KICK_BAD_PASSWORD)
        check("wrong password gets KICK_BAD_PASSWORD", ok)
        w.close()
        r = Client("Right", args.port + 2)
        r.hello(password="godking")
        ok = r.wait_welcome()
        check("correct password joins", ok)
        r.close()
        srv3.terminate()
        try:
            out3, _ = srv3.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            srv3.kill()
            out3, _ = srv3.communicate()
        print("--- password server log ---")
        print(out3 or "(empty)")

        a.close(); b.close()
    finally:
        srv.terminate()
        try:
            out, _ = srv.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            srv.kill()
            out, _ = srv.communicate()
        print("--- server log (tail) ---")
        print("\n".join((out or "").splitlines()[-25:]))

    failed = [c for c in CHECKS if not c[1]]
    print(f"\n{len(CHECKS) - len(failed)}/{len(CHECKS)} checks passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
