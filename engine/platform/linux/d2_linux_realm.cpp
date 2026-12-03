// [d2linux P3.5] the realm client — see d2_linux_realm.h for the contract.
//
// Mirrors apps/d2gs-native/realm.zig's thread + handlers on the same wire
// shapes, with the engine work done through the linked decompiled functions:
// GAME_CreateBattleNetGame is the real multi-game realm create (its gameid is
// the u16 QServer token it issues — unique per game, what the client's
// GAMELOGON carries back, and what realmd files the create under).

#include "d2_linux_realm.h"

// NOTE: the glibc socket headers are deliberately NOT included — the forced
// include chain (d2_linux_api.h) carries the tree's own sockaddr/in_addr
// shapes, and a second spelling from <sys/socket.h>/<netinet/in.h> collides
// with them (the same policy d2_linux_shim_win32.cpp documents). The few libc
// socket verbs this client needs are declared below, the sockaddr_in shape is
// spelled locally, and the address parser is local too.
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// socket/connect/send/recv/htons are the api header's d2_ macro-mapped
// forwarders (d2_linux_api.h) — declared there, defined in the shim TU.

#include "D2Game/GAME/Server.h"
#include "D2Net/Game/Server.h"
#include "D2Game/GAME/SCmd.h"
#include "D2Game/GAME/Clients.h"
#include "D2Client/D2BattleNetEventCallbackTable.h"
#include "D2Client/D2ClientStrc.h"
#include "D2Client/GAME/Game/SGAMEDATA.h"
#include "D2Common/Stats/StatsEx.h"
#include "Source/Fog/Source/SFile.h"
#include "Redivivus/d2_boot.h"

namespace d2linux {
namespace {

// ---------------------------------------------------------------------------
// realm-proto wire shapes (packages/realm-proto/protocol.zig) — i386 packed.
// ---------------------------------------------------------------------------
#pragma pack(push, 1)
struct RmHeader {
    uint16_t size;    // total packet length incl. header
    uint16_t type;
    uint32_t seqno;
};
static_assert(sizeof(RmHeader) == 8, "realm header must be 8 bytes");

constexpr uint16_t kTypeCreateGame = 0x20;
constexpr uint16_t kTypeJoinGame = 0x21;
constexpr uint16_t kTypeUpdateGameInfo = 0x22;
constexpr uint16_t kTypeCloseGame = 0x23;
constexpr uint16_t kTypeAddrInfo = 0x24;

struct RmAddrInfo {           // offsets: maxgame@8 gsid@12 ip@16 port@20
    RmHeader h;
    uint32_t maxgame;
    uint32_t gsid;
    uint8_t ip[4];
    uint16_t port;
};
struct RmCreateGameReply {
    RmHeader h;
    uint32_t result;
    uint32_t gameid;
};
struct RmJoinGameReply {
    RmHeader h;
    uint32_t result;
    uint32_t gameid;
};
struct RmCloseGame {
    RmHeader h;
    uint32_t reserved;
    uint32_t gameid;
};
struct RmUpdateGameInfo {
    RmHeader h;
    uint32_t flag;
    uint32_t gameid;
    uint32_t players;
    uint32_t charlevel;
    uint32_t charclass;
    // followed by cstr charname, cstr account
};
#pragma pack(pop)

constexpr uint32_t kCreateOk = 0;
constexpr uint32_t kCreateFailed = 1;
constexpr uint32_t kCreateNameTaken = 2;
constexpr uint32_t kCreateServerFull = 3;

constexpr uint32_t kGameInfoUpdate = 0;
constexpr uint32_t kGameInfoEnter = 1;
constexpr uint32_t kGameInfoLeave = 2;
constexpr uint32_t kGameInfoPresent = 3;

constexpr uint32_t kReplyTtlS = 30;
constexpr uint32_t kHeartbeatTtlS = 90;
constexpr uint32_t kEventCap = 4096;
constexpr uint32_t kEventTtlS = 3600;

// gs-native's gameFlags(): difficulty bits 12-14, gate bit 2, expansion bit 20
// (0x10_0000), hardcore bit 11, ladder/game-type bit 21 — the exact set
// GAME_CreateBattleNetGame decodes ((flags>>0xc)&7, flags&ARENAFLAG_Expansion,
// flags>>0x15).
uint32_t RealmGameFlags(uint8_t difficulty, bool expansion, bool hardcore, bool ladder) {
    uint32_t f = ((uint32_t)(difficulty & 7)) << 12;
    f |= 0x04;
    if (expansion) f |= 0x100000;
    if (hardcore) f |= 0x800;
    if (ladder) f |= 0x200000;
    return f;
}

// ---------------------------------------------------------------------------
// state
// ---------------------------------------------------------------------------
RealmOptions g_opts;
uint32_t g_gsid = 0;
uint32_t g_seqno = 0;
bool g_started = false;
uint32_t g_liveGames = 0;  // games this realm client created and not yet closed

long long NowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// gs-native identity(): a stable 32-bit id from the hostname.
uint32_t ComputeGsid() {
    // [d2linux P3.9] An explicit D2_GSID wins. Docker gives each container a
    // random ID as its hostname, so hashing gethostname() made the gsid change
    // on every recreate: realmd kept the old realmd:gs entry and every
    // realmd:game:<name> it owned was orphaned (invisible in the list, still
    // holding the name, never reaped). compose pins `hostname: d2linux` so this
    // is stable; D2_GSID is the escape hatch for a fixed id across hosts.
    const char* szOverride = getenv("D2_GSID");
    if (szOverride && szOverride[0]) {
        uint32_t h = 2166136261u;  // FNV-1a 32
        for (const char* p = szOverride; *p; ++p) {
            h ^= (uint8_t)*p;
            h *= 16777619u;
        }
        if (h) return h;
    }
    char host[128] = {};
    if (gethostname(host, sizeof(host) - 1) != 0 || !host[0]) {
        snprintf(host, sizeof(host), "d2linux");
    }
    uint32_t h = 2166136261u;  // FNV-1a 32
    for (const char* p = host; *p; ++p) {
        h ^= (uint8_t)*p;
        h *= 16777619u;
    }
    if (!h) h = 1;
    return h;
}

// ---------------------------------------------------------------------------
// the RESP client — one socket, reconnect on any failure, one thread's use.
// ---------------------------------------------------------------------------
struct SockAddrIn {
    uint16_t family;   // AF_INET (2), host order here — filled via the bytes below
    uint16_t port;     // network order
    uint32_t addr;     // network order
    uint8_t zero[8];   // sin_zero
};

static uint16_t Htons16(uint16_t v) {
    return (uint16_t)((v >> 8) | (v << 8));
}

// inet_pton(AF_INET) without arpa/inet.h: "a.b.c.d" -> the network-order word.
static bool ParseIpv4(const char* sz, uint32_t* pOut) {
    unsigned a, b, c, d;
    if (sscanf(sz, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return false;
    if (a > 255 || b > 255 || c > 255 || d > 255) return false;
    *pOut = (uint32_t)a | ((uint32_t)b << 8) | ((uint32_t)c << 16) | ((uint32_t)d << 24);
    return true;
}

int g_redisFd = -1;
char g_redisErr[128] = "";

void RedisFail(const char* what) {
    snprintf(g_redisErr, sizeof(g_redisErr), "%s", what);
    if (g_redisFd >= 0) {
        close(g_redisFd);
        g_redisFd = -1;
    }
}

bool RedisEnsure() {
    if (g_redisFd >= 0) return true;
    if (!g_opts.store_host[0]) return false;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        RedisFail("socket-failed");
        return false;
    }
    uint32_t nAddr = 0;
    if (!ParseIpv4(g_opts.store_host, &nAddr)) {
        close(s);
        RedisFail("store-addr-invalid");
        return false;
    }
    SockAddrIn sa = {};
    sa.family = 2 /* AF_INET */;
    sa.port = Htons16((uint16_t)g_opts.store_port);
    sa.addr = nAddr;
    if (connect(s, (const struct sockaddr*)&sa, sizeof(sa)) != 0) {
        close(s);
        RedisFail("connect-refused");
        return false;
    }
    g_redisFd = s;
    return true;
}

// the api header's d2_send/d2_recv carry winsock shapes (char*, int len)
bool SendAll(int s, const void* buf, size_t len) {
    const char* p = (const char*)buf;
    while (len) {
        int chunk = len > 0x40000000 ? 0x40000000 : (int)len;
        int n = send((SOCKET)s, p, chunk, 0);
        if (n <= 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

// One RESP reply. Only the shapes redis answers our verbs with:
//   kStatus (+...), kError (-...), kInt (:n), kBulk ($len\r\n data — len -1 = nil).
struct RedisReply {
    enum Kind { kNone, kStatus, kError, kInt, kBulk } kind = kNone;
    long long integer = 0;
    // bulk payload: valid until the next command (points into the read buffer)
    uint8_t* data = nullptr;
    size_t len = 0;
};

// read a full reply off the socket. rx is the scratch buffer the reply lands in.
// the CRLF finder memmem would be, without the feature-macro roulette
static const uint8_t* FindCrlf(const uint8_t* p, size_t n) {
    if (n < 2) return nullptr;
    for (size_t i = 0; i + 1 < n; ++i) {
        if (p[i] == '\r' && p[i + 1] == '\n') return p + i;
    }
    return nullptr;
}

bool RedisReadReply(int s, uint8_t* rx, size_t rxSize, RedisReply* out) {
    size_t fill = 0;
    for (;;) {
        // frame search: we only ever parse a TOP-LEVEL simple reply, so the
        // first byte decides the shape and we scan for the terminator.
        if (fill >= 1) {
            char t = (char)rx[0];
            if (t == '+' || t == '-' || t == ':') {
                const uint8_t* eol = FindCrlf(rx, fill);
                if (eol) {
                    if (t == '+') { out->kind = RedisReply::kStatus; }
                    else if (t == '-') { out->kind = RedisReply::kError; }
                    else {
                        out->kind = RedisReply::kInt;
                        out->integer = strtoll((const char*)rx + 1, nullptr, 10);
                    }
                    return true;
                }
            } else if (t == '$') {
                const uint8_t* eol = FindCrlf(rx, fill);
                if (eol) {
                    long long n = strtoll((const char*)rx + 1, nullptr, 10);
                    size_t hdrLen = (size_t)(eol - rx) + 2;
                    if (n < 0) {
                        out->kind = RedisReply::kBulk;  // nil bulk
                        out->data = nullptr;
                        out->len = 0;
                        return true;
                    }
                    if (hdrLen + (size_t)n + 2 > rxSize) {
                        RedisFail("reply-overflow");
                        return false;
                    }
                    if (fill < hdrLen + (size_t)n + 2) {
                        // need more bytes
                    } else {
                        out->kind = RedisReply::kBulk;
                        out->data = rx + hdrLen;
                        out->len = (size_t)n;
                        return true;
                    }
                }
            } else if (t == '*') {
                // array: our verbs never need one — treat as an error shape
                RedisFail("unexpected-array-reply");
                return false;
            }
        }
        if (fill == rxSize) {
            RedisFail("reply-overflow");
            return false;
        }
        int want = (int)(rxSize - fill);
        int n = recv((SOCKET)s, (char*)(rx + fill), want, 0);
        if (n <= 0) {
            RedisFail("reply-io");
            return false;
        }
        fill += (size_t)n;
    }
}

// One command; every arg is sent as a RESP bulk string (binary-safe). The last
// argument may point at raw binary payload (tailExtra) appended after the
// encoded header — the cmdBig shape.
pthread_mutex_t g_redisMx = PTHREAD_MUTEX_INITIALIZER;
bool RedisCmdLocked(const char** args, const size_t* argLens, int nArgs,
              const uint8_t* tailExtra = nullptr, size_t tailLen = 0,
              RedisReply* out = nullptr);

bool RedisCmd(const char** args, const size_t* argLens, int nArgs,
              const uint8_t* tailExtra = nullptr, size_t tailLen = 0,
              RedisReply* out = nullptr) {
    pthread_mutex_lock(&g_redisMx);
    bool ok = RedisCmdLocked(args, argLens, nArgs, tailExtra, tailLen, out);
    pthread_mutex_unlock(&g_redisMx);
    return ok;
}

bool RedisCmdLocked(const char** args, const size_t* argLens, int nArgs,
              const uint8_t* tailExtra, size_t tailLen,
              RedisReply* out) {
    if (!RedisEnsure()) return false;
    static uint8_t tx[8192];
    size_t n = 0;
    int total = nArgs + (tailExtra ? 1 : 0);
    n += (size_t)snprintf((char*)tx, sizeof(tx) - n, "*%d\r\n", total);
    for (int i = 0; i < nArgs; ++i) {
        n += (size_t)snprintf((char*)tx + n, sizeof(tx) - n, "$%zu\r\n", argLens[i]);
        if (n + argLens[i] + 2 > sizeof(tx)) { RedisFail("encode"); return false; }
        memcpy(tx + n, args[i], argLens[i]);
        n += argLens[i];
        tx[n++] = '\r';
        tx[n++] = '\n';
    }
    if (tailExtra) {
        n += (size_t)snprintf((char*)tx + n, sizeof(tx) - n, "$%zu\r\n", tailLen);
        if (!SendAll(g_redisFd, tx, n) || !SendAll(g_redisFd, tailExtra, tailLen) ||
            !SendAll(g_redisFd, "\r\n", 2)) {
            RedisFail("send");
            return false;
        }
    } else {
        if (!SendAll(g_redisFd, tx, n)) {
            RedisFail("send");
            return false;
        }
    }
    static uint8_t rx[16384];
    RedisReply r;
    if (!RedisReadReply(g_redisFd, rx, sizeof(rx), &r)) return false;
    if (r.kind == RedisReply::kError) {
        // keep the server's own text — "-ERR ..." is the whole answer
        size_t el = strlen((const char*)rx);
        if (el >= sizeof(g_redisErr)) el = sizeof(g_redisErr) - 1;
        memcpy(g_redisErr, rx, el);
        g_redisErr[el] = 0;
    }
    if (out) *out = r;
    return r.kind == RedisReply::kStatus || r.kind == RedisReply::kInt ||
           (r.kind == RedisReply::kBulk);
}

bool Cmd1(const char* a1) {
    const char* args[] = { a1 };
    size_t lens[] = { strlen(a1) };
    return RedisCmd(args, lens, 1);
}
bool Cmd2(const char* a1, const char* a2) {
    const char* args[] = { a1, a2 };
    size_t lens[] = { strlen(a1), strlen(a2) };
    return RedisCmd(args, lens, 2);
}

bool RedisPing() {
    return Cmd1("PING");
}

// ---------------------------------------------------------------------------
// store verbs
// ---------------------------------------------------------------------------
bool PutHeartbeat() {
    char key[48];
    snprintf(key, sizeof(key), "realmd:gs:%x", g_gsid);
    uint8_t val[15 + 96];
    uint32_t nAddr = 0;
    ParseIpv4(g_opts.public_ip, &nAddr);   // RealmStart already validated it
    val[0] = (uint8_t)(nAddr & 0xff);
    val[1] = (uint8_t)((nAddr >> 8) & 0xff);
    val[2] = (uint8_t)((nAddr >> 16) & 0xff);
    val[3] = (uint8_t)((nAddr >> 24) & 0xff);
    uint16_t portLe = (uint16_t)g_opts.public_port;  // little-endian host = i386 LE
    memcpy(val + 4, &portLe, 2);
    uint32_t maxg = g_opts.max_games;
    memcpy(val + 6, &maxg, 4);
    memcpy(val + 10, &g_liveGames, 4);
    val[14] = g_liveGames >= g_opts.max_games ? 1 : 0;
    const char* labels = "v=1.14d\nd2gs:d2linux";
    size_t nlab = strlen(labels);
    memcpy(val + 15, labels, nlab);
    size_t vlen = 15 + nlab;

    char px[16];
    snprintf(px, sizeof(px), "%u", kHeartbeatTtlS * 1000);
    const char* args[] = { "SET", key, px };
    size_t lens[] = { 3, strlen(key), strlen(px) };
    // arg order: SET key value PX px — value is binary, so stream it as the tail
    const char* head[] = { "SET", key };
    size_t hlens[] = { 3, strlen(key) };
    (void)args; (void)lens;
    if (!RedisCmd(head, hlens, 2, val, vlen)) return false;
    // PEXPIRE
    const char* pxargs[] = { "PEXPIRE", key, px };
    size_t pxlens[] = { 7, strlen(key), strlen(px) };
    if (!RedisCmd(pxargs, pxlens, 3)) return false;
    // SADD the fleet set
    char gsidHex[16];
    snprintf(gsidHex, sizeof(gsidHex), "%x", g_gsid);
    const char* sargs[] = { "SADD", "realmd:gs", gsidHex };
    size_t slens[] = { 4, 9, strlen(gsidHex) };
    if (!RedisCmd(sargs, slens, 3)) return false;
    return true;
}

// Take the next create/join queued for this server. Returns the packet length
// (0 = empty queue), copying into out.
size_t PopRequest(uint8_t* out, size_t outSize) {
    char key[48];
    snprintf(key, sizeof(key), "realmd:gsq:%x", g_gsid);
    const char* args[] = { "LPOP", key };
    size_t lens[] = { 4, strlen(key) };
    RedisReply r;
    if (!RedisCmd(args, lens, 2, nullptr, 0, &r)) return 0;
    if (r.kind != RedisReply::kBulk || !r.data) return 0;
    size_t n = r.len > outSize ? outSize : r.len;
    memcpy(out, r.data, n);
    return n;
}

bool PutReply(uint32_t seq, const void* packet, size_t len) {
    char key[48];
    snprintf(key, sizeof(key), "realmd:gsreply:%x", seq);
    const char* head[] = { "SET", key };
    size_t hlens[] = { 3, strlen(key) };
    if (!RedisCmd(head, hlens, 2, (const uint8_t*)packet, len)) return false;
    char px[16];
    snprintf(px, sizeof(px), "%u", kReplyTtlS * 1000);
    const char* pxargs[] = { "PEXPIRE", key, px };
    size_t pxlens[] = { 7, strlen(key), strlen(px) };
    return RedisCmd(pxargs, pxlens, 3);
}

bool PushEvent(const void* packet, size_t len) {
    const char* head[] = { "RPUSH", "realmd:gsev" };
    size_t hlens[] = { 5, 11 };  // strlen("RPUSH") == 5
    if (!RedisCmd(head, hlens, 2, (const uint8_t*)packet, len)) return false;
    char keep[16];
    snprintf(keep, sizeof(keep), "-%u", kEventCap);
    const char* targs[] = { "LTRIM", "realmd:gsev", keep, "-1" };
    size_t tlens[] = { 5, 11, strlen(keep), 2 };
    RedisCmd(targs, tlens, 4);
    char secs[16];
    snprintf(secs, sizeof(secs), "%u", kEventTtlS);
    const char* eargs[] = { "EXPIRE", "realmd:gsev", secs };
    size_t elens[] = { 6, 11, strlen(secs) };
    return RedisCmd(eargs, elens, 3);
}

void WriteHeader(uint8_t* buf, uint16_t size, uint16_t type) {
    RmHeader h;
    h.size = size;
    h.type = type;
    h.seqno = ++g_seqno;
    memcpy(buf, &h, sizeof(h));
}

// The games this realm client created, with the last player count it reported.
// The engine's own token table is the authority for what is live; this only
// remembers what was last said, so an unchanged count is not re-sent. It is
// also what keeps a small realm join token from filing its mapping over a
// live game's (see OnJoinGame).
// One player this server has reported as IN the world for a game. The roster
// is what makes LEAVE exact: by the time a departure is noticed the client is
// gone from the engine's list, so the name has to come from here. It also
// keeps two players with the same character name (possible across accounts)
// from being confused — the account travels with the name.
struct RosterEntry {
    char szChar[16];
    char szAccount[64];
};
constexpr size_t kMaxRoster = 8;  // the engine caps a game at 8 players
struct TrackedGame {
    uint16_t token = 0;
    int lastPlayers = -1;
    // Whether the last report said the player was IN the world. A client
    // reaches ConnectionState 4 a few ticks after the count first moves, so
    // the world arrival must re-report even though the count did not change —
    // otherwise the seat is never confirmed and realmd frees it as a join that
    // never landed.
    int lastInWorld = -1;
    RosterEntry roster[kMaxRoster];
    size_t rosterCount = 0;
};
constexpr size_t kMaxTrackedGames = 64;
TrackedGame g_trackedGames[kMaxTrackedGames];
size_t g_trackedGameCount = 0;

int TrackGameIndex(uint16_t token) {
    for (size_t i = 0; i < g_trackedGameCount; ++i) {
        if (g_trackedGames[i].token == token) return (int)i;
    }
    return -1;
}

void TrackGameRemember(uint16_t token) {
    if (TrackGameIndex(token) >= 0) return;
    if (g_trackedGameCount < kMaxTrackedGames) {
        g_trackedGames[g_trackedGameCount].token = token;
        g_trackedGames[g_trackedGameCount].lastPlayers = -1;
        g_trackedGames[g_trackedGameCount].lastInWorld = -1;
        ++g_trackedGameCount;
    }
}

// ---------------------------------------------------------------------------
// handlers
// ---------------------------------------------------------------------------
struct PendingCreate {
    pthread_mutex_t cs = PTHREAD_MUTEX_INITIALIZER;
    bool armed = false;
    bool done = false;
    char name[36] = {};
    char desc[36] = {};
    uint32_t flags = 0;
    uint32_t result = kCreateFailed;
    uint32_t gameid = 0;
    long long armedMs = 0;
};
PendingCreate g_create;

// read one NUL-terminated string at body[*off]; returns the length (not
// counting the NUL); advances *off past the NUL.
size_t ReadCStr(const uint8_t* body, size_t bodyLen, size_t* off, char* dst, size_t dstSize) {
    size_t from = *off;
    size_t i = from;
    while (i < bodyLen && body[i] != 0) ++i;
    size_t n = i - from;
    if (n >= dstSize) n = dstSize - 1;
    memcpy(dst, body + from, n);
    dst[n] = 0;
    *off = (i < bodyLen) ? i + 1 : bodyLen;
    return n;
}

void OnCreateGame(uint32_t seq, const uint8_t* body, size_t bodyLen) {
    uint32_t result = kCreateFailed;
    uint32_t gameid = 0;
    if (bodyLen >= 4) {
        size_t off = 4;
        PendingCreate& c = g_create;
        pthread_mutex_lock(&c.cs);
        ReadCStr(body, bodyLen, &off, c.name, sizeof(c.name));
        char szPasswordJunk[24] = {};
        ReadCStr(body, bodyLen, &off, szPasswordJunk, sizeof(szPasswordJunk));  // the realm already matched it
        ReadCStr(body, bodyLen, &off, c.desc, sizeof(c.desc));
        // [P3.9] the LADDER BIT IS REALMD'S, NOT THE ENGINE'S. realmd files
        // the game as ladder from the create request (body[0]) and its join
        // filter keeps the two populations apart — that part works. But the
        // engine DERIVES eGameType from bit 21, and CalculateGetFlags then
        // cannot win either way: a ladder char on an eGameType!=SINGLEPLAYER
        // game falls through to 0x1a, and on SINGLEPLAYER the filetime branch
        // returns 0x19. So the engine game stays SINGLEPLAYER (bit clear) and
        // only realmd's record carries the ladder flag.
        c.flags = RealmGameFlags(body[2], body[1] != 0, body[3] != 0, false);
        c.done = false;
        c.result = kCreateFailed;
        c.gameid = 0;
        c.armedMs = NowMs();
        c.armed = true;
        pthread_mutex_unlock(&c.cs);

        // The TICK thread performs the engine call (RealmPump) — wait for it.
        long long waited = 0;
        bool done = false;
        while (waited < 5000) {
            pthread_mutex_lock(&c.cs);
            done = c.done;
            if (done) {
                result = c.result;
                gameid = c.gameid;
            }
            pthread_mutex_unlock(&c.cs);
            if (done) break;
            struct timespec ts = { 0, 5 * 1000 * 1000 };
            nanosleep(&ts, nullptr);
            waited += 5;
        }
        pthread_mutex_lock(&c.cs);
        c.armed = false;  // a request the tick never got to must not stay armed
        pthread_mutex_unlock(&c.cs);
    }

    RmCreateGameReply r = {};
    WriteHeader((uint8_t*)&r, sizeof(r), kTypeCreateGame);
    r.h.seqno = seq;  // the reply is keyed by the REQUEST's seq
    r.result = result;
    r.gameid = gameid;
    PutReply(seq, &r, sizeof(r));
    D2BOOT_MarkFmt("realm: CREATEGAME \"%s\" -> result=%u gameid=%u",
                   g_create.name, result, gameid);
}

// The join-token links waiting for the tick thread (the engine's token table
// is lock-protected there; the realm thread only arms).
// charname -> account from the JOINGAMEREQ notices: names are unique
// realm-wide, and fpGetDatabaseCharacter needs the account to fetch the save
// (the GAMELOGON itself carries only the character name).
constexpr size_t kMaxJoinAccounts = 32;
char g_joinAccounts[kMaxJoinAccounts][2][64];
size_t g_joinAccountCount = 0;
void JoinAccountRemember(const char* szChar, const char* szAccount) {
    for (size_t i = 0; i < g_joinAccountCount; ++i) {
        if (strcmp(g_joinAccounts[i][0], szChar) == 0) {
            snprintf(g_joinAccounts[i][1], 64, "%s", szAccount);
            return;
        }
    }
    if (g_joinAccountCount < kMaxJoinAccounts) {
        snprintf(g_joinAccounts[g_joinAccountCount][0], 64, "%s", szChar);
        snprintf(g_joinAccounts[g_joinAccountCount][1], 64, "%s", szAccount);
        ++g_joinAccountCount;
    }
}
const char* JoinAccountLookup(const char* szChar) {
    for (size_t i = 0; i < g_joinAccountCount; ++i) {
        if (strcmp(g_joinAccounts[i][0], szChar) == 0) return g_joinAccounts[i][1];
    }
    return nullptr;
}

// [P3.9] exposed for the shared stash: the realm server's own char->account
// table, so the stash can key its file without a client-side account string.
extern "C" const char* D2LINUX_JoinAccountLookup(const char* szChar) {
    return JoinAccountLookup(szChar);
}


struct PendingLink {
    pthread_mutex_t cs = PTHREAD_MUTEX_INITIALIZER;
    uint32_t realmToken = 0;  // the token the client's GAMELOGON will carry
    uint32_t gameToken = 0;   // our engine token the create reply carried (= JOINGAMEREQ.gameid)
    bool armed = false;
};
PendingLink g_join;

void OnJoinGame(uint32_t seq, const uint8_t* body, size_t bodyLen) {
    uint32_t gid = bodyLen >= 4 ? *(const uint32_t*)body : 0;  // LE host — OUR engine game token
    uint32_t realmToken = bodyLen >= 8 ? *(const uint32_t*)(body + 4) : 0;  // LE host
    size_t off = 8;
    char charname[64] = {};
    char account[64] = {};
    ReadCStr(body, bodyLen, &off, charname, sizeof(charname));
    ReadCStr(body, bodyLen, &off, account, sizeof(account));
    // The 1.14d join flow takes the save FROM THE CLIENT (the 0x6C UPLOADSAVE
    // path accumulates it in memory keyed by client id), so there is nothing
    // to place from the store here — realmd's join notice arms the token link
    // (the client's GAMELOGON will carry realmToken; the engine's own join
    // path must resolve it to the game) and is answered so realmd authorises
    // the connect. The account/charname pair is what save fencing (rung 2)
    // needs.
    D2BOOT_MarkFmt("realm: JOINGAMEREQ gameid=%u realmToken=%u char=\"%s\" account=\"%s\"",
                   gid, realmToken, charname, account);

    if (charname[0] && account[0]) JoinAccountRemember(charname, account);
    uint32_t result = 0;
    pthread_mutex_lock(&g_join.cs);
    // Both ids must fit the engine's 1024-entry token table AND must not be
    // the id of a game this server already hosts. realmd mints join tokens
    // from a small counter in some deployments (and from a large hash in
    // others), so a small realm token can collide with a live engine token —
    // the link would then file the new game's mapping over the old one and
    // the old game's client would resolve to the wrong game.
    bool clash = false;
    if (realmToken < 1024) {
        for (size_t i = 0; i < g_trackedGameCount; ++i) {
            if (g_trackedGames[i].token == (uint16_t)realmToken && (uint16_t)realmToken != (uint16_t)gid) {
                clash = true;
                break;
            }
        }
    }
    if (realmToken && realmToken < 1024 && gid && gid < 1024 && !clash) {
        g_join.realmToken = realmToken;
        g_join.gameToken = gid;
        g_join.armed = true;
    } else {
        result = 1;  // out of the engine's token space, or the realm token is taken
    }
    pthread_mutex_unlock(&g_join.cs);

    RmJoinGameReply r = {};
    WriteHeader((uint8_t*)&r, sizeof(r), kTypeJoinGame);
    r.h.seqno = seq;
    r.result = result;
    r.gameid = gid;
    PutReply(seq, &r, sizeof(r));
}

void AnnounceBoot() {
    RmAddrInfo ai = {};
    WriteHeader((uint8_t*)&ai, sizeof(ai), kTypeAddrInfo);
    ai.maxgame = g_opts.max_games;
    ai.gsid = g_gsid;
    uint32_t nAddr = 0;
    ParseIpv4(g_opts.public_ip, &nAddr);   // RealmStart already validated it
    ai.ip[0] = (uint8_t)(nAddr & 0xff);
    ai.ip[1] = (uint8_t)((nAddr >> 8) & 0xff);
    ai.ip[2] = (uint8_t)((nAddr >> 16) & 0xff);
    ai.ip[3] = (uint8_t)((nAddr >> 24) & 0xff);
    ai.port = (uint16_t)g_opts.public_port;
    PushEvent(&ai, sizeof(ai));
}

// ---------------------------------------------------------------------------
// gameinfo events (updategameinfo 0x22) — what realmd's seat bookkeeping runs
// on. realmd counts a join the moment it authorises one and never decrements;
// the game server is the only party that sees arrival and departure, so it
// sends the truth as an ABSOLUTE figure (gs-native's sendPlayers). A join the
// realm authorised but the engine never reported is dropped by realmd's short
// seat lease — which is exactly the "join(s) never reached the game server"
// sweep — so a game that reaches the world must say ENTER with the character
// and account, or its players stay locked out of their own characters.
// ---------------------------------------------------------------------------

// The account a character belongs to, as the JOINGAMEREQ notices named it.
// (realmd matches a seat by account when it has one; the engine's own client
// record carries the name only.) — defined with the gameinfo block above.

// One updategameinfo event: flag + gameid + players + level + class, then the
// character name and account as cstrings. The engine's player level comes off
// the unit's stat list (the 0x5A join broadcast reads it the same way); a
// player with no unit yet reports 0.
void SendGameInfo(uint32_t flag, uint16_t token, int players, const char* szChar,
                  const char* szAccount, uint32_t level, uint32_t charClass) {
    RmUpdateGameInfo info = {};
    WriteHeader((uint8_t*)&info, sizeof(info), kTypeUpdateGameInfo);
    info.flag = flag;
    info.gameid = token;
    info.players = (uint32_t)(players < 0 ? 0 : players);
    info.charlevel = level;
    info.charclass = charClass;
    size_t off = sizeof(info);
    uint8_t buf[sizeof(info) + 160];
    memcpy(buf, &info, sizeof(info));
    auto putCStr = [&](const char* s) {
        size_t n = strlen(s);
        if (off + n + 1 > sizeof(buf)) n = sizeof(buf) - off - 1;
        memcpy(buf + off, s, n);
        off += n;
        buf[off++] = 0;
    };
    putCStr(szChar);
    putCStr(szAccount);
    // the header's size field is the real length (WriteHeader wrote the struct's)
    ((RmHeader*)buf)->size = (uint16_t)off;
    PushEvent(buf, off);
}

void OnPacket(uint16_t type, uint32_t seq, const uint8_t* body, size_t bodyLen) {
    switch (type) {
        case kTypeCreateGame: OnCreateGame(seq, body, bodyLen); break;
        case kTypeJoinGame: OnJoinGame(seq, body, bodyLen); break;
        default: break;
    }
}

// ---------------------------------------------------------------------------
// the realm-mode callback table (BattleNetServerService). With it SET the
// engine takes the realm path: IsTokenFirstGame is skipped, the GAMELOGON's
// token resolves through fpFindPlayerToken, and the character save comes
// through fpGetDatabaseCharacter instead of the single-player upload ask.
// Four callbacks are reached through IsBadCodePtr guards (a NULL entry there
// HALTS the process): FindPlayerToken, GetDatabaseCharacter, LeaveGame,
// LoadComplete — everything else is null-guarded and can stay zero.
// ---------------------------------------------------------------------------
RedisReply g_fetchReply;

// declared in Server.h's class scope? (the accumulator is the engine's own
// save-delivery entry — the 0x6C upload path funnels into it)

int RealmFindPlayerToken(int nToken, void*, void*, void*, void*, void*, void*) {
    // the realm token table IS the authority: the create/join notices
    // registered every client-presented token against its game
    return D2Game::GAME::Server::SERVER_IsTokenValid((uint16_t)nToken) != 0;
}

// [P3.9] the SAVE half. SaveToFileBnet passes (uint32_t)szAccountName as
// nAccountId and (uint32_t)szCharName as nToken — they are STRING POINTERS,
// not ids — plus a buffer that is a 2-byte realm packet header followed by the
// .d2s. Store the .d2s back to the same key the load read.
// Seats keyed by the client container handle: the save callback carries that
// handle (not a char name), so the join records the pairing here.
struct SeatByContainer { void* container; char szChar[16]; char szAccount[64]; };
constexpr size_t kMaxSeatContainers = 32;
static SeatByContainer g_seatByContainer[kMaxSeatContainers];
static size_t g_nSeatByContainer = 0;

void RealmSaveDatabaseCharacter(int nAccountId, void* pHeader, int nSize, int nToken) {
    // nAccountId IS the account name (SaveGameAllGameTypes passes
    // (uint32_t)szAccountName). But nToken is NOT the char name — it is the
    // client container handle (GetClientContainer's value, e.g. 0x5c0), so
    // resolving the char comes from our own join table: the most recent char
    // this server seated for that account.
    const char* szAccount = (const char*)(uintptr_t)nAccountId;
    const uint8_t* pBytes = (const uint8_t*)pHeader;
    if (!szAccount || !pBytes || nSize < 8) {
        D2BOOT_Mark("realm: save refused (bad args)"); // [d2boot]
        return;
    }
    // Locate the .d2s by its magic (aa 55 aa 55 LE) at offset 0 or 2. If it is
    // nowhere in the head, REFUSE rather than store: a corrupt save here locks
    // the character out of the game entirely (the load falls back to a fresh
    // character), which is far worse than a lost session.
    const uint8_t* pSave = nullptr;
    int nSaveLen = 0;
    for (int off = 0; off <= 2 && off + 4 <= nSize; ++off) {
        if (pBytes[off] == 0x55 && pBytes[off + 1] == 0xaa &&
            pBytes[off + 2] == 0x55 && pBytes[off + 3] == 0xaa) {
            pSave = pBytes + off;
            nSaveLen = nSize - off;
            break;
        }
    }
    if (!pSave) {
        D2BOOT_MarkFmt("realm: save REFUSED (no d2s magic in %d bytes)", nSize); // [d2boot]
        return;
    }

    // The character's identity comes from the .d2s ITSELF: the header carries
    // the character name at offset 0x14 (16 bytes, NUL-padded). The container
    // handle the engine passes collides across clients — it once wrote one
    // character's save under another's key — and the account name string is
    // sometimes empty, so neither is trustworthy here.
    char szCharFromSave[17];
    snprintf(szCharFromSave, sizeof(szCharFromSave), "%.16s", pSave + 0x14);
    const char* szChar = szCharFromSave;
    if (!szChar[0]) {
        D2BOOT_Mark("realm: save REFUSED (save has no character name)"); // [d2boot]
        return;
    }
    // The account: trust the engine's string when present, but prefer the seat
    // the join recorded — a container collision makes the engine string the
    // one that is wrong.
    const char* szSeatAccount = nullptr;
    for (size_t i = 0; i < g_nSeatByContainer; ++i) {
        if ((uintptr_t)g_seatByContainer[i].container == (uintptr_t)nToken) {
            szSeatAccount = g_seatByContainer[i].szAccount;
            break;
        }
    }
    if (szSeatAccount) szAccount = szSeatAccount;
    D2BOOT_MarkFmt("realm: save acct=%p char=%p hdr=%p size=%d",
                   (void*)szAccount, (void*)szChar, pHeader, nSize); // [d2boot]
    char szKey[160];
    snprintf(szKey, sizeof(szKey), "realmd:char:%s:%s", szAccount, szChar);
    const char* args[] = { "SET", szKey };
    size_t lens[] = { 3, strlen(szKey) };
    pthread_mutex_lock(&g_redisMx);
    bool ok = RedisCmdLocked(args, lens, 2, pSave, (size_t)nSaveLen, nullptr);
    pthread_mutex_unlock(&g_redisMx);
    D2BOOT_MarkFmt("realm: char save stored (%s/%s, %d bytes) ok=%d",
                   szAccount, szChar, nSaveLen, (int)ok); // [d2boot]
}

void __fastcall RealmGetDatabaseCharacter(D2ClientStrc* pClient, LPCSTR szCharName, DWORD nClientId, LPCSTR) {
    // rung 2: the save comes FROM THE REALM STORE (realmd:char:{account}:{char}
    // — the same key gs-native's chardb reads). The account reaches us only
    // through the JOINGAMEREQ notice; names are unique realm-wide. The bytes
    // land in the engine's own save accumulator — the very path the client
    // upload uses — which completes the join. A char we cannot fetch falls
    // back to the client-upload ask.
    if (!pClient) return;
    const char* szAccount = JoinAccountLookup(szCharName);
    if (szAccount) {
        char szKey[160];
        snprintf(szKey, sizeof(szKey), "realmd:char:%s:%s", szAccount, szCharName);
        const char* args[] = { "GET", szKey };
        size_t lens[] = { 3, strlen(szKey) };
        pthread_mutex_lock(&g_redisMx);
        bool ok = RedisCmdLocked(args, lens, 2, nullptr, 0, &g_fetchReply);
        pthread_mutex_unlock(&g_redisMx);
        if (ok && g_fetchReply.kind == RedisReply::kBulk && g_fetchReply.data && g_fetchReply.len) {
            // The realm path delivers the save WHOLE, so the accumulator must
            // start from an empty buffer. A recycled client slot can still
            // carry nSaveOpenSize from the upload path, and AccumulateSaveData
            // then appends at `pSaveGame->szCharacterName + nSaveOpenSize - 0x14`
            // — a bogus pointer — leaving nSaveOpenSize at 0 and the join
            // refused with reason 9 ("no save"), which reads as a data problem.
            // The engine hands us `&client->pRealm` (D2ClientStrc+0x68), so the
            // real client is that minus the field offset. Do NOT use
            // GetClientByToken here: it returns with gQServerClientByIdCs still
            // held, and AccumulateSaveData takes the same lock — a self-deadlock
            // that shows up as a join that never completes.
            D2ClientStrc* pReal = (D2ClientStrc*)((char*)pClient - 0x68);
            pReal->nSaveOpenSize = 0;
            pReal->pSaveGame = nullptr;
            // Record the container -> char/account pairing for the save half:
            // the save callback carries the container handle, not a char name.
            if (g_nSeatByContainer < kMaxSeatContainers) {
                SeatByContainer& seat = g_seatByContainer[g_nSeatByContainer++];
                seat.container = pReal->pClientContainer;
                snprintf(seat.szChar, sizeof(seat.szChar), "%s", szCharName);
                snprintf(seat.szAccount, sizeof(seat.szAccount), "%s", szAccount);
            }
            D2BOOT_MarkFmt("realm: char save fetched (%s/%s, %u bytes) -> accumulator",
                           szAccount, szCharName, (unsigned)g_fetchReply.len); // [d2boot]
            D2Game::GAME::Clients::CLIENT_AccumulateSaveData(nClientId,
                                                            g_fetchReply.data, g_fetchReply.len,
                                                            g_fetchReply.len, 0, 0, 0);
            return;
        }
    }
    D2BOOT_MarkFmt("realm: no store save for '%s' — asking the client to upload", szCharName); // [d2boot]
    D2Game::GAME::SCmd::NET_D2GS_SERVER_SendStateCommand(pClient, 2);
}

void RealmLeaveGame(int, int, int, int, int, void*, void*, void*, int, int, void*, int, int, int, int, int, int, void*) {
    // seat/leave bookkeeping rides the engine's own client cleanup
}

// fpCloseGame: the engine calls this from QSERVER_DestroyGameByToken when a
// game is destroyed (the empty-game reap, or shutdown). realmd counts a create
// and never decrements on its own, so without this the game stays in the realm
// list and on the join screen forever. Wire: CLOSEGAME (0x23), gameid at body
// offset 4 — see packages/realm-proto/protocol.zig.
void RealmCloseGame(int nGameId, int nSeconds) {
    RmCloseGame r = {};
    WriteHeader((uint8_t*)&r, sizeof(r), kTypeCloseGame);
    r.reserved = 0;
    r.gameid = (uint32_t)nGameId;
    PushEvent(&r, sizeof(r));
    D2BOOT_MarkFmt("realm: CLOSEGAME gameid=%u secs=%d", r.gameid, nSeconds);
}

void RealmLoadComplete() {
}

// CalculateGetFlags' save-freshness gate, realm semantics: for a non-SP game
// the join passes ONLY when the CLIENT's save is NEWER than the store copy
// (CompareFileTime(client-ft, db-ft) > 0 -> goto the difficulty checks); a
// client that is not newer is refused 0x1a. The store does not date the bytes
// it serves (its versioning is fenced separately), so report the epoch: every
// real client save reads newer, the gate passes, and the engine's own
// save-on-leave keeps the store current.
void __fastcall RealmGetDatabaseFileTime(FILETIME* pFtOut) {
    if (pFtOut) {
        pFtOut->dwLowDateTime = 0;
        pFtOut->dwHighDateTime = 0;
    }
}

D2BattleNetEventCallbackTable g_realmService = {};
bool g_realmServiceSet = false;

void RealmInstallService() {
    if (g_realmServiceSet) return;
    g_realmService.fpFindPlayerToken = &RealmFindPlayerToken;
    g_realmService.fpGetDatabaseCharacter = &RealmGetDatabaseCharacter;
    g_realmService.fpSaveDatabaseCharacter = &RealmSaveDatabaseCharacter;
    g_realmService.fpLeaveGame = &RealmLeaveGame;
    g_realmService.fpCloseGame = &RealmCloseGame;
    g_realmService.fpLoadComplete = &RealmLoadComplete;
    g_realmService.fpGetDatabaseFileTime = &RealmGetDatabaseFileTime;
    D2Game::GAME::Server::SetupAsBnetServer(&g_realmService);
    g_realmServiceSet = true;
    D2BOOT_Mark("realm: BattleNetServerService installed (realm token path)"); // [d2boot]
}

// ---------------------------------------------------------------------------
// the realm thread + the tick-side pump
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// [P3.9] character-save upload — the gs-native mechanism.
//
// The engine persists on its own timer into <save dir><charname>.d2s and
// nothing reads those files back, so this is the step that turns a played
// session into a character the realm has. Poll the seats this server has
// seated, read each save file, and PUT it to the store when it changed.
// (gs-native does exactly this rather than hooking the engine's save: it uses
// the serializer Blizzard shipped, on the schedule Blizzard shipped.)
// ---------------------------------------------------------------------------
#include <sys/stat.h>

struct SeatSave { char szChar[64]; char szAccount[64]; long long lastMs; };
constexpr size_t kMaxSeatSaves = 64;
static SeatSave g_seatSaves[kMaxSeatSaves];
static size_t g_nSeatSaves = 0;
static long long g_lastSavePollMs = 0;

static long long RealmNowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void RealmPollSaves() {
    long long now = RealmNowMs();
    if (now - g_lastSavePollMs < 5000) return;   // gs-native cadence
    g_lastSavePollMs = now;

    char szDir[1024];
    Fog::Source::SFile::GetAndCreateSavePath(szDir, sizeof(szDir));

    for (size_t i = 0; i < g_joinAccountCount; ++i) {
        const char* szChar = g_joinAccounts[i][0];
        const char* szAccount = g_joinAccounts[i][1];
        if (!szChar[0] || !szAccount[0]) continue;

        // Find/refresh this seat's upload record.
        SeatSave* pSeat = nullptr;
        for (size_t k = 0; k < g_nSeatSaves; ++k) {
            if (strcmp(g_seatSaves[k].szChar, szChar) == 0) { pSeat = &g_seatSaves[k]; break; }
        }
        if (!pSeat) {
            if (g_nSeatSaves >= kMaxSeatSaves) continue;
            pSeat = &g_seatSaves[g_nSeatSaves++];
            memset(pSeat, 0, sizeof(*pSeat));
            snprintf(pSeat->szChar, sizeof(pSeat->szChar), "%s", szChar);
            snprintf(pSeat->szAccount, sizeof(pSeat->szAccount), "%s", szAccount);
        }

        char szPath[1200];
        snprintf(szPath, sizeof(szPath), "%s%s.d2s", szDir, szChar);
        struct stat st;
        if (stat(szPath, &st) != 0) continue;                 // not written yet
        long long mtimeMs = (long long)st.st_mtime * 1000;
        if (mtimeMs <= pSeat->lastMs) continue;               // unchanged
        if (st.st_size < 100) continue;                       // not a real save

        FILE* f = fopen(szPath, "rb");
        if (!f) continue;
        static uint8_t saveBuf[64 * 1024];
        size_t nSave = fread(saveBuf, 1, sizeof(saveBuf), f);
        fclose(f);
        // Only a real .d2s: anything else here would overwrite the realm's
        // good copy and lock the character out of the game.
        if (nSave < 100 || saveBuf[0] != 0x55 || saveBuf[1] != 0xaa ||
            saveBuf[2] != 0x55 || saveBuf[3] != 0xaa) {
            D2BOOT_MarkFmt("realm: save upload REFUSED (not a .d2s: %02x%02x%02x%02x)",
                           saveBuf[0], saveBuf[1], saveBuf[2], saveBuf[3]); // [d2boot]
            continue;
        }

        char szKey[160];
        snprintf(szKey, sizeof(szKey), "realmd:char:%s:%s", szAccount, szChar);
        const char* args[] = { "SET", szKey };
        size_t lens[] = { 3, strlen(szKey) };
        pthread_mutex_lock(&g_redisMx);
        bool ok = RedisCmdLocked(args, lens, 2, saveBuf, nSave, nullptr);
        pthread_mutex_unlock(&g_redisMx);
        if (ok) {
            pSeat->lastMs = mtimeMs;
            D2BOOT_MarkFmt("realm: char save uploaded (%s/%s, %u bytes)",
                           szAccount, szChar, (unsigned)nSave); // [d2boot]
        }
    }
}

void* RealmThread(void*) {
    bool announced = false;
    bool complained = false;
    D2BOOT_Mark("realm: thread up");
    for (;;) {
        if (!RedisPing()) {
            if (!complained) {
                complained = true;
                std::printf("d2linux: cannot reach the realm store (%s:%d) — retrying (%s)\n",
                            g_opts.store_host, g_opts.store_port, g_redisErr);
                std::fflush(stdout);
            }
            struct timespec ts = { 2, 0 };
            nanosleep(&ts, nullptr);
            continue;
        }
        complained = false;
        PutHeartbeat();
        if (!announced) {
            announced = true;
            AnnounceBoot();
            std::printf("d2linux: published to the realm store gsid=%x %s:%d maxgame=%u\n",
                        g_gsid, g_opts.public_ip, g_opts.public_port, g_opts.max_games);
            std::fflush(stdout);
        }
        int drained = 0;
        while (drained < 8) {
            ++drained;
            uint8_t buf[1024];
            size_t n = PopRequest(buf, sizeof(buf));
            if (n < sizeof(RmHeader)) break;
            RmHeader h;
            memcpy(&h, buf, sizeof(h));
            if (h.size > n || h.size < sizeof(RmHeader)) continue;
            OnPacket(h.type, h.seqno, buf + sizeof(RmHeader), h.size - sizeof(RmHeader));
        }
        RealmPollSaves();   // [P3.9] upload changed character saves
        struct timespec ts = { 0, 20 * 1000 * 1000 };
        nanosleep(&ts, nullptr);
    }
    return nullptr;
}

}  // namespace

bool RealmStart(const RealmOptions& opts) {
    g_opts = opts;
    if (!g_opts.enabled) return true;
    uint32_t probe = 0;
    if (!g_opts.store_host[0] || !g_opts.public_ip[0] ||
        !ParseIpv4(g_opts.public_ip, &probe) ||
        strcmp(g_opts.public_ip, "127.0.0.1") == 0) {
        // the memory rule: an advertised loopback address is a server the
        // realm hands out but nobody can reach
        std::printf("d2linux: realm options invalid (store host, advertised ip != 127.0.0.1)\n");
        std::fflush(stdout);
        return false;
    }
    RealmInstallService();
    g_gsid = ComputeGsid();
    g_started = true;
    pthread_t tid;
    if (pthread_create(&tid, nullptr, RealmThread, nullptr) != 0) {
        g_started = false;
        return false;
    }
    pthread_detach(tid);
    return true;
}

// The game names this realm client handed out and has not seen closed — the
// NAME_TAKEN check (fixed table: the engine's name field is 33 bytes, and a
// realm GS hosting more than 64 live games is out of scope for this rung).
constexpr size_t kMaxTrackedNames = 64;
char g_createdNames[kMaxTrackedNames][36];
size_t g_createdNameCount = 0;

bool NameIsCreated(const char* szName) {
    for (size_t i = 0; i < g_createdNameCount; ++i) {
        if (strcmp(g_createdNames[i], szName) == 0) return true;
    }
    return false;
}
void NameRemember(const char* szName) {
    if (g_createdNameCount < kMaxTrackedNames) {
        snprintf(g_createdNames[g_createdNameCount], 36, "%s", szName);
        ++g_createdNameCount;
    }
}

// Walk the games this realm client created and report each one's population
// (defined below; the pump calls it on every tick, not only when a create is
// armed — a player can arrive long after the create).
void RealmReportGames();

void RealmPump() {
    if (!g_started) return;
    // join-token links first: the client may already be dialing the edge
    pthread_mutex_lock(&g_join.cs);
    if (g_join.armed) {
        // The realm token is 32-bit (realmd mints large ones); the engine's
        // own table is 1024 x 16-bit and stores the hash-key as a sentinel.
        // Resolve the REAL game through the engine token's sentinel, then
        // store the full realm token -> game in the side map.
        int linked = D2Game::GAME::Server::QSERVER_LinkRealmToken(
            g_join.realmToken, (uint16_t)g_join.gameToken);
        D2BOOT_MarkFmt("realm: token link realm=%u game=%u -> %d",
                       g_join.realmToken, g_join.gameToken, linked); // [d2boot]
        g_join.armed = false;
    }
    pthread_mutex_unlock(&g_join.cs);

    PendingCreate& c = g_create;
    pthread_mutex_lock(&c.cs);
    if (!c.armed || c.done) {
        pthread_mutex_unlock(&c.cs);
        RealmReportGames();
        return;
    }
    // Engine work, serialized on the tick thread. GAME_CreateBattleNetGame
    // returns 1 with the u16 QServer token in the out param — that token is
    // what the creator's GAMELOGON carries and what realmd files the game
    // under (its gameid).
    uint16_t token = 0;
    eD2ArenaFlags flags = (eD2ArenaFlags)c.flags;
    // A game whose name this server already hosts answers NAME_TAKEN — the
    // one result the player can act on. The engine's realm create does not
    // police name collisions at this entry, so the realm client keeps the
    // set itself (the names it handed out and not yet seen closed).
    bool nameTaken = NameIsCreated(c.name);
    if (nameTaken) {
        c.result = kCreateNameTaken;
        c.gameid = 0;
    } else {
        uint32_t ok = D2Game::GAME::Server::GAME_CreateBattleNetGame(
            c.name, "", c.desc, flags, 0, 0, 0, &token);
        if (ok && token) {
            c.result = kCreateOk;
            // The gameid is the ENGINE's server token: the create's own
            // PutNewGameOnTokenList filed table[token] = the hash-key
            // sentinel, the edge rewrites the client's GAMELOGON token to
            // it, and SrvJoinGame's direct read resolves it — the arm64's
            // setEngineSlot mechanism, using the slot the create already
            // filed in.
            c.gameid = token;
            ++g_liveGames;
            NameRemember(c.name);
            TrackGameRemember(token);
            // VP-BEGIN [d2linux P3.5] the global token fallback (the
            // per-client Fog store drops the token on the realm path).
            D2Net::Game::Server::QSERVER_SetRealmLastToken((uint16_t)token);
            // VP-END
        } else {
            c.result = kCreateFailed;
            c.gameid = 0;
        }
    }
    c.armed = false;
    c.done = true;
    pthread_mutex_unlock(&c.cs);

    RealmReportGames();
}

// Walk the games this realm client created and tell realmd the truth about
// each one's population, at most once per changed count. ENTER/PRESENT carry
// the character and account so realmd confirms the seat (and frees the
// character for its next game); LEAVE releases it. Without this the realm's
// seat lease expires and reports "join(s) never reached the game server".
void RealmReportGames() {
    if (!g_started) return;
    for (size_t i = 0; i < g_trackedGameCount; ++i) {
        uint16_t token = g_trackedGames[i].token;
        // The engine's own lookup: resolves the token (or the realm-token side
        // map entry) to the live game. NOTE: unlike QSERVER_FindAndLockGame
        // this returns the game UNLOCKED — it is the create-side resolver —
        // so take the game's own critical section before reading it.
        ::SGAMEDATA* pGame = D2Game::GAME::Server::QSERVER_GetGameByEngineToken(token);
        if (!pGame) {
            // The engine collected the game (empty/idle timeout). Its seats
            // must still be released: skipping here left the charlocks held
            // forever and every character on that game locked out of new
            // games with "error creating game".
            TrackedGame& tg = g_trackedGames[i];
            for (size_t r = 0; r < tg.rosterCount; ++r) {
                SendGameInfo(kGameInfoLeave, token, 0, tg.roster[r].szChar,
                             tg.roster[r].szAccount, 0, 0);
                D2BOOT_MarkFmt("realm: gameinfo LEAVE (game gone) token=%u char=\"%s\"",
                               (unsigned)token, tg.roster[r].szChar); // [d2boot]
            }
            tg.rosterCount = 0;
            tg.lastPlayers = -1;
            tg.lastInWorld = -1;
            continue;
        }
        if (!pGame->lpCriticalSection) continue;  // mid-destroy; the next tick re-checks

        // Take the snapshot under the game lock, then release it BEFORE any
        // redis call: the engine's own threads take the same game lock, and
        // holding it across a socket round-trip stalls the world loop.
        struct LivePlayer { char szChar[16]; char szAccount[64]; uint32_t level; uint32_t cls; };
        LivePlayer live[kMaxRoster];
        size_t liveCount = 0;
        int realPlayers = 0;
        EnterCriticalSection(pGame->lpCriticalSection);
        for (D2ClientStrc* pClient = pGame->pClient; pClient; pClient = pClient->pNext) {
            if (!pClient->szCharName[0]) continue;  // the phantom creator has no name
            ++realPlayers;
            if (pClient->ConnectionState != 4) continue;  // not in the world yet
            if (liveCount >= kMaxRoster) continue;
            LivePlayer& lp = live[liveCount++];
            snprintf(lp.szChar, sizeof(lp.szChar), "%s", pClient->szCharName);
            D2Game::GAME::Clients::GetAccountName(pClient, lp.szAccount);
            const char* szKnown = JoinAccountLookup(pClient->szCharName);
            if (!lp.szAccount[0] && szKnown) {
                snprintf(lp.szAccount, sizeof(lp.szAccount), "%s", szKnown);
            }
            lp.level = 0;
            D2UnitStrc* pUnit = D2Game::GAME::Clients::CLIENTS_GetControlUnit(pClient, 0);
            if (pUnit) {
                lp.level = (uint32_t)D2Common::Stats::StatsEx::STATSEX_GetCurrentStat(
                    pUnit, UNITSTAT_level, 0);
            }
            lp.cls = D2Game::GAME::Clients::GetPlayerClassId(pClient);
        }
        LeaveCriticalSection(pGame->lpCriticalSection);

        TrackedGame& tg = g_trackedGames[i];
        bool countChanged = realPlayers != tg.lastPlayers;
        tg.lastPlayers = realPlayers;

        // LEAVE: a roster entry nobody in the world matches any more. The
        // engine drops the client from its list before we look, so the roster
        // is the only place the name still exists. This is what frees the
        // character for its next game — without it realmd holds the seat until
        // the lease lapses and the player is locked out.
        for (size_t r = 0; r < tg.rosterCount; ) {
            bool stillHere = false;
            for (size_t k = 0; k < liveCount; ++k) {
                if (strcmp(tg.roster[r].szChar, live[k].szChar) == 0) { stillHere = true; break; }
            }
            if (stillHere) { ++r; continue; }
            SendGameInfo(kGameInfoLeave, token, realPlayers, tg.roster[r].szChar,
                         tg.roster[r].szAccount, 0, 0);
            D2BOOT_MarkFmt("realm: gameinfo LEAVE token=%u char=\"%s\" acct=\"%s\" players=%d",
                           (unsigned)token, tg.roster[r].szChar, tg.roster[r].szAccount,
                           realPlayers); // [d2boot]
            tg.roster[r] = tg.roster[--tg.rosterCount];
        }

        // ENTER: everyone in the world who is not on the roster yet.
        for (size_t k = 0; k < liveCount; ++k) {
            bool known = false;
            for (size_t r = 0; r < tg.rosterCount; ++r) {
                if (strcmp(tg.roster[r].szChar, live[k].szChar) == 0) { known = true; break; }
            }
            if (known) continue;
            SendGameInfo(kGameInfoEnter, token, realPlayers, live[k].szChar,
                         live[k].szAccount, live[k].level, live[k].cls);
            D2BOOT_MarkFmt("realm: gameinfo ENTER token=%u players=%d char=\"%s\" acct=\"%s\"",
                           (unsigned)token, realPlayers, live[k].szChar, live[k].szAccount); // [d2boot]
            if (tg.rosterCount < kMaxRoster) {
                snprintf(tg.roster[tg.rosterCount].szChar, 16, "%s", live[k].szChar);
                snprintf(tg.roster[tg.rosterCount].szAccount, 64, "%s", live[k].szAccount);
                ++tg.rosterCount;
            }
        }

        // The population realmd shows, as an absolute figure (a lost message
        // cannot drift it). Nobody in the world yet is a plain UPDATE with an
        // empty name — realmd applies that to the PLAYERS column only.
        if (countChanged && liveCount == 0) {
            SendGameInfo(kGameInfoUpdate, token, realPlayers, "", "", 0, 0);
        }
        tg.lastInWorld = (int)liveCount;
    }
}

}  // namespace d2linux
