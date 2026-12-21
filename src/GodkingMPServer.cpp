// GodkingMPServer.cpp — dedicated server for Godking 4-player GTA 6 PC
// multiplayer. Original code, no game dependency: it only moves PlayerState
// structs between clients over UDP and enforces session rules. Runs on any
// of Legendary's five PCs, even one not running the game.
//   Build (Linux):  g++ -std=c++17 -O2 -Wall -o GodkingMPServer GodkingMPServer.cpp
//   Build (Win):    see build-server.bat (cl /EHsc /O2 ... ws2_32.lib)
//   Run:            GodkingMPServer [--port 7777] [--max-players 4]
//                   [--host-name Legendary] [--bind 0.0.0.0]
//                   [--password <session-password>]
// Protocol v2 (Dec 9, 2026): session password, text chat + join/leave
// notices, animation-state relay. See PROTOCOL.md.
//
// Authority model: the server is authoritative for session membership,
// slot assignment, host identity, session settings, and movement sanity.
// It does NOT simulate the world — each client simulates its own game and
// the server relays snapshots. That is the correct scope for 4 players on
// LAN/Tailscale: a relay + referee, not a world server.
//
// Rules enforced here:
//  * session cap (default 4, protocol ceiling 8)
//  * protocol version check (mismatch -> KICK_PROTOCOL)
//  * session password (v2): --password set -> HELLO must carry it, else
//    KICK_BAD_PASSWORD; no password set -> anyone may join (v1 behaviour)
//  * host-only settings: only slot 0 may issue PT_REQUEST; others dropped
//  * movement sanity: per-client speed clamp (foot/vehicle/fly); a declared
//    PT_TELEPORT exempts the next check; 3 violations in 60 s -> KICK_SPEED
//  * timeout: no packet for 5 s -> slot freed (others just stop seeing them)
//  * chat relay (v2): client lines are prefixed with the sender's name and
//    sent to the others; join/leave notices are broadcast as system lines
//  * anim relay (v2): PT_ANIM events are forwarded to the other clients
//  * no client-trusted rewards/economy: there is no money path at all
//    (money spawning is not possible in the client either — no native).
//
// Logging: one line per event to stdout, prefixed with server time.
// No persistence in v1 (session log only); M3 adds bans + session records.
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #pragma comment(lib, "ws2_32.lib")
  typedef SOCKET sock_t;
  #define CLOSE_SOCK closesocket
  #define SOCK_ERR WSAGetLastError()
#else
  #include <arpa/inet.h>
  #include <errno.h>
  #include <fcntl.h>
  #include <netinet/in.h>
  #include <sys/select.h>
  #include <sys/socket.h>
  #include <sys/types.h>
  #include <unistd.h>
  typedef int sock_t;
  #define CLOSE_SOCK close
  #define SOCK_ERR errno
  #define INVALID_SOCKET (-1)
  #define SOCKET_ERROR (-1)
#endif

#include "GodkingMPShared.h"

using namespace gkmp;

namespace {

uint64_t NowMs() {
#ifdef _WIN32
    return static_cast<uint64_t>(GetTickCount64());
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ull + ts.tv_nsec / 1000000ull;
#endif
}

void Log(const char* fmt, ...) {
    char tbuf[32];
    std::time_t t = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    std::strftime(tbuf, sizeof(tbuf), "%H:%M:%S", &tmv);
    std::printf("[%s] ", tbuf);
    va_list ap; va_start(ap, fmt);
    std::vprintf(fmt, ap);
    va_end(ap);
    std::printf("\n");
    std::fflush(stdout);
}

struct Client {
    bool     active = false;
    sockaddr_in addr{};
    uint32_t sessionSeq = 0;      // last seq seen (dup suppression)
    uint64_t lastSeenMs = 0;
    uint64_t lastStateMs = 0;
    std::string name;
    uint8_t  attest = ATTEST_NONE;
    PlayerState last{};           // last accepted state
    bool     hasState = false;
    bool     teleportArmed = false; // next state may jump (declared TELEPORT)
    int      violations = 0;
    uint64_t violationWindowStartMs = 0;
    uint64_t rttMs = 0;
};

uint16_t g_port = kDefaultPort;
uint8_t  g_maxPlayers = kSessionCap;
std::string g_hostName;           // if set, that name becomes host (slot 0)
std::string g_bindAddr;           // if set, bind this IPv4 (default: all)
std::string g_password;           // v2: if set, HELLO must carry it
uint32_t g_sessionId = 0;
sock_t   g_sock = INVALID_SOCKET;
Client   g_clients[kMaxPlayers];
// Host identity: slot 0xFF = no host assigned yet. Default (no --host-name)
// the first joiner becomes host. With --host-name, only that player does;
// everyone else is told isHost=0 until the named host arrives.
uint8_t  g_hostSlot = 0xFF;
bool     g_hostAssigned = false;
// Current session settings (broadcast to joiners + on change).
uint32_t g_weatherHash = 0;
uint32_t g_hour = 12;
float    g_density = 1.0f;
float    g_timeScale = 1.0f;

int FindClient(const sockaddr_in& from) {
    for (int i = 0; i < g_maxPlayers; ++i)
        if (g_clients[i].active && g_clients[i].addr.sin_addr.s_addr == from.sin_addr.s_addr
            && g_clients[i].addr.sin_port == from.sin_port)
            return i;
    return -1;
}

int FreeSlot() {
    for (int i = 0; i < g_maxPlayers; ++i)
        if (!g_clients[i].active) return i;
    return -1;
}

void SendTo(const void* buf, size_t len, const sockaddr_in& to) {
    sendto(g_sock, reinterpret_cast<const char*>(buf), static_cast<int>(len), 0,
           reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}

size_t BuildHeader(uint8_t* out, uint8_t type, uint32_t seq) {
    Header h{};
    std::memcpy(h.magic, kMagic, 4);
    h.version = kProtoVer;
    h.type = type;
    h.seq = seq;
    std::memcpy(out, &h, sizeof(h));
    return sizeof(h);
}

void SendKick(int slot, uint8_t reason) {
    uint8_t buf[sizeof(Header) + sizeof(KickPayload)]{};
    size_t n = BuildHeader(buf, PT_KICK, 0);
    KickPayload kp{}; kp.reason = reason;
    std::memcpy(buf + n, &kp, sizeof(kp));
    SendTo(buf, n + sizeof(kp), g_clients[slot].addr);
}

void BroadcastSession(uint8_t setting, uint32_t valueBits, uint8_t hostSlot) {
    uint8_t buf[sizeof(Header) + sizeof(SessionPayload)]{};
    size_t n = BuildHeader(buf, PT_SESSION, 0);
    SessionPayload sp{}; sp.setting = setting; sp.valueBits = valueBits; sp.hostSlot = hostSlot;
    std::memcpy(buf + n, &sp, sizeof(sp));
    for (int i = 0; i < g_maxPlayers; ++i)
        if (g_clients[i].active) SendTo(buf, n + sizeof(sp), g_clients[i].addr);
}

// v2: text chat. slot 0xFF = server system line (join/leave notices).
// excludeSlot >= 0 skips that slot (e.g. the joiner already knows).
void BroadcastChat(uint8_t fromSlot, const char* text, int excludeSlot) {
    uint8_t buf[sizeof(Header) + sizeof(ChatPayload)]{};
    size_t n = BuildHeader(buf, PT_CHAT, 0);
    ChatPayload cp{}; cp.slot = fromSlot;
    size_t len = std::strlen(text);
    if (len > sizeof(cp.text) - 1) len = sizeof(cp.text) - 1;
    std::memcpy(cp.text, text, len);
    cp.text[len] = '\0';
    std::memcpy(buf + n, &cp, sizeof(cp));
    for (int i = 0; i < g_maxPlayers; ++i)
        if (g_clients[i].active && i != excludeSlot)
            SendTo(buf, n + sizeof(cp), g_clients[i].addr);
}

void DropClient(int slot, const char* why) {
    if (!g_clients[slot].active) return;
    Log("slot %d (%s) left: %s", slot, g_clients[slot].name.c_str(), why);
    std::string name = g_clients[slot].name;
    g_clients[slot] = Client{};
    // v2: tell the others (join/leave notices, like ViceOnline).
    {
        char line[128];
        std::snprintf(line, sizeof(line), "%s left (%s)", name.c_str(), why);
        BroadcastChat(0xFF, line, -1);
    }
    // If the host left, the lowest active slot becomes host and everyone
    // is told via a host-change broadcast (PT_SESSION, setting 0).
    if (g_hostAssigned && slot == g_hostSlot) {
        g_hostAssigned = false;
        g_hostSlot = 0xFF;
        for (int i = 0; i < g_maxPlayers; ++i) {
            if (g_clients[i].active) {
                g_hostSlot = static_cast<uint8_t>(i);
                g_hostAssigned = true;
                break;
            }
        }
        if (g_hostAssigned) BroadcastSession(0, 0, g_hostSlot);
    }
}

void HandleHello(const sockaddr_in& from, const uint8_t* payload, size_t len) {
    if (len < sizeof(HelloPayload)) { Log("short HELLO from %s", inet_ntoa(from.sin_addr)); return; }
    HelloPayload hp{};
    std::memcpy(&hp, payload, sizeof(hp));
    hp.name[kNameLen - 1] = '\0';
    hp.password[kPasswordLen - 1] = '\0';
    int existing = FindClient(from);
    if (existing >= 0) { Log("duplicate HELLO from slot %d (%s)", existing, hp.name); return; }
    // v2: session password. A server with no --password accepts anyone
    // (v1 behaviour); a passworded server rejects a wrong password with
    // KICK_BAD_PASSWORD before assigning a slot.
    if (!g_password.empty() && g_password != hp.password) {
        Log("rejecting %s: wrong session password", hp.name);
        uint8_t buf[sizeof(Header) + sizeof(KickPayload)]{};
        size_t n = BuildHeader(buf, PT_KICK, 0);
        KickPayload kp{}; kp.reason = KICK_BAD_PASSWORD;
        std::memcpy(buf + n, &kp, sizeof(kp));
        SendTo(buf, n + sizeof(kp), from);
        return;
    }
    int slot = FreeSlot();
    if (slot < 0) {
        Log("session full; rejecting %s", hp.name);
        uint8_t buf[sizeof(Header) + sizeof(KickPayload)]{};
        size_t n = BuildHeader(buf, PT_KICK, 0);
        KickPayload kp{}; kp.reason = KICK_SLOT_FULL;
        std::memcpy(buf + n, &kp, sizeof(kp));
        SendTo(buf, n + sizeof(kp), from);
        return;
    }
    Client& c = g_clients[slot];
    c.active = true;
    c.addr = from;
    c.lastSeenMs = NowMs();
    c.name = hp.name[0] ? hp.name : "player";
    c.attest = hp.attest;
    // Host: first joiner, unless --host-name names someone else.
    if (!g_hostAssigned) {
        if (g_hostName.empty() || g_hostName == c.name) {
            g_hostSlot = static_cast<uint8_t>(slot);
            g_hostAssigned = true;
            if (slot != 0) {
                // A later joiner became host (named host arrived after
                // others). Tell everyone the host changed (setting 0).
                BroadcastSession(0, 0, g_hostSlot);
            }
        }
    }
    Log("slot %d joined: %s (attest=%u, host=%s)", slot, c.name.c_str(), c.attest,
        (g_hostAssigned && slot == g_hostSlot) ? "yes" : "no");
    if (c.attest == ATTEST_NONE)
        Log("  note: %s has no final-mission attestation (gate unenforced in M1)", c.name.c_str());
    // v2: join notice to the others (not the joiner — they know).
    {
        char line[128];
        std::snprintf(line, sizeof(line), "%s joined the session", c.name.c_str());
        BroadcastChat(0xFF, line, slot);
    }

    uint8_t buf[kMaxPacket]{};
    size_t n = BuildHeader(buf, PT_WELCOME, 0);
    WelcomePayload wp{};
    wp.slot = static_cast<uint8_t>(slot);
    wp.sessionId = g_sessionId;
    wp.tickHz = kTickHz;
    wp.maxPlayers = g_maxPlayers;
    wp.isHost = (g_hostAssigned && slot == g_hostSlot) ? 1 : 0;
    std::memcpy(buf + n, &wp, sizeof(wp));
    n += sizeof(wp);
    // Append current session settings as (id, value) pairs, terminated by 0.
    auto putSetting = [&](uint8_t id, uint32_t v) {
        if (n + 5 > sizeof(buf)) return;
        buf[n++] = id;
        std::memcpy(buf + n, &v, 4); n += 4;
    };
    if (g_weatherHash) putSetting(SET_WEATHER, g_weatherHash);
    putSetting(SET_HOUR, g_hour);
    { uint32_t b; std::memcpy(&b, &g_density, 4); putSetting(SET_DENSITY, b); }
    { uint32_t b; std::memcpy(&b, &g_timeScale, 4); putSetting(SET_TIMESCALE, b); }
    buf[n++] = 0;
    SendTo(buf, n, from);
}

bool SpeedOk(Client& c, const PlayerState& s) {
    if (!c.hasState) return true;
    if (c.teleportArmed) { c.teleportArmed = false; return true; } // declared jump
    double dt = (NowMs() - c.lastStateMs) / 1000.0;
    if (dt <= 0.0 || dt > 2.0) return true; // clock gap: can't judge, don't punish
    double dx = s.x - c.last.x, dy = s.y - c.last.y, dz = s.z - c.last.z;
    double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    double speed = dist / dt;
    float cap = s.inVehicle ? kMaxVehSpeedMps : kMaxFootSpeedMps;
    // Fly mode moves fast on foot; the client flags it via vz use — we
    // approximate: allow the fly cap when the move is mostly vertical or
    // the client is airborne (z change dominates). Private session: generous.
    if (!s.inVehicle && std::fabs(dz) > dist * 0.7) cap = kMaxFlySpeedMps;
    if (speed > cap) {
        uint64_t now = NowMs();
        if (now - c.violationWindowStartMs > kViolationWindowMs) {
            c.violationWindowStartMs = now; c.violations = 0;
        }
        c.violations++;
        Log("  speed violation: %.1f m/s (cap %.0f) count=%d", speed, cap, c.violations);
        return c.violations < kMaxViolations;
    }
    return true;
}

void HandleState(int slot, const uint8_t* payload, size_t len) {
    if (len < sizeof(PlayerState)) return;
    Client& c = g_clients[slot];
    PlayerState s{};
    std::memcpy(&s, payload, sizeof(s));
    if (s.slot != slot) { Log("slot %d sent STATE for slot %d; ignored", slot, s.slot); return; }
    if (s.health < 0 || s.health > 1000 || s.maxHealth < 1 || s.maxHealth > 1000) return;
    if (!SpeedOk(c, s)) {
        Log("kicking slot %d (%s): repeated impossible movement", slot, c.name.c_str());
        SendKick(slot, KICK_SPEED);
        DropClient(slot, "speed violations");
        return;
    }
    c.last = s;
    c.hasState = true;
    c.lastStateMs = NowMs();
}

void HandleTeleport(int slot, const uint8_t* /*payload*/, size_t len) {
    if (len < sizeof(TeleportPayload)) return;
    g_clients[slot].teleportArmed = true; // next STATE may jump anywhere
    Log("slot %d (%s) declared teleport", slot, g_clients[slot].name.c_str());
}

void HandleRequest(int slot, const uint8_t* payload, size_t len) {
    if (len < sizeof(RequestPayload)) return;
    if (slot != g_hostSlot) {
        Log("slot %d (%s) tried host-only setting; dropped (host is slot %d)",
            slot, g_clients[slot].name.c_str(), g_hostSlot);
        return;
    }
    RequestPayload rp{};
    std::memcpy(&rp, payload, sizeof(rp));
    switch (rp.setting) {
        case SET_WEATHER:   g_weatherHash = rp.valueBits; break;
        case SET_HOUR:      g_hour = rp.valueBits % 24; break;
        case SET_DENSITY:   std::memcpy(&g_density, &rp.valueBits, 4); break;
        case SET_TIMESCALE: std::memcpy(&g_timeScale, &rp.valueBits, 4); break;
        default: Log("host sent unknown setting %u", rp.setting); return;
    }
    Log("host set %u = %u", rp.setting, rp.valueBits);
    BroadcastSession(rp.setting, rp.valueBits, static_cast<uint8_t>(slot));
}

void HandlePing(int slot, const uint8_t* payload, size_t len) {
    if (len < sizeof(PingPayload)) return;
    uint8_t buf[sizeof(Header) + sizeof(PingPayload)]{};
    size_t n = BuildHeader(buf, PT_PONG, 0);
    std::memcpy(buf + n, payload, sizeof(PingPayload));
    SendTo(buf, n + sizeof(PingPayload), g_clients[slot].addr);
}

// v2: text chat. The sender shows its own line locally; the server relays
// it to everyone else, prefixed with the sender's display name.
void HandleChat(int slot, const uint8_t* payload, size_t len) {
    if (len < sizeof(ChatPayload)) return;
    ChatPayload cp{};
    std::memcpy(&cp, payload, sizeof(cp));
    cp.text[sizeof(cp.text) - 1] = '\0';
    if (cp.text[0] == '\0') return;
    // Prefix the sender's name; truncate the message to fit the line.
    char line[128];
    std::string name = g_clients[slot].name;
    size_t room = sizeof(line) - 1 - name.size() - 2; // "Name: " + NUL
    std::snprintf(line, sizeof(line), "%s: %.*s", name.c_str(),
                  static_cast<int>(room), cp.text);
    Log("chat slot %d: %s", slot, line);
    BroadcastChat(static_cast<uint8_t>(slot), line, slot);
}

// v2: animation-state event. Relayed immediately to all other clients;
// the receiving client applies ragdoll/dead and records the rest.
void HandleAnim(int slot, const uint8_t* payload, size_t len) {
    if (len < sizeof(AnimPayload)) return;
    AnimPayload ap{};
    std::memcpy(&ap, payload, sizeof(ap));
    if (ap.state > ANIM_DEAD) return;
    uint8_t buf[sizeof(Header) + sizeof(AnimPayload)]{};
    size_t n = BuildHeader(buf, PT_ANIM, 0);
    AnimPayload out{}; out.slot = static_cast<uint8_t>(slot); out.state = ap.state;
    std::memcpy(buf + n, &out, sizeof(out));
    for (int i = 0; i < g_maxPlayers; ++i)
        if (g_clients[i].active && i != slot)
            SendTo(buf, n + sizeof(out), g_clients[i].addr);
}

void TickRelay() {
    // One SNAPSHOT per client per tick: every OTHER player's last state.
    for (int i = 0; i < g_maxPlayers; ++i) {
        if (!g_clients[i].active) continue;
        uint8_t buf[kMaxPacket]{};
        size_t n = BuildHeader(buf, PT_SNAPSHOT, 0);
        uint8_t count = 0;
        size_t countPos = n++;
        for (int j = 0; j < g_maxPlayers; ++j) {
            if (j == i || !g_clients[j].active || !g_clients[j].hasState) continue;
            if (n + sizeof(PlayerState) > sizeof(buf)) break;
            std::memcpy(buf + n, &g_clients[j].last, sizeof(PlayerState));
            n += sizeof(PlayerState);
            ++count;
        }
        buf[countPos] = count;
        if (count) SendTo(buf, n, g_clients[i].addr);
    }
}

void CheckTimeouts() {
    uint64_t now = NowMs();
    for (int i = 0; i < g_maxPlayers; ++i)
        if (g_clients[i].active && now - g_clients[i].lastSeenMs > kTimeoutMs)
            DropClient(i, "timeout");
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto val = [&](const char* key) -> const char* {
            return (a == key && i + 1 < argc) ? argv[++i] : nullptr;
        };
        if (const char* v = val("--port")) g_port = static_cast<uint16_t>(std::atoi(v));
        else if (const char* v = val("--max-players")) {
            int m = std::atoi(v);
            if (m >= 2 && m <= kMaxPlayers) g_maxPlayers = static_cast<uint8_t>(m);
        }
        else if (const char* v = val("--host-name")) g_hostName = v;
        else if (const char* v = val("--bind")) g_bindAddr = v;
        else if (const char* v = val("--password")) g_password = v;
        else if (a == "--help" || a == "-h") {
            std::printf("GodkingMPServer v2 — GTA 6 PC private multiplayer relay\n"
                        "  --port N         UDP port (default 7777)\n"
                        "  --max-players N  session cap 2..8 (default 4)\n"
                        "  --host-name NAME that player becomes host (default: first joiner)\n"
                        "  --password PW    session password (clients set password= in\n"
                        "                     GodkingMP.cfg; wrong password is rejected)\n"
                        "  --bind IP        bind this IPv4 (default: all interfaces)\n");
            return 0;
        }
    }
#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { std::fprintf(stderr, "WSAStartup failed\n"); return 1; }
#endif
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock == INVALID_SOCKET) { std::fprintf(stderr, "socket failed: %d\n", SOCK_ERR); return 1; }
    sockaddr_in bindAddr{};
    bindAddr.sin_family = AF_INET;
    bindAddr.sin_addr.s_addr = g_bindAddr.empty()
        ? htonl(INADDR_ANY)
        : inet_addr(g_bindAddr.c_str());
    bindAddr.sin_port = htons(g_port);
    if (bind(g_sock, reinterpret_cast<sockaddr*>(&bindAddr), sizeof(bindAddr)) == SOCKET_ERROR) {
        std::fprintf(stderr, "bind port %u failed: %d\n", g_port, SOCK_ERR);
        return 1;
    }
    std::srand(static_cast<unsigned>(std::time(nullptr)) ^ 0x474B4D50u);
    g_sessionId = (static_cast<uint32_t>(std::rand()) << 16) ^ static_cast<uint32_t>(std::rand());
    Log("GodkingMPServer v2 up: port %u, cap %u players, session %08X%s", g_port, g_maxPlayers, g_sessionId,
        g_password.empty() ? ", no password" : ", password set");
    Log("clients connect to <this PC's Tailscale IP>:%u (UDP)", g_port);

    uint64_t lastTick = NowMs();
    uint64_t lastTimeoutCheck = NowMs();
    for (;;) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(g_sock, &rfds);
        timeval tv{0, 5000}; // 5 ms poll
        int r = select(static_cast<int>(g_sock) + 1, &rfds, nullptr, nullptr, &tv);
        if (r > 0 && FD_ISSET(g_sock, &rfds)) {
            uint8_t buf[kMaxPacket];
            sockaddr_in from{};
            socklen_t fromLen = sizeof(from);
            int n = recvfrom(g_sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                             reinterpret_cast<sockaddr*>(&from), &fromLen);
            if (n >= static_cast<int>(sizeof(Header))) {
                Header h{};
                std::memcpy(&h, buf, sizeof(h));
                if (std::memcmp(h.magic, kMagic, 4) != 0 || h.version != kProtoVer) {
                    Log("bad packet from %s (magic/version)", inet_ntoa(from.sin_addr));
                    continue;
                }
                const uint8_t* payload = buf + sizeof(Header);
                size_t plen = static_cast<size_t>(n) - sizeof(Header);
                if (h.type == PT_HELLO) { HandleHello(from, payload, plen); continue; }
                int slot = FindClient(from);
                if (slot < 0) { Log("packet from unknown client %s", inet_ntoa(from.sin_addr)); continue; }
                g_clients[slot].lastSeenMs = NowMs();
                switch (h.type) {
                    case PT_STATE:    HandleState(slot, payload, plen); break;
                    case PT_TELEPORT: HandleTeleport(slot, payload, plen); break;
                    case PT_REQUEST:  HandleRequest(slot, payload, plen); break;
                    case PT_PING:     HandlePing(slot, payload, plen); break;
                    case PT_CHAT:     HandleChat(slot, payload, plen); break;
                    case PT_ANIM:     HandleAnim(slot, payload, plen); break;
                    case PT_LEAVE:    DropClient(slot, "left"); break;
                    default: Log("slot %d sent unknown type %u", slot, h.type); break;
                }
            }
        }
        uint64_t now = NowMs();
        if (now - lastTick >= 1000 / kTickHz) { TickRelay(); lastTick = now; }
        if (now - lastTimeoutCheck >= 1000) { CheckTimeouts(); lastTimeoutCheck = now; }
    }
    return 0;
}
