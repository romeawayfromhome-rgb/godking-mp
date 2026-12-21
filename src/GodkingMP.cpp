// GodkingMP.asi — Godking 4-player private multiplayer client plugin.
// ViceHook plugin (.asi) for the GTA 6 PC port, build 1.0.2.1.
// Original code. No Rockstar assets, no game files, no leaked code.
// Story mode, offline/private only: connects to a GodkingMPServer over
// UDP (LAN or Tailscale), never to any Rockstar service.
//
// HOW IT WORKS
//  * A WinSock UDP thread (NOT the script fiber) owns the socket: it sends
//    my snapshot at ~20 Hz and receives snapshots of the other players.
//  * The script fiber (the only place natives may be called) reads my ped
//    each tick and publishes a snapshot; it applies remote players by moving
//    "puppet" peds spawned with ViceHook spawnPed/spawnVehicle.
//  * Remote players are puppets: ordinary peds the game did not create for
//    a mission. The game can kill/fight them, so puppets are invincible and
//    non-ragdoll; PvP damage sync is M2, not v1.
//  * Menu integration: this plugin owns a named shared-memory block
//    (GodkingMP_Session_v1, see GodkingMPShared.h) that GodkingTrainer.asi
//    reads once per tick. The trainer gates its HOST-only hotkeys from it
//    and routes host-only requests + teleport declares through it.
//    ViceMenu.asi is a prebuilt binary with no menu API — its F4 menu
//    CANNOT be extended by us; MP controls live in the trainer overlay
//    and on Numpad8/Numpad9 until a dedicated MP menu is built (M2).
//
// HOTKEYS (chosen to not collide: F2/F3/F5/F7/F8/F9/F10/F11/F12, F4, F6,
// Insert, Numpad0-5, Numpad7 are taken by trainer / ViceMenu / ExplosiveBalls;
// Numpad6 is the trainer's vehicle-spawn cycle, Numpad9 the trainer's spawn)
//   Numpad8  connect / disconnect from the server in GodkingMP.cfg
//   Numpad9  toggle the detailed MP status line (NOTE: the trainer also
//            uses Numpad9 to spawn the picked vehicle — a v1 collision
//            both handlers fire; harmless but known, see MP-README)
//   Numpad*  quick chat: "On my way!"
//   Numpad/  quick chat: "Follow me"
//   Numpad-  quick chat: "Need backup"
//   Numpad+  quick chat: "LOL"
//   Numpad.  manual resync: snap all puppets to their latest snapshots
//
// CONFIG — GodkingMP.cfg next to the .asi (plain text, one per line):
//   server=<host-tailscale-ip>
//   port=7777
//   name=Legendary
//   password=            (v2: session password; must match the server's
//                         --password, if the server sets one)
// Defaults if the file is missing: server=127.0.0.1, port=7777,
// name=Player, no password. A missing/wrong server just means connect
// fails with a notification — nothing is applied to the game.
//
// STATUS: v0.2 (Dec 9, 2026). Session password, text chat (quick chat),
// animation-state events, driver-owns-vehicle with real seat discovery,
// divergence snap + dead reckoning. In-game behaviour (puppet spawn,
// coord application, fiber tick rate under MP load) is UNVERIFIED until
// a live 2-player test. See IMPLEMENTATION_PLAN.md milestones. Known open
// questions are marked TODO(VERIFY) / TODO(OPEN) below.
//
// Native evidence: every native id used is from the ViceHook NativeDB
// (build 1.0.2.1, 6,829 natives); see implementable-now.md and
// hidden_files/native_evidence.txt. Wrappers already proven by
// GodkingTrainer.cpp are called through the natives.h namespaces;
// natives the trainer does not use are called via vh::invoke with the
// raw id from the DB (same pattern the SDK documents).

// NOTE: winsock2.h MUST come before windows.h (pulled in by natives.h /
// main.h): windows.h drags in the old winsock.h v1, which collides with
// ws2tcpip.h. WIN32_LEAN_AND_MEAN is the second half of the same fix.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

#include "GodkingMPShared.h"
#include "natives.h"  // includes main.h, types.h, nativecaller.h

#pragma comment(lib, "ws2_32.lib")

using namespace gkmp;
using Clock = std::chrono::steady_clock;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
static uint32_t joaat(const char* s) {
    uint32_t h = 0;
    while (*s) {
        h += (uint8_t)*s++;
        h += (h << 10);
        h ^= (h >> 6);
    }
    h += (h << 3);
    h ^= (h >> 11);
    h += (h << 15);
    return h;
}

// TODO(ASSUMED): GTA V weather names. Same assumption as GodkingTrainer.
static const char* kWeathers[] = {
    "EXTRASUNNY", "CLEAR", "CLOUDS", "OVERCAST",
    "RAIN", "CLEARING", "THUNDER", "FOGGY",
};

// Natives the trainer does not use, called by raw id (DB evidence in
// implementable-now.md / native_evidence.txt). All corroborated unless noted.
static void setEntityHeading(Entity e, float h) {
    vh::invoke<void>(0xBA3B9AE430D463F9, e, h);               // ENTITY::SET_ENTITY_HEADING
}
static void setEntityVelocity(Entity e, Vector3 v) {
    vh::invoke<void>(0x91692E90E3664484, e, v);               // ENTITY::SET_ENTITY_VELOCITY
}
static int getEntityHealth(Entity e) {
    return vh::invoke<int>(0x158C3F087DC97878, e);            // ENTITY::GET_ENTITY_HEALTH, verified-high
}
static bool isEntityDead(Entity e) {
    return vh::invoke<bool>(0x18AFB44582A4E077, e);           // ENTITY::IS_ENTITY_DEAD
}
static void setEntityVisible(Entity e, bool v) {
    vh::invoke<void>(0x37B27ED0E86B4B03, e, v);               // ENTITY::SET_ENTITY_VISIBLE
}
static void setEntityNoLongerNeeded(Entity e) {
    vh::invoke<void>(0xE9D4698BB68E2D07, e);                  // ENTITY::SET_ENTITY_AS_NO_LONGER_NEEDED
}
static void setPedCanRagdoll(Entity e, bool v) {
    vh::invoke<void>(0xA95AB1D54ED7C88F, e, v);               // PED::SET_PED_CAN_RAGDOLL
}
static void warpPedIntoVehicle(Entity ped, Entity veh, int seat) {
    vh::invoke<void>(0xEE3A097B6582F6EB, ped, veh, seat);     // TASK::TASK_WARP_PED_INTO_VEHICLE
}
static float getEntitySpeed(Entity e) {
    return vh::invoke<float>(0x5ACC207E04945AEF, e);          // ENTITY::GET_ENTITY_SPEED
}
// v2 natives (DB evidence in implementable-now.md / natives-1794606036.json).
static int getSeatPedIsUsing(Entity ped) {
    // PED::GET_SEAT_PED_IS_USING — corroborated. -1 = driver, 0+ passenger.
    // TODO(VERIFY): confirm the -1-driver convention in-game (M1 test:
    // a passenger must report 0, not -1).
    return vh::invoke<int>(0xDDD5FF1AB18934A8, ped);
}
static bool isPedRagdoll(Entity e) {
    return vh::invoke<bool>(0xA7E3A4AAB81B1688, e);           // PED::IS_PED_RAGDOLL
}
static bool isPedShooting(Entity e) {
    return vh::invoke<bool>(0x32F80E5ECB9E97D7, e);           // PED::IS_PED_SHOOTING
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
static std::string g_serverIp = "127.0.0.1";
static uint16_t    g_serverPort = kDefaultPort;
static std::string g_playerName = "Player";
static std::string g_password; // v2: session password (empty = none)

static void loadConfig() {
    // GodkingMP.cfg sits next to this .asi. Plain text, key=value lines.
    char path[MAX_PATH]{};
    HMODULE mod{};
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&loadConfig), &mod);
    GetModuleFileNameA(mod, path, sizeof(path));
    std::string cfg = path;
    size_t slash = cfg.find_last_of("\\/");
    cfg = (slash == std::string::npos) ? "GodkingMP.cfg" : cfg.substr(0, slash + 1) + "GodkingMP.cfg";
    FILE* f = nullptr;
    if (fopen_s(&f, cfg.c_str(), "r") != 0 || !f) return;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        char k[64]{}, v[192]{};
        if (std::sscanf(line, " %63[^= \t\r\n]=%191[^\r\n]", k, v) == 2) {
            if (std::strcmp(k, "server") == 0) g_serverIp = v;
            else if (std::strcmp(k, "port") == 0) g_serverPort = static_cast<uint16_t>(std::atoi(v));
            else if (std::strcmp(k, "name") == 0) g_playerName = v;
            else if (std::strcmp(k, "password") == 0) g_password = v;
        }
    }
    std::fclose(f);
}

// ---------------------------------------------------------------------------
// Shared state between the net thread and the script fiber.
// ---------------------------------------------------------------------------
struct RemoteSlot {
    bool        present = false;      // we have a live snapshot for this slot
    PlayerState latest{};             // newest snapshot
    PlayerState prev{};               // previous snapshot (for interpolation)
    Clock::time_point latestAt{};
    Clock::time_point prevAt{};
    Ped         puppet{};             // spawned ped, or invalid
    Vehicle     puppetVeh{};          // spawned vehicle the puppet is in
    uint64_t    puppetVehKey = 0;     // model key of puppetVeh
    bool        sharedVeh = false;    // puppetVeh belongs to another slot's
                                      // driver (v2 passenger rule) — do not
                                      // hide/move it, only ride in it
    int         appliedSeat = -2;     // seat the puppet was last warped to
                                      // (-2 = none/unknown; re-warp on change)
    int         spawnTries = 0;
    Clock::time_point nextSpawnTry{};
    bool        deadApplied = false;
    Vector3     appliedPos{};         // last position we applied (resync check)
    bool        haveAppliedPos = false;
    uint8_t     animState = ANIM_IDLE; // last PT_ANIM state (v2)
    Clock::time_point animAt{};
    bool        ragdollApplied = false; // puppet is currently ragdolling
};

static std::mutex     g_stateMutex;
static PlayerState    g_outbound{};   // fiber writes, net thread sends
static bool           g_haveOutbound = false;
static RemoteSlot     g_remote[kMaxPlayers];
static std::atomic<bool> g_sessionEnded{false}; // net thread: session over, fiber cleans puppets
static std::atomic<bool> g_connected{false};
static std::atomic<bool> g_isHost{false};
static std::atomic<int>  g_mySlot{-1};
static std::atomic<int>  g_playerCount{0};
static std::atomic<uint32_t> g_pingMs{0};
static std::atomic<bool> g_showDetail{false};
static std::atomic<bool> g_wantConnect{false}; // Numpad8 toggles this
static std::atomic<bool> g_stopNet{false};
static std::thread       g_netThread;
static std::atomic<uint32_t> g_sessionId{0}; // from WELCOME (v2: share to invite)
// v2: pending outbound events, set by the fiber / hotkeys, sent by net thread.
static std::atomic<uint8_t> g_pendingAnim{ANIM_IDLE};
static std::atomic<bool> g_animDirty{false};
static std::mutex g_chatSendMutex;
static std::string g_pendingChat; // non-empty = send this line once
static std::atomic<bool> g_wantResync{false}; // Numpad. : snap puppets to latest

// Log lines from the net thread go through this queue: logLine is only
// called from the script fiber (ViceHook documents showNotification as
// any-thread, but makes no such promise for logLine).
static std::mutex g_logMutex;
static std::queue<std::string> g_pendingLogs;
static void netLog(const char* msg) {
    std::lock_guard<std::mutex> lk(g_logMutex);
    if (g_pendingLogs.size() < 32) g_pendingLogs.emplace(msg);
}
static void drainPendingLogs() {
    std::lock_guard<std::mutex> lk(g_logMutex);
    while (!g_pendingLogs.empty()) {
        logLine(g_pendingLogs.front().c_str());
        g_pendingLogs.pop();
    }
}

// v2: chat lines shown in the overlay (last 3, ~8 s each). The net thread
// appends on receipt; the fiber draws them in drawStatus().
struct ChatLine { std::string text; Clock::time_point at; };
static std::mutex g_chatMutex;
static ChatLine g_chatLines[3];
static int g_chatNext = 0;
static void addChatLine(const std::string& text) {
    std::lock_guard<std::mutex> lk(g_chatMutex);
    g_chatLines[g_chatNext] = ChatLine{text, Clock::now()};
    g_chatNext = (g_chatNext + 1) % 3;
}

// Session settings as last broadcast by the server; the fiber applies
// them in-game when they change (trainer does NOT apply them in-session).
static std::mutex  g_settingsMutex;
static uint32_t    g_appliedWeather = 0;
static uint32_t    g_appliedHour = 0xFFFFFFFFu;
static float       g_appliedDensity = -1.0f;
static float       g_appliedTimeScale = -1.0f;
static uint32_t    g_wantWeather = 0;
static uint32_t    g_wantHour = 12;
static float       g_wantDensity = 1.0f;
static float       g_wantTimeScale = 1.0f;

// Shared-memory block for GodkingTrainer.asi (same process, file mapping).
static HANDLE g_mapHandle = nullptr;
static SessionBlock* g_block = nullptr;

static void publishSessionBlock() {
    if (!g_block) return;
    g_block->connected = g_connected.load() ? 1u : 0u;
    g_block->slot = static_cast<uint32_t>(g_mySlot.load());
    g_block->isHost = g_isHost.load() ? 1u : 0u;
    g_block->playerCount = static_cast<uint32_t>(g_playerCount.load());
    g_block->pingMs = g_pingMs.load();
    g_block->serverIp = inet_addr(g_serverIp.c_str());
    g_block->serverPort = g_serverPort;
    g_block->weatherHash = g_wantWeather;
    g_block->hour = g_wantHour;
    g_block->density = g_wantDensity;
    g_block->timeScale = g_wantTimeScale;
    // hostName is filled by the net thread from WELCOME/SESSION when known.
}

// ---------------------------------------------------------------------------
// Net thread: owns the UDP socket. Never calls natives.
// ---------------------------------------------------------------------------
static uint32_t g_seq = 0;

static void sendPacket(SOCKET s, const sockaddr_in& to, uint8_t type,
                       const void* payload, size_t payloadLen) {
    uint8_t buf[kMaxPacket]{};
    Header h{};
    std::memcpy(h.magic, kMagic, 4);
    h.version = kProtoVer;
    h.type = type;
    h.seq = ++g_seq;
    std::memcpy(buf, &h, sizeof(h));
    if (payloadLen) std::memcpy(buf + sizeof(h), payload, payloadLen);
    sendto(s, reinterpret_cast<const char*>(buf), static_cast<int>(sizeof(h) + payloadLen),
           0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}

static void netMain() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        netLog("GodkingMP: WSAStartup failed");
        return;
    }
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        netLog("GodkingMP: socket failed");
        WSACleanup();
        return;
    }
    // 50 ms recv timeout so the loop can check g_stopNet / send ticks.
    DWORD tv = 50;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

    sockaddr_in srv{};
    srv.sin_family = AF_INET;
    srv.sin_port = htons(g_serverPort);
    inet_pton(AF_INET, g_serverIp.c_str(), &srv.sin_addr);

    bool welcomed = false;
    uint8_t mySlot = 0;
    auto lastHello = Clock::now() - std::chrono::seconds(10);
    auto lastState = Clock::now();
    auto lastPing = Clock::now();
    uint32_t lastReqAck = 0;
    uint32_t lastTeleportAck = 0;
    char logbuf[256];

    while (!g_stopNet.load()) {
        if (!g_wantConnect.load()) {
            if (welcomed) {
                // Clean disconnect.
                sendPacket(s, srv, PT_LEAVE, nullptr, 0);
                welcomed = false;
                g_connected.store(false);
                g_mySlot.store(-1);
                {
                    // Fiber owns puppet handles: only clear presence here;
                    // the fiber hides/removes the puppets on its next tick.
                    std::lock_guard<std::mutex> lk(g_stateMutex);
                    for (auto& r : g_remote) r.present = false;
                    g_sessionEnded.store(true);
                }
                publishSessionBlock();
                showNotification("GodkingMP: disconnected");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        auto now = Clock::now();
        if (!welcomed && now - lastHello >= std::chrono::seconds(2)) {
            HelloPayload hp{};
            std::strncpy(hp.name, g_playerName.c_str(), kNameLen - 1);
            hp.attest = ATTEST_NONE; // M1: gate unenforced, see PROTOCOL.md
            hp.wantsHost = 0;
            std::strncpy(hp.password, g_password.c_str(), kPasswordLen - 1);
            sendPacket(s, srv, PT_HELLO, &hp, sizeof(hp));
            lastHello = now;
        }

        // v2: pending animation-state event (fiber sets it on change only).
        if (welcomed && g_animDirty.load()) {
            AnimPayload ap{};
            ap.slot = mySlot;
            ap.state = g_pendingAnim.load();
            sendPacket(s, srv, PT_ANIM, &ap, sizeof(ap));
            g_animDirty.store(false);
        }

        // v2: pending quick-chat line (hotkey sets it).
        {
            std::string line;
            {
                std::lock_guard<std::mutex> lk(g_chatSendMutex);
                line = g_pendingChat;
                g_pendingChat.clear();
            }
            if (welcomed && !line.empty()) {
                ChatPayload cp{};
                cp.slot = mySlot;
                std::strncpy(cp.text, line.c_str(), sizeof(cp.text) - 1);
                sendPacket(s, srv, PT_CHAT, &cp, sizeof(cp));
            }
        }

        // Trainer requests (host-only settings + teleport declares) are
        // picked up from the shared block and sent as REQUEST / TELEPORT.
        if (welcomed && g_block) {
            uint32_t reqSeq = g_block->requestSeq;
            if (reqSeq != 0 && reqSeq != lastReqAck) {
                RequestPayload rp{};
                rp.setting = g_block->requestSetting;
                rp.valueBits = g_block->requestValueBits;
                sendPacket(s, srv, PT_REQUEST, &rp, sizeof(rp));
                lastReqAck = reqSeq;
                g_block->requestAck = reqSeq;
            }
            uint32_t tpSeq = g_block->teleportSeq;
            if (tpSeq != 0 && tpSeq != lastTeleportAck) {
                TeleportPayload tp{};
                tp.x = g_block->tx; tp.y = g_block->ty; tp.z = g_block->tz;
                tp.reason = 0;
                sendPacket(s, srv, PT_TELEPORT, &tp, sizeof(tp));
                lastTeleportAck = tpSeq;
                g_block->teleportAck = tpSeq;
            }
        }

        // Outbound state at ~20 Hz from the latest fiber snapshot.
        if (welcomed && now - lastState >= std::chrono::milliseconds(50)) {
            std::lock_guard<std::mutex> lk(g_stateMutex);
            if (g_haveOutbound) {
                g_outbound.slot = mySlot;
                sendPacket(s, srv, PT_STATE, &g_outbound, sizeof(g_outbound));
            }
            lastState = now;
        }
        if (welcomed && now - lastPing >= std::chrono::seconds(2)) {
            PingPayload pp{};
            pp.clientMs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    now.time_since_epoch()).count());
            sendPacket(s, srv, PT_PING, &pp, sizeof(pp));
            lastPing = now;
        }

        // Inbound.
        uint8_t buf[kMaxPacket];
        sockaddr_in from{};
        int fromLen = sizeof(from);
        int n = recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                         reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n < static_cast<int>(sizeof(Header))) continue;
        Header h{};
        std::memcpy(&h, buf, sizeof(h));
        if (std::memcmp(h.magic, kMagic, 4) != 0 || h.version != kProtoVer) continue;
        const uint8_t* pl = buf + sizeof(Header);
        size_t plen = static_cast<size_t>(n) - sizeof(Header);

        switch (h.type) {
            case PT_WELCOME: {
                if (plen < sizeof(WelcomePayload)) break;
                WelcomePayload wp{};
                std::memcpy(&wp, pl, sizeof(wp));
                mySlot = wp.slot;
                welcomed = true;
                g_connected.store(true);
                g_mySlot.store(mySlot);
                g_isHost.store(wp.isHost != 0);
                g_sessionId.store(wp.sessionId);
                g_animDirty.store(true); // let the others learn my anim state
                // Settings follow as (id, value) pairs terminated by 0.
                size_t off = sizeof(WelcomePayload);
                while (off + 5 <= plen && pl[off] != 0) {
                    uint8_t id = pl[off];
                    uint32_t v; std::memcpy(&v, pl + off + 1, 4);
                    std::lock_guard<std::mutex> lk(g_settingsMutex);
                    if (id == SET_WEATHER) g_wantWeather = v;
                    else if (id == SET_HOUR) g_wantHour = v;
                    else if (id == SET_DENSITY) std::memcpy(&g_wantDensity, &v, 4);
                    else if (id == SET_TIMESCALE) std::memcpy(&g_wantTimeScale, &v, 4);
                    off += 5;
                }
                std::snprintf(logbuf, sizeof(logbuf),
                              "GodkingMP: joined as slot %u%s", mySlot,
                              wp.isHost ? " (HOST)" : "");
                showNotification(logbuf);
                netLog(logbuf);
                publishSessionBlock();
                break;
            }
            case PT_SNAPSHOT: {
                if (plen < 1) break;
                uint8_t count = pl[0];
                size_t off = 1;
                std::lock_guard<std::mutex> lk(g_stateMutex);
                int present = 0;
                for (uint8_t i = 0; i < count && off + sizeof(PlayerState) <= plen; ++i) {
                    PlayerState st{};
                    std::memcpy(&st, pl + off, sizeof(st));
                    off += sizeof(st);
                    if (st.slot >= kMaxPlayers || st.slot == mySlot) continue;
                    RemoteSlot& r = g_remote[st.slot];
                    r.prev = r.latest;
                    r.prevAt = r.latestAt;
                    r.latest = st;
                    r.latestAt = Clock::now();
                    r.present = true;
                    ++present;
                }
                g_playerCount.store(present + 1);
                publishSessionBlock();
                break;
            }
            case PT_SESSION: {
                if (plen < sizeof(SessionPayload)) break;
                SessionPayload sp{};
                std::memcpy(&sp, pl, sizeof(sp));
                if (sp.setting == 0) {
                    // Host changed.
                    g_isHost.store(sp.hostSlot == mySlot);
                    publishSessionBlock();
                    showNotification(sp.hostSlot == mySlot
                        ? "GodkingMP: you are now the host"
                        : "GodkingMP: host changed");
                    break;
                }
                {
                    std::lock_guard<std::mutex> lk(g_settingsMutex);
                    if (sp.setting == SET_WEATHER) g_wantWeather = sp.valueBits;
                    else if (sp.setting == SET_HOUR) g_wantHour = sp.valueBits;
                    else if (sp.setting == SET_DENSITY) std::memcpy(&g_wantDensity, &sp.valueBits, 4);
                    else if (sp.setting == SET_TIMESCALE) std::memcpy(&g_wantTimeScale, &sp.valueBits, 4);
                }
                publishSessionBlock();
                break;
            }
            case PT_PONG: {
                if (plen < sizeof(PingPayload)) break;
                PingPayload pp{};
                std::memcpy(&pp, pl, sizeof(pp));
                uint64_t nowMs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        Clock::now().time_since_epoch()).count());
                g_pingMs.store(static_cast<uint32_t>(nowMs - pp.clientMs));
                publishSessionBlock();
                break;
            }
            case PT_KICK: {
                if (plen < sizeof(KickPayload)) break;
                KickPayload kp{};
                std::memcpy(&kp, pl, sizeof(kp));
                const char* why = "kicked by server";
                if (kp.reason == KICK_BAD_PASSWORD) why = "wrong session password";
                else if (kp.reason == KICK_SPEED) why = "kicked: impossible movement";
                else if (kp.reason == KICK_SLOT_FULL) why = "kicked: session full";
                std::snprintf(logbuf, sizeof(logbuf), "GodkingMP: %s (reason %u)", why, kp.reason);
                showNotification(logbuf);
                netLog(logbuf);
                g_wantConnect.store(false);
                welcomed = false;
                g_connected.store(false);
                publishSessionBlock();
                break;
            }
            case PT_CHAT: {
                // v2: text chat. The server already prefixed the sender's
                // name ("Legendary: hello"); system lines arrive verbatim.
                if (plen < sizeof(ChatPayload)) break;
                ChatPayload cp{};
                std::memcpy(&cp, pl, sizeof(cp));
                cp.text[sizeof(cp.text) - 1] = '\0';
                if (cp.text[0] == '\0') break;
                addChatLine(cp.text);
                showNotification(cp.text);
                break;
            }
            case PT_ANIM: {
                // v2: animation-state event for another player.
                if (plen < sizeof(AnimPayload)) break;
                AnimPayload ap{};
                std::memcpy(&ap, pl, sizeof(ap));
                if (ap.slot >= kMaxPlayers || ap.slot == mySlot) break;
                if (ap.state > ANIM_DEAD) break;
                {
                    std::lock_guard<std::mutex> lk(g_stateMutex);
                    RemoteSlot& r = g_remote[ap.slot];
                    r.animState = ap.state;
                    r.animAt = Clock::now();
                }
                break;
            }
            default: break;
        }
    }

    if (welcomed) sendPacket(s, srv, PT_LEAVE, nullptr, 0);
    closesocket(s);
    WSACleanup();
}

// ---------------------------------------------------------------------------
// Script fiber: read my state, apply remote states, apply session settings.
// ---------------------------------------------------------------------------
static Vector3 g_prevPos{};
static bool    g_havePrevPos = false;
static Clock::time_point g_prevPosAt{};

static void applySessionSettings() {
    uint32_t w, h;
    float d, ts;
    {
        std::lock_guard<std::mutex> lk(g_settingsMutex);
        w = g_wantWeather; h = g_wantHour; d = g_wantDensity; ts = g_wantTimeScale;
    }
    // Only when in a session: the trainer owns these when offline.
    if (!g_connected.load()) return;
    if (w != 0 && w != g_appliedWeather) {
        MISC::SET_WEATHER_TYPE(w, TRUE, FALSE, FALSE, 1.0f, FALSE, FALSE);
        g_appliedWeather = w;
    }
    if (h != g_appliedHour) {
        CLOCK::SET_CLOCK_TIME(static_cast<int>(h), 0, 0, FALSE);
        g_appliedHour = h;
    }
    if (d != g_appliedDensity) {
        VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
        VEHICLE::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
        PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME(d);
        VEHICLE::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
        PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME(d);
        g_appliedDensity = d;
    }
    if (ts != g_appliedTimeScale) {
        MISC::SET_TIME_SCALE(ts);
        g_appliedTimeScale = ts;
    }
}

static void publishLocalState() {
    Ped me = PLAYER::PLAYER_PED_ID();
    if (!me.valid()) return;
    Vector3 p = ENTITY::GET_ENTITY_COORDS(me, TRUE);
    float heading = ENTITY::GET_ENTITY_HEADING(me);
    int health = getEntityHealth(me);
    int maxHealth = ENTITY::GET_ENTITY_MAX_HEALTH(me, TRUE);
    bool dead = isEntityDead(me);

    auto now = Clock::now();
    Vector3 vel{0, 0, 0};
    if (g_havePrevPos) {
        double dt = std::chrono::duration<double>(now - g_prevPosAt).count();
        if (dt > 0.001 && dt < 2.0) {
            vel.x = static_cast<float>((p.x - g_prevPos.x) / dt);
            vel.y = static_cast<float>((p.y - g_prevPos.y) / dt);
            vel.z = static_cast<float>((p.z - g_prevPos.z) / dt);
        }
    }
    g_prevPos = p;
    g_prevPosAt = now;
    g_havePrevPos = true;

    PlayerState st{};
    st.x = p.x; st.y = p.y; st.z = p.z;
    st.heading = heading;
    st.vx = vel.x; st.vy = vel.y; st.vz = vel.z;
    st.health = static_cast<int16_t>(health);
    st.maxHealth = static_cast<int16_t>(maxHealth);
    st.flags = dead ? 1 : 0;
    st.pedModelKey = static_cast<uint64_t>(ENTITY::GET_ENTITY_MODEL(me));
    bool inVeh = PED::IS_PED_IN_ANY_VEHICLE(me, FALSE, FALSE, FALSE);
    st.inVehicle = inVeh ? 1 : 0;
    if (inVeh) {
        Vehicle v = PED::GET_VEHICLE_PED_IS_USING(me, FALSE);
        if (v.valid()) {
            st.vehModelKey = static_cast<uint64_t>(ENTITY::GET_ENTITY_MODEL(v));
            // v2: real seat from PED::GET_SEAT_PED_IS_USING (corroborated
            // 0xDDD5FF1AB18934A8). -1 driver, 0+ passengers — the driver
            // owns the vehicle; passengers only send their seat.
            // TODO(VERIFY): confirm -1-driver in-game (M1 passenger test).
            int seat = getSeatPedIsUsing(me);
            if (seat < -1 || seat > 6) seat = -1; // sanity: unknown -> driver
            st.vehSeat = static_cast<int8_t>(seat);
        } else {
            st.inVehicle = 0;
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        g_outbound = st;
        g_haveOutbound = true;
    }

    // v2: animation state is discrete — detect it, send only on change.
    // (No TASK_PLAY_ANIM exists in VI, so the receiver can only apply
    // ragdoll/dead directly; moving/idle/driving ride on velocity+coords.)
    uint8_t anim = ANIM_IDLE;
    if (dead) anim = ANIM_DEAD;
    else if (isPedRagdoll(me)) anim = ANIM_RAGDOLL;
    else if (inVeh) anim = ANIM_DRIVING;
    else if (isPedShooting(me)) anim = ANIM_SHOOTING;
    else {
        float spd = std::sqrt(vel.x * vel.x + vel.y * vel.y + vel.z * vel.z);
        anim = (spd > 0.5f) ? ANIM_MOVING : ANIM_IDLE;
    }
    if (anim != g_pendingAnim.load()) {
        g_pendingAnim.store(anim);
        g_animDirty.store(true);
    }
}

static void applyRemoteStates() {
    auto now = Clock::now();
    // Copy the snapshot array under lock, then work lock-free: spawnPed
    // waits frames, and holding the mutex that long would stall the net
    // thread's snapshot updates. Only puppet-management fields are written
    // back, so fresh snapshots from the net thread are never clobbered.
    RemoteSlot slots[kMaxPlayers];
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        for (int i = 0; i < kMaxPlayers; ++i) slots[i] = g_remote[i];
    }

    // v2 manual resync (Numpad.): restart interpolation from the latest
    // snapshot for every puppet, so the next tick snaps instead of gliding
    // from a stale position.
    if (g_wantResync.load()) {
        for (int i = 0; i < kMaxPlayers; ++i) {
            slots[i].prev = slots[i].latest;
            slots[i].prevAt = slots[i].latestAt;
            slots[i].appliedPos = Vector3{slots[i].latest.x, slots[i].latest.y, slots[i].latest.z};
            slots[i].haveAppliedPos = true;
        }
        g_wantResync.store(false);
        logLine("GodkingMP: resynced puppets to latest snapshots");
    }

    // v2 passenger rule: a passenger rides in the DRIVER's puppet vehicle
    // when one of the same model is already nearby. The driver owns the
    // vehicle; the passenger never spawns or moves their own copy.
    // (FiveM's ownership rule — the direct fix for ViceOnline's vehicle
    // desync, where both consoles simulated the same car.)
    auto findSharedVehicle = [&](int selfSlot, uint64_t modelKey,
                                 const Vector3& nearPos) -> Vehicle {
        for (int j = 0; j < kMaxPlayers; ++j) {
            if (j == selfSlot) continue;
            const RemoteSlot& o = slots[j];
            if (!o.puppetVeh.valid() || o.sharedVeh) continue;
            if (o.puppetVehKey != modelKey) continue;
            double dx = o.latest.x - nearPos.x;
            double dy = o.latest.y - nearPos.y;
            double dz = o.latest.z - nearPos.z;
            if (std::sqrt(dx * dx + dy * dy + dz * dz) < 15.0) return o.puppetVeh;
        }
        return Vehicle{};
    };

    for (int slot = 0; slot < kMaxPlayers; ++slot) {
        RemoteSlot& r = slots[slot];
        // Player gone (disconnect / timeout): clean the puppet up.
        // Never hide a shared vehicle — it belongs to another slot's driver.
        if (!r.present) {
            if (r.puppet.valid()) {
                setEntityVisible(r.puppet, false);
                setEntityNoLongerNeeded(r.puppet);
                r.puppet = Ped{};
            }
            if (r.puppetVeh.valid() && !r.sharedVeh) {
                setEntityVisible(r.puppetVeh, false);
                setEntityNoLongerNeeded(r.puppetVeh);
            }
            r.puppetVeh = Vehicle{};
            r.puppetVehKey = 0;
            r.sharedVeh = false;
            r.appliedSeat = -2;
            continue;
        }
        // Stale snapshot (>5 s): hide the puppet; the server frees the
        // slot and presence clears on the next snapshot.
        double age = std::chrono::duration<double>(now - r.latestAt).count();
        if (age > 5.0) {
            if (r.puppet.valid()) {
                setEntityVisible(r.puppet, false);
                setEntityNoLongerNeeded(r.puppet);
                r.puppet = Ped{};
            }
            if (r.puppetVeh.valid() && !r.sharedVeh) {
                setEntityVisible(r.puppetVeh, false);
                setEntityNoLongerNeeded(r.puppetVeh);
            }
            r.puppetVeh = Vehicle{};
            r.puppetVehKey = 0;
            r.sharedVeh = false;
            r.appliedSeat = -2;
            r.present = false;
            continue;
        }

        const PlayerState& s = r.latest;
        Vector3 target{s.x, s.y, s.z};

        // Spawn the puppet if needed.
        if (!r.puppet.valid()) {
            if (now < r.nextSpawnTry) continue;
            if (r.spawnTries >= 5) continue; // give up, keep trying on rejoin
            uint64_t key = s.pedModelKey != 0 ? s.pedModelKey : 0;
            if (key == 0) {
                // Fall back to my own model key: the puppet at least exists.
                // TODO(VERIFY): 32-bit GET_ENTITY_MODEL hash vs 64-bit key
                // (same open question as the trainer's vehicle duplicate).
                Ped me = PLAYER::PLAYER_PED_ID();
                key = me.valid() ? static_cast<uint64_t>(ENTITY::GET_ENTITY_MODEL(me)) : 0;
            }
            Ped out{};
            // TODO(VERIFY): spawnPed with a remote model key is unproven
            // in-game; FALSE here means the key was refused (see log).
            BOOL ok = spawnPed(key, target, s.heading, &out);
            ++r.spawnTries;
            r.nextSpawnTry = now + std::chrono::seconds(1);
            if (!ok || !out.valid()) {
                logLine("GodkingMP: spawnPed failed for slot");
                continue;
            }
            r.puppet = out;
            r.spawnTries = 0;
            ENTITY::SET_ENTITY_INVINCIBLE(out, TRUE);
            setPedCanRagdoll(out, false);
            logLine("GodkingMP: puppet spawned for slot");
        }

        // Dead flag: drop the puppet once.
        if ((s.flags & 1) && !r.deadApplied) {
            ENTITY::SET_ENTITY_HEALTH(r.puppet, 0, r.puppet, FALSE, FALSE);
            r.deadApplied = true;
        } else if (!(s.flags & 1)) {
            r.deadApplied = false;
        }
        if (!r.deadApplied) {
            ENTITY::SET_ENTITY_HEALTH(r.puppet, s.health, r.puppet, FALSE, FALSE);
        }

        // v2 animation state: ragdoll is discrete state the game cannot
        // infer from position. While the remote player ragdolls, let local
        // physics run the body — stop applying coords/velocity or the two
        // simulations fight (the per-frame race ViceOnline lost).
        bool skipMove = false;
        if (r.animState == ANIM_RAGDOLL) {
            if (!r.ragdollApplied) {
                setPedCanRagdoll(r.puppet, true);
                r.ragdollApplied = true;
            }
            skipMove = true;
        } else if (r.ragdollApplied) {
            setPedCanRagdoll(r.puppet, false);
            r.ragdollApplied = false;
        }

        if (skipMove) {
            // Physics owns the puppet this tick. Nothing to apply.
        } else if (s.inVehicle && s.vehModelKey != 0) {
            if (s.vehSeat >= 0) {
                // Passenger (v2): ride the driver's puppet vehicle.
                Vehicle shared = findSharedVehicle(slot, s.vehModelKey, target);
                if (shared.valid()) {
                    if (r.puppetVeh.valid() && r.puppetVeh != shared && !r.sharedVeh) {
                        setEntityVisible(r.puppetVeh, false);
                        setEntityNoLongerNeeded(r.puppetVeh);
                    }
                    if (!r.sharedVeh || r.puppetVeh != shared) {
                        r.puppetVeh = shared;
                        r.puppetVehKey = s.vehModelKey;
                        r.sharedVeh = true;
                        warpPedIntoVehicle(r.puppet, shared, s.vehSeat);
                        r.appliedSeat = s.vehSeat;
                    }
                    // The vehicle itself is moved by the driver's client.
                } else {
                    // Driver hasn't synced their vehicle yet — spawn our
                    // own copy for now; the next snapshot attaches us to
                    // theirs. TODO(VERIFY): passenger attach in M1 test.
                    bool wasShared = r.sharedVeh;
                    r.sharedVeh = false;
                    if (!r.puppetVeh.valid() || r.puppetVehKey != s.vehModelKey) {
                        if (r.puppetVeh.valid() && !wasShared) {
                            setEntityVisible(r.puppetVeh, false);
                            setEntityNoLongerNeeded(r.puppetVeh);
                        }
                        Vehicle vout{};
                        BOOL ok = spawnVehicle(s.vehModelKey, target, s.heading, &vout);
                        if (!ok || !vout.valid()) {
                            logLine("GodkingMP: spawnVehicle failed for slot");
                        } else {
                            r.puppetVeh = vout;
                            r.puppetVehKey = s.vehModelKey;
                            ENTITY::SET_ENTITY_INVINCIBLE(vout, TRUE);
                            warpPedIntoVehicle(r.puppet, vout, s.vehSeat);
                            r.appliedSeat = s.vehSeat;
                        }
                    }
                    if (r.puppetVeh.valid()) {
                        Vector3 vpos = target;
                        double over = age < kDeadReckonMaxS ? age : kDeadReckonMaxS;
                        vpos.x += s.vx * static_cast<float>(over);
                        vpos.y += s.vy * static_cast<float>(over);
                        vpos.z += s.vz * static_cast<float>(over);
                        ENTITY::SET_ENTITY_COORDS(r.puppetVeh, vpos, TRUE, FALSE, FALSE, TRUE, 0.0f);
                        setEntityHeading(r.puppetVeh, s.heading);
                        setEntityVelocity(r.puppetVeh, Vector3{s.vx, s.vy, s.vz});
                        r.appliedPos = vpos;
                        r.haveAppliedPos = true;
                    }
                }
            } else {
                // Driver (vehSeat -1): this client owns the vehicle.
                // Remote is in a vehicle: make sure the puppet has that vehicle.
                // (wasShared: the old vehicle may belong to another slot's
                // driver — never hide a shared vehicle.)
                bool wasShared = r.sharedVeh;
                r.sharedVeh = false;
                if (!r.puppetVeh.valid() || r.puppetVehKey != s.vehModelKey) {
                    if (r.puppetVeh.valid() && !wasShared) {
                        setEntityVisible(r.puppetVeh, false);
                        setEntityNoLongerNeeded(r.puppetVeh);
                    }
                    Vehicle vout{};
                    // TODO(VERIFY): spawnVehicle with a remote key, same open
                    // question as the trainer duplicate (32-bit vs 64-bit).
                    BOOL ok = spawnVehicle(s.vehModelKey, target, s.heading, &vout);
                    if (!ok || !vout.valid()) {
                        logLine("GodkingMP: spawnVehicle failed for slot");
                    } else {
                        r.puppetVeh = vout;
                        r.puppetVehKey = s.vehModelKey;
                        ENTITY::SET_ENTITY_INVINCIBLE(vout, TRUE);
                        warpPedIntoVehicle(r.puppet, vout, s.vehSeat);
                        r.appliedSeat = s.vehSeat;
                    }
                }
                // Move the VEHICLE; the puppet rides in it. Dead reckoning
                // past the last snapshot covers the slow fiber send rate.
                if (r.puppetVeh.valid()) {
                    Vector3 vpos = target;
                    double over = age < kDeadReckonMaxS ? age : kDeadReckonMaxS;
                    vpos.x += s.vx * static_cast<float>(over);
                    vpos.y += s.vy * static_cast<float>(over);
                    vpos.z += s.vz * static_cast<float>(over);
                    ENTITY::SET_ENTITY_COORDS(r.puppetVeh, vpos, TRUE, FALSE, FALSE, TRUE, 0.0f);
                    setEntityHeading(r.puppetVeh, s.heading);
                    setEntityVelocity(r.puppetVeh, Vector3{s.vx, s.vy, s.vz});
                    r.appliedPos = vpos;
                    r.haveAppliedPos = true;
                }
            }
            // Seat changes (driver <-> passenger shuffle) need an explicit
            // re-warp: the game does not move a puppet between seats on
            // its own, and the spawn path only warps on vehicle change.
            if (r.puppetVeh.valid() && r.appliedSeat != s.vehSeat) {
                warpPedIntoVehicle(r.puppet, r.puppetVeh, s.vehSeat);
                r.appliedSeat = s.vehSeat;
            }
        } else {
            // On foot: drop any OWNED stale vehicle, move the ped.
            // (A shared vehicle is never hidden here — it is not ours;
            // only the reference is cleared.)
            if (r.puppetVeh.valid() && !r.sharedVeh) {
                setEntityVisible(r.puppetVeh, false);
                setEntityNoLongerNeeded(r.puppetVeh);
            }
            r.puppetVeh = Vehicle{};
            r.puppetVehKey = 0;
            r.sharedVeh = false;
            r.appliedSeat = -2;
            // Interpolate between prev and latest snapshot so the puppet
            // glides instead of jumping at fiber rate (~6-17 Hz measured
            // on the RTX 2080, see ARCHITECTURE.md).
            Vector3 pos = target;
            double span = std::chrono::duration<double>(r.latestAt - r.prevAt).count();
            if (span > 0.001 && span < 1.0 && r.prev.x != 0.0f) {
                double t = std::chrono::duration<double>(now - r.prevAt).count() / span;
                if (t < 0.0) t = 0.0;
                if (t <= 1.0) {
                    pos.x = static_cast<float>(r.prev.x + (s.x - r.prev.x) * t);
                    pos.y = static_cast<float>(r.prev.y + (s.y - r.prev.y) * t);
                    pos.z = static_cast<float>(r.prev.z + (s.z - r.prev.z) * t);
                } else {
                    // Past the latest snapshot: dead reckoning — extrapolate
                    // from the last known velocity, capped at 0.5 s.
                    double over = age < kDeadReckonMaxS ? age : kDeadReckonMaxS;
                    pos.x = s.x + s.vx * static_cast<float>(over);
                    pos.y = s.y + s.vy * static_cast<float>(over);
                    pos.z = s.z + s.vz * static_cast<float>(over);
                }
            }
            // v2 divergence snap: if what we last applied is further than
            // 5 m from the authoritative position, snap hard instead of
            // gliding — this is what pulls a drifted puppet back instead
            // of leaving it desynced forever (ViceOnline's failure).
            if (r.haveAppliedPos) {
                double dx = r.appliedPos.x - s.x;
                double dy = r.appliedPos.y - s.y;
                double dz = r.appliedPos.z - s.z;
                if (std::sqrt(dx * dx + dy * dy + dz * dz) > kResyncDivergenceM)
                    pos = target;
            }
            ENTITY::SET_ENTITY_COORDS(r.puppet, pos, TRUE, FALSE, FALSE, TRUE, 0.0f);
            setEntityHeading(r.puppet, s.heading);
            setEntityVelocity(r.puppet, Vector3{s.vx, s.vy, s.vz});
            r.appliedPos = pos;
            r.haveAppliedPos = true;
        }
    }

    // Write back only the puppet-management fields.
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        for (int i = 0; i < kMaxPlayers; ++i) {
            g_remote[i].puppet = slots[i].puppet;
            g_remote[i].puppetVeh = slots[i].puppetVeh;
            g_remote[i].puppetVehKey = slots[i].puppetVehKey;
            g_remote[i].sharedVeh = slots[i].sharedVeh;
            g_remote[i].appliedSeat = slots[i].appliedSeat;
            g_remote[i].spawnTries = slots[i].spawnTries;
            g_remote[i].nextSpawnTry = slots[i].nextSpawnTry;
            g_remote[i].deadApplied = slots[i].deadApplied;
            g_remote[i].appliedPos = slots[i].appliedPos;
            g_remote[i].haveAppliedPos = slots[i].haveAppliedPos;
            g_remote[i].ragdollApplied = slots[i].ragdollApplied;
            g_remote[i].present = slots[i].present;
        }
        g_sessionEnded.store(false);
    }
}

static void drawStatus() {
    char buf[256];
    if (g_connected.load()) {
        std::snprintf(buf, sizeof(buf),
                      "GodkingMP v2 | slot %d%s | %d players | %u ms | %s:%u",
                      g_mySlot.load(), g_isHost.load() ? " HOST" : "",
                      g_playerCount.load(), g_pingMs.load(),
                      g_serverIp.c_str(), g_serverPort);
    } else if (g_wantConnect.load()) {
        std::snprintf(buf, sizeof(buf),
                      "GodkingMP v2 | connecting to %s:%u ... (Numpad8 to stop)",
                      g_serverIp.c_str(), g_serverPort);
    } else {
        std::snprintf(buf, sizeof(buf),
                      "GodkingMP v2 | offline | Numpad8 connect %s:%u",
                      g_serverIp.c_str(), g_serverPort);
    }
    drawText(buf, 0.01f, 0.065f, 0.014f, 0xFFFFFFFF, 0);
    if (g_showDetail.load() && g_connected.load()) {
        std::snprintf(buf, sizeof(buf),
                      "GodkingMP detail | session %08X (share to invite) | weather %08X hour %u density %.2f timescale %.2f",
                      g_sessionId.load(), g_wantWeather, g_wantHour, g_wantDensity, g_wantTimeScale);
        drawText(buf, 0.01f, 0.085f, 0.014f, 0xFFFFFFFF, 0);
    }
    // v2: last chat lines, newest last, ~8 s each.
    {
        std::lock_guard<std::mutex> lk(g_chatMutex);
        auto now = Clock::now();
        float y = 0.105f;
        for (int i = 0; i < 3; ++i) {
            const ChatLine& cl = g_chatLines[(g_chatNext + i) % 3];
            if (cl.text.empty()) continue;
            if (std::chrono::duration<double>(now - cl.at).count() > 8.0) continue;
            drawText(cl.text.c_str(), 0.01f, y, 0.014f, 0xFFFFFFFF, 0);
            y += 0.02f;
        }
    }
}

static void queueChat(const char* text) {
    // v2 quick chat: show my own line locally right away, and queue it
    // for the net thread to send (the server relays it to the others).
    std::string mine = g_playerName + ": " + text;
    addChatLine(mine);
    {
        std::lock_guard<std::mutex> lk(g_chatSendMutex);
        g_pendingChat = text;
    }
}

static void onKey(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL wasDownBefore, BOOL isUpNow) {
    if (isUpNow || wasDownBefore) return;
    switch (key) {
        case VK_NUMPAD8: {
            bool want = !g_wantConnect.load();
            g_wantConnect.store(want);
            showNotification(want ? "GodkingMP: connecting..." : "GodkingMP: disconnecting...");
            break;
        }
        case VK_NUMPAD9:
            g_showDetail.store(!g_showDetail.load());
            break;
        // v2 quick chat (free numpad keys — the trainer uses Numpad0-6
        // and Numpad9; Numpad8 is connect). No free-text typing yet: that
        // needs an input UI, which is an M2 item.
        case VK_MULTIPLY: queueChat("On my way!"); break;
        case VK_DIVIDE:   queueChat("Follow me"); break;
        case VK_SUBTRACT: queueChat("Need backup"); break;
        case VK_ADD:      queueChat("LOL"); break;
        // v2 manual resync: snap puppets to their latest snapshots.
        case VK_DECIMAL:
            g_wantResync.store(true);
            showNotification("GodkingMP: resyncing puppets...");
            break;
        default: break;
    }
}

static void scriptMain() {
    for (;;) {
        drainPendingLogs();
        publishLocalState();
        applyRemoteStates();
        applySessionSettings();
        drawStatus();
        publishSessionBlock();
        WAIT(0);
    }
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        loadConfig();
        // Shared block for the trainer (same process, file mapping).
        g_mapHandle = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr,
                                         PAGE_READWRITE, 0, sizeof(SessionBlock),
                                         kIpcMapName);
        if (g_mapHandle) {
            g_block = static_cast<SessionBlock*>(
                MapViewOfFile(g_mapHandle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SessionBlock)));
            if (g_block) {
                std::memset(g_block, 0, sizeof(SessionBlock));
                g_block->magic = kIpcMagic;
                g_block->version = 1;
            }
        }
        keyboardHandlerRegister(onKey);
        scriptRegister(module, scriptMain);
        g_netThread = std::thread(netMain);
        logLine("GodkingMP v2: loaded");
    }
    if (reason == DLL_PROCESS_DETACH) {
        g_stopNet.store(true);
        g_wantConnect.store(false);
        if (g_netThread.joinable()) g_netThread.join();
        keyboardHandlerUnregister(onKey);
        scriptUnregister(module);
        if (g_block) UnmapViewOfFile(g_block);
        if (g_mapHandle) CloseHandle(g_mapHandle);
    }
    return TRUE;
}
