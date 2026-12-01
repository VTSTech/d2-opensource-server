// [d2linux P3.5] realm presence: publish this game server into the realm's
// redis store, take create/join from its queue, answer on the reply keys.
//
// The contract is gs-native's (d2-dedicated-server/apps/d2gs-native/{realm,store}.zig
// + packages/realm-proto/protocol.zig), with the engine side simpler: this binary
// links the real decompiled GAME_CreateBattleNetGame — the multi-game realm create —
// instead of the Mach-O address shims.
//
// Keys (all binary-safe values; ids are lowercase hex):
//   realmd:gs              SET  — fleet membership (gsid added)
//   realmd:gs:<gsid>       SET with PX 90s — heartbeat record {ip[4], port u16,
//                          maxgame u32, live u32, full u8, labels "k=v\n..."}
//   realmd:gsq:<gsid>      LPOP — create/join requests (realm-proto packets)
//   realmd:gsreply:<seq>   SET with PEXPIRE 30s — the reply, keyed by the
//                          REQUEST's seq
//   realmd:gsev            RPUSH (cap 4096, EX 1h) — addrinfo/close/gameinfo events
#pragma once

namespace d2linux {

struct RealmOptions {
    bool enabled = false;
    char store_host[64] = "";        // redis host, e.g. "192.168.0.15"
    int store_port = 6379;
    char public_ip[64] = "";         // advertised to clients — NEVER 127.0.0.1
    int public_port = 4000;          // the game port clients dial
    unsigned max_games = 25;
};

// Spawns the realm thread (no-op unless enabled). Returns false when the
// options are malformed (bad addr / no advertised ip).
bool RealmStart(const RealmOptions& opts);

// One per tick-loop iteration (the tick thread): performs whatever the realm
// thread armed (game creation is engine work, serialized with the tick), and
// lets the realm side observe completed games. Safe no-op when not enabled.
void RealmPump();

}  // namespace d2linux
