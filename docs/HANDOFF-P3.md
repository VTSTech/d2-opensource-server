# d2-private-server — Phase 3 handoff (2026-11-28, session context)

Read this first, then the fork's own `handoff.md` (main-line, separate lane), `plan.md`,
`PHASE0/PHASE1.md` at `~/workspace/d2-private-server/`, and memory (d2-phase3-progress.md).

## 1. What this project is

A private Diablo II closed realm from **open-source / decompiled sources**, native Linux,
no Wine, ending with **D2VP Gamble Refresh + Shared Stash working on the open-source
server**. User's priority order (locked): (1) open-source server working on linux LAN
(x86 box), (2) Gamble Refresh, (3) Shared Stash, (4) Pi arm64 last. The Pi's public realm
(d2vp.vts-tech.org) stays on the proven d2gs-native stack until the open-source server
is field-proven.

## 2. Live state (do not re-derive)

- **Phase 0–2 DONE, field-proven**: x86 + Pi5 realms run d2gs-native (Mach-O loader) —
  real client 2-players-in-one-game verified on both. Public realm live
  (d2vp.vts-tech.org → 23.233.37.59, ports 6112/4000 forwarded to Pi 192.168.0.15,
  18080 admin LAN-only). Accounts: test/test, VTSTech/VTSTech (admin).
- **Work trees** (all under `~/workspace/d2-private-server/`):
  - `d2vp-qol/` — `D2VP-QoL` branch `linux` clone (upstream tip 930302f) **with our
    Phase-3 commits on top: d1d6e2b, 8d356eb, 95e92d4** (NOT pushed upstream). Build
    dir `build-i386/` (i386 multilib, console-only SDL).
  - `d2-dedicated-server/` — the bridge stack (b661cac + our compose overrides +
    `game-data/mac/d2-1.14d-minimal-mac.tgz` pinned + Dockerfile patch: REALMD_TARGET
    args + local-first game data). Its `zig-out/bin/stress-e2e` is the clientless
    verifier. Deploy: `deploy/compose.override.yaml` (LAN advertise, REALMD_ADMINS,
    D2GS_MAX_GAMES=25→clamps 7, pg-data volume). **scripts/up.sh does down→up**
    (deterministic; the stale-gsid fix).
  - `d2-server-arm64/` — the public GitHub repo (VTSTech/d2-server-arm64), ops
    scripts + `idle-game.sh` v3 (clientless CLI host) + ddns-cloudflare.sh.
  - `d2-114d-mac/` — the Mach-O (only needed by the bridge, not by d2linux).
- **Zig 0.16.0** at `~/workspace/d2-private-server/toolchain/zig-x86_64-linux-0.16.0/`
  (system zig 0.14.1 is wrong for d2-dedicated-server builds).
- r2: use `d2-private-server/tools/` portable (system r2 broken).
- Clientless host CLI binaries: `d2-server-arm64/bin/clientless-{x86_64,aarch64}`
  (rebuilt from `~/.cache/zig/p/clientless-0.1.0-*.tar.gz` if lost).
- Realms: x86 = 192.168.0.16 (LAN test target for P3.7), Pi = 192.168.0.15 (public).
  Admin API on :18080 (bearer `realmd-local-admin` or REALMD_ADMINS accounts).

## 3. Phase 3 state — where we are exactly

**The complete engine links: `d2linux` 97.6 MB i386 ELF, ~480 TUs, commit 95e92d4.**
Every module from decompiled source: Storm, Fog (QServer/Excel/Skills/D2QS), D2Hell,
D2Lang, D2Net, D2CMP, D2Common (78), D2Game (113, incl. quests/AI/skills +
VanillaPlusStash/Combat fork TUs), Bnclient (full BNCS), D2Client (full UI), D2gfx/
D2Win/D2Sound/D2Gdi/D2Launch/D2Multi/D2MCPClient/D2Direct3D/D2DDraw, the Game exe
module (ApplicationMain), globals.cpp (strong central-data TU), fork diagnostics
(d2_boot.cpp/d2_hangwatch.cpp in-slice; shim_crt's M1 D2BOOT copies removed as
superseded). Codec DLLs (Smack/Bink/IJL) are fail-soft stubs (d2_platform.h spellings).
`--smoke` green (SDL dummy drivers, 3 frames, exit 0).

d2linux's own M-ladder (docs/linux-port.md): M0 ✓ → M1 ✓ → M2 ✓ → **M3 playable
offline ← our server track goes here first** → M4 codecs (stubbed) → M5 networking.

## 3.5 P3.4c-2 DONE (commit 9efa1da) — the server runs

`d2linux --server --game-dir=server-data --server-name=NAME` boots the REAL
fAPPMODE_client_ReturnAppMode chain (window created first, dummy video driver) through
LoadDataForGame → LNG → UI_Init → strings → TXT tables → mode loop →
NET_QServer_StartServer (mode 5), then returns sentinel **100** to RunServer, which
ticks the cooperative trio forever: `D2HANGWATCH_Heartbeat();
NET_D2GS_SERVER_HandleAnyIncomingPacket(); if (SrvProcessAllGames(1))
QSERVER_DispatchAndCleanup(nullptr,0); Sleep(10);` — steady state printed as
`QSERVER running=1 on :4000 (game 'NAME')`. VERIFIED: smoke green; process stable;
`LISTEN 0.0.0.0:4000`; a TCP connect + 0x01 probe byte is accepted and survived.

**The boot-killer ledger (each was its own bug, all stacked):**
1. --server dispatched before SDL setup → no dummy driver → shim CreateWindowExA failed.
   Fix: main() forces SDL_VIDEODRIVER/AUDIODRIVER=dummy for --server.
2. Tracked-overflow (Fog overflow blocks) redesigned as ONE global registry in
   Memory.cpp (8-byte header {pNext,pOwner}, bucket base%0x3ff, one pthread_once CS).
   The per-manager chains nested manager locks (ABBA deadlock with the qserver threads)
   and the cross-manager relink freed through a dangling old node after every moving
   realloc — THE heap smasher behind the whole "nondeterministic TreasureClassEx crash"
   frontier ("smallbin double linked list corrupted").
3. RaiseException no-ops 0x406d1388 (MSVC thread-name raise): the PE debugger swallows
   it first-chance; ours dispatched it to Fog's crash-dump thread →
   UnhandledExceptionFilter → DumpLog → TerminateProcess(255) — the "silent exit(-1)"
   under gdb (catch syscall exit_group was the tool that named it; `break exit` does
   NOT catch the _exit path).
4. CreateDIBSection sized rows the PE GDI way (stride=((w*bpp+31)/32)*4) — the old
   w*h*bpp/8 overran per row under the font/palette writers (heap wrecked during
   UI_Init).
5. SMemAlloc/SMemHeapAlloc zero-fill on linux — the PE arena is VirtualAlloc-backed
   (fresh pages zero); TSGrowableArray bucket growth ran TSList walks over malloc
   garbage (gCelCmpCacheHandler static-init SEGV).
6. VirtualAlloc's low cursor seeds from `sbrk(0)` + 64MB — the fixed 0x58000000 seed
   landed INSIDE the grown brk heap; 64 NOREPLACE retries burned 4MB, then the fallback
   handed out >2GB arenas where Storm's ~(ptr) terminators read POSITIVE and every walk
   ran off. (ASan lesson: its global placement + PIE base break the encoding too — the
   ASan build needs `-Wl,--image-base=0x40000000` to stay out of the shadow AND below
   2GB; build dir build-i386-asan kept for future hunts.)
7. QServer socket primitives (bind/listen/accept) go through raw syscalls — the ::bind
   extern-C reference linked to a LOCAL self-recursive thunk (api-header winsock-shape
   declaration merged with the libc symbol) → infinite recursion at the first bind.
   accept uses accept4(0) (no SYS_accept on i386).
8. d2_tid_of tags handle species: CreateThread returns D2Thread* ('THR ' tag);
   OpenThread returns the NUMERIC TID. SuspendThread/ResumeThread no longer deref tids
   (the hangwatch's first dump against qserver threads SEGV'd).
9. fAPPMODE_client headless sentinel: once gbQServerRunning, return 100 — the mode
   loop's next stop is the CLIENT's game entry (0x6C save upload needs a local
   character save; a realm GS has none — realmd supplies characters via the protocol,
   P3.5). Draw_UI_LoadGame tolerates a missing Loadingscreen.dc6 headlessly (the
   minimal MPQ set has no UI art — the PE halts there).

Diagnostics kept: TerminateProcess stderr backtrace dump, OutOfMemoryHandler stderr,
Enter/LeaveCriticalSection rc+mutex-words on failure, main() line-buffered stdout,
fAPPMODE stage + mode-loop marks, CompileTxt per-table trail (bUseTxt=0 on this boot —
marks live in the lower path), mcheck probe point in main() (TEMP, remove when the
hunt is over), hangwatch armed in RunServer + heartbeat in the tick loop.

## 4. NEXT STEP (P3.5): the realm redis protocol

Goal: realmd places games on the d2linux server via redis — the gs-native fleet/queue
flow, now bound to this engine's QServer.

**The contract (read these first, all under `~/workspace/d2-private-server/d2-dedicated-server/`):**
- `packages/realm-proto/protocol.zig` — the BINARY packets that ride the redis keys:
  Header {u16 size, u16 type, u32 seq} (8 bytes) + CreateGameReq(0x20){4 flag bytes,
  name\0, password\0, desc\0} / JoinGameReq(0x21) / CreateGameReply{result u32, gameid
  u32} / JoinGameReply{...} / AddrInfo{maxgame,gsid,ip[4],port} / UpdateGameInfo.
  CREATE_OK=0 FAILED=1 NAME_TAKEN=2 SERVER_FULL=3; GAMEINFO_UPDATE=0 ENTER=1 LEAVE=2
  PRESENT=3.
- `apps/d2gs-native/store.zig` — the redis verbs (RESP): `ping`; `putHeartbeat` =
  SET `realmd:gs:<gsid>` (info string incl `v=1.14d`) EX 90 + SADD `realmd:gs <gsid>`;
  `popRequest` = LPOP `realmd:gsq:<gsid>` (raw packet bytes); `putReply` = SET
  `realmd:gsreply:<seq>` EX 30; `pushEvent` = RPUSH `realmd:gsev` (cap 4096) EX 3600.
- `apps/d2gs-native/realm.zig` — the GS-side loop (thread(): ping→publish→drain up to
  8 requests→sleep 20ms; onCreateGame arms the request and the TICK THREAD performs the
  engine call, then putReply keyed by the REQUEST's seq; announceBoot pushes AddrInfo).

**The engine side is EASIER here than in gs-native**: the Mach-O needed raw addresses
(game_create=0x1ac3f3 etc.); our binary links the REAL decompiled equivalents —
grep Source/D2Game for GAME_CreateGame (the 0x67 handler fn), SERVER_IsTokenValid,
the game-from-id/unlock pair QSERVER_DispatchAndCleanup uses, CleanUpClient,
FindPlayerByName. The seat table (gs_seats.zig) exists here as the engine's own
client tables.

**Implementation shape for d2linux:**
- `platform/linux/d2_linux_realm.cpp` + `.h`: a minimal RESP client (parse the 3
  simple reply types: +OK/-err/:int/$bulk/*array — no deps, plain sockets), the store
  verbs above, and the realm thread. Config: --realm-store=host:port (default
  192.168.0.15:6379), --realm-ip=<advertised IP> (NEVER 127.0.0.1 — the memory rule),
  --realm-port=4000, gsid derived like gs-native (hostname hash).
- onCreateGame: parse the req, call the engine's game-create with the realm's
  name/password/desc/flags (null client is survivable — gs-native proved which uses
  need guarding), run the create SYNCHRONOUSLY from the realm thread (our tick loop is
  the same thread in d2linux — serialize by calling create INSIDE the tick loop
  iteration: arm a pending-create the tick loop performs, reply when done — mirror
  realm.zig's req_pending/req_done handshake), putReply.
- onJoinGame: seat the character — the GAMELOGON path (chardb place equivalent: realmd
  sends the .d2s bytes? read fleet.zig notifyJoin + store.zig for the join payload;
  gs-native chardb.zig is the wire shape).
- Events: GAMEINFO_ENTER/LEAVE from the engine's enter/leave paths (hook where the
  0x6A/0x6B notifications run) + PRESENT periodic.
- Wire the realm thread into RunServer's steady state (spawn one pthread alongside the
  tick loop, or poll inside the tick loop every iteration — the tick loop sleeps 10ms,
  realm.zig polls 20ms — simplest: drain the queue inside the tick loop every ~20ms).

**UPDATE (commit bc2e612 — the load chain runs; refusals are test-data):**
CalculateGetFlags demystified: it returns 0x1a for a non-SP game whose client
save is not newer than the store copy; ParseHeaderAndCreateUnit returns that,
LoadModern maps it via gdwPlayerSaveVersion[] (idx 26 -> 0x19 = "reason 25").
Fixes: epoch DB filetime (client save always newer); realm games created
NON-ladder (eGameType SINGLEPLAYER) so ordinary realm chars are admitted.
With a fresh account (p3test/p3test) + fresh 335-byte expansion save the
chain runs: CalcFlags passes, ParseHeader returns 2 (save status bit 1 ->
CreateNewCharacter), load proceeds. Remaining refusals (9/14) are the test
save's expansion/ladder bits vs the game — DATA, not engine. A real D2VP
client's proper ladder expansion char carries the right bits. The engine
side of P3.5 is DONE; what's left is a real-client verification (P3.7) with
a proper char, and the realm-side seat/save fencing (rung 2 polish).

**UPDATE (the edge-rewrite gate):** the full arm64 trace + the working client
log (user-provided) show the flow: create reply token -> client dials the
EDGE (joingame reply GS IP = the edge) -> edge rewrites the GAMELOGON
token at wire offset 5 to the gameid -> splices to the GS. Our GS sees
the UN-REWRITTEN large realm token (SrvJoinAct token 116648352) and
FindAndLockGame's Ptr collides on a wrong game. The realmd join reply
advertises the edge (advertised_ip = REALMD_GAME_ADDR) with no port (the
client uses REALMD_GAME_PORT) — correct. The edge dials the route's
gs_ip:gs_port (the GS's :4010) and replays the rewritten first packet —
but the GS sees the original. The edge's replay is the last gate: debug
apps/realmd/gameedge.zig's splice (the replay write or the dial). The
engine side is DONE: the create files table[token] = the hash-key
sentinel (the arm64's setEngineSlot), the gameid = the server token, the
side map + global fallback cover SrvJoinAct. Once the edge's rewrite
arrives, SrvJoinGame resolves the game and the load runs (the store save
is fetched, 335 bytes, CLIENT_AccumulateSaveData).

**STATE (2026-11-28, session 2 — the realm loop is CLOSED; the seat is confirmed):**
the LoadCharacter frontier is gone (the boot trail runs to `client state 3 -> 4` and the
game ticks). What was left was the LAST link: the engine never told realmd that anybody
had arrived, so realmd's short seat lease expired every join and logged
`game N: 1 join(s) never reached the game server, seat(s) released` — the player was
locked out of their own character for the rest of the session. Fixed in
`platform/linux/d2_linux_realm.cpp` (P3.5 rung 3, "gameinfo events"):

- `RealmReportGames()` runs from `RealmPump` EVERY tick (not only when a create is
  armed) and walks the games this client created (`g_trackedGames`, remembered at
  create). For each it resolves the live game with `QSERVER_GetGameByEngineToken`,
  takes the game's own critical section, and reads the client list.
- The reported population is the number of clients with a CHARACTER NAME, not
  `nClientsCount`: a realm game is created with a null client and the engine still
  files a player record for it (gs-native's `holdOne` waits for a real GAMELOGON for
  the same reason), so the raw field reads 1 forever on an empty game.
- `GAMEINFO_ENTER` (flag 1) carries charname + account + level + class so realmd
  `confirmGameChar`s the seat; a count with nobody in the world yet sends
  `GAMEINFO_UPDATE` (flag 0) with an empty name. The change test includes the
  in-world flag, because a client reaches `ConnectionState 4` a few ticks AFTER the
  count first moves — without that the ENTER was never sent and the seat still
  expired.
- The snapshot is taken under the game lock and the redis `RPUSH` happens AFTER
  `LeaveCriticalSection` — holding the game lock across a socket round-trip would
  stall the world loop (the first version deadlocked/queued that way).

**Two real bugs found on the way (both pre-existing, both silent):**
1. `PushEvent` sent `"RPUSH"` with `sizeof`-style length **4** — the command went out
   as `RPUS` and redis answered `-ERR unknown command 'RPUS'`. Every realm event
   (addrinfo, closegame, gameinfo) had been silently dropped since P3.5 began.
   `RedisCmdLocked` now keeps the server's error text in `g_redisErr` so the next
   one is visible instead of an empty string.
2. `QSERVER_GetGameByEngineToken` returns the game **UNLOCKED** (it is the
   create-side resolver, unlike `QSERVER_FindAndLockGame`) — the first report
   version called `Unlock` on it and the engine's `LeaveCriticalSection` aborted the
   process. Take `pGame->lpCriticalSection` explicitly.

**VERIFIED (2026-11-28):** clean redis + realmd restart, fresh account, one
`stress-e2e` round: `gameinfo ENTER token=1 players=1 char="ZephyrD" acct="p3z"`,
realmd's `realmd:charlock:<acct>/<char>` TTL sits at ~290s and RENEWS (the 20s lease
sweep), and `grep -c "never reached"` over the realmd log is **0**. `--smoke` green.

**The e2e's own `JOINGAME failed: JoinFailed (create said error creating game)` is
NOT this bug** — `stress-e2e` first plays a readiness probe (`createGame("e2eprobe")`
+ join, main.zig:217) which leaves the character held by that probe game, so the
scored round's create is refused `character 'X' is held by game:1`. It is a
probe/test-harness artifact, not an engine or realm defect; a real client creating a
game with a free character is unaffected. Fix the probe (use a throwaway account, or
leave the probe game) before trusting the e2e's exit code.

**NEXT (P3.7):** a REAL D2VP client on the LAN (.16) through realmd into a d2linux
game, 2 players. The engine side is complete: create, join, char load from the store,
world entry, seat confirmation. Then P3.8 (gamble refresh) and P3.9 (shared stash).

---
**PRIOR STATE (commit e8e540e — the loop runs through char-load):** the local realm
stack
(deploy/compose.yaml+override on THIS host: redis now published on :6379, postgres,
realmd with its edge on :4000 — gs-native ABSENT) + `D2LINUX_GAME_PORT=4010
d2linux --server --realm-store=127.0.0.1:6379 --realm-ip=192.168.0.16 --realm-port=4010`
verifies: fleet membership, create routing to d2linux, NAME_TAKEN, edge splice,
client accept, GAMELOGON accepted (IsValidChecks -> 1 — the realm service table IS
installed via SetupAsBnetServer), JOINGAME allowed, store save fetched
(realmd:char:test:test, 1017 bytes) into CLIENT_AccumulateSaveData, SrvJoinAct ->
LoadCharacter enter. **THE FRONTIER: the LoadCharacter fault** — the boot trail ends
at "join: LoadCharacter enter (clientid 1, fromSave 1)" and the process dies (the
TerminateProcess backtrace ends at the sigreturn frame; get a real bt with gdb:
`gdb -batch` with `handle SIGSEGV stop print` + `run <server args>` + `bt 14`, then
trigger with `stress-e2e --host 127.0.0.1 --bnet-port 6112 --gs-port 4000 --rounds 1
--clients 1 --dwell 3 --account test:test --chars "test:0"`). Clean the realm state
between rounds: del realmd:charlock:* + realmd:game* keys (the leaked seats refuse
creates with "character is held"); note the e2e's charlist requests only 8 — new
chars beyond the oldest-8 window are invisible to it, and D2 names disallow digits
(the charset check rejects P3E-style names — use letter-only).

**Verification (before P3.7):** with the Pi's realm stack UP (192.168.0.15), run
d2linux --server --realm-store=192.168.0.15:6379 --realm-ip=192.168.0.16 → the realmd
admin (:18080) must show the new GS in the fleet; create a game from the real D2VP
client → realmd routes it to gsid(d2linux) → the client's GAMELOGON lands on :4000.

The decomp path to replicate (all functions are IN the linked binary now):
- `Source/D2Client/ClientModeInGame.cpp:868 NET_QServer_StartServer()` — the OBNET_HOST
  branch: `D2Net::Game::Server::QSERVER_CreateAndInit(CONNECTIONTYPE_SERVER,
  GAMETYPE_SINGLEPLAYER_UNCAPPED)` → `NET_SetPlayersCount(8)` →
  `NET_HACK_SetUseQServerHack(0)` → `NET_D2GS_ConnectToServer(...)` →
  `MessageGameLoop(GameLoopFuncInitGame)` →
  `D2Game::GAME::Server::QSERVER_SetGlobalInstance(&gQServerGameState,
  &gInterfaceConfig1)` → `gbQServerRunning = 1` → `QSERVER_InitializeServerState()`
  → wait-for-connection (`CLIENTMODE_WaitForQServerConnection`).
- The server tick (mac-tcpip-host-path doc + QSERVER_CooperativeThreadMain):
  `NET_D2GS_SERVER_HandleAnyIncomingPacket(); if (QSERVER_TickAllGames(1))
  QSERVER_DispatchAndCleanup(0,0); Sleep(10|30);` — the host loop we drive.
- Before any of that the engine needs foundations + data:
  1. Static init pass (D2RunCppStaticInitializers — already runs via the ELF ctor;
     `platform/linux/d2_linux_static_init.cpp` — may need entries for the new TUs'
     StaticInit_* functions, grep them).
  2. MPQs through D2Hell::ARCHIVE_LoadMPQ (the M2 `--mpq-check` flow already opens
     each archive; the server needs the FULL minimal set — d2-dedicated-server's
     `game-data/mac/d2-1.14d-minimal-mac.tgz` is the pinned source, or the user's
     install). Use `--game-dir=PATH` (already implemented).
  3. Txt tables: `TXT_LoadAllTxtTables` (D2Common; the client chain calls it via
     LoadDataForGame → TABLES_LoadStrings). Grep the decomp for the exact name and
     prerequisites (D2Lang strings load first?).
  4. D2Game init: check what `pfModes_EnterGame` (Source/D2Client/GAME/Game/) does
     before the QServer path.
- Implementation shape: extend `platform/linux/d2_linux_main.cpp` with a `--server`
  mode: parse `--server [--game-dir=PATH]`, run foundations + data, then call the
  functions above directly (NO MessageGameLoop/Win32 pump — our own loop calls the
  tick trio), bind/advertise :4000, print a gs-native-style `QSERVER running` banner.
  Keep `--smoke` green (regression gate after every edit).
- **d2gs-native's `apps/d2gs-native/realm.zig` is the behavioral reference** for the
  redis protocol (P3.5): fleet publish (`realmd:gs` set + `realmd:gs:<gsid>` string
  `v=1.14d`), create/join via `realmd:gsq:<gsid>` lists, replies on
  `realmd:gsreply:<seq>`, events on `realmd:gsev`, chardb from PG via realmd's own
  paths. realmd's `apps/realmd/fleet.zig` + `store.zig` are the realm-side contract.
  NOTE: realmd reads gs replies for CREATE/JOIN; the GS must also implement
  JOINGAMEREQ char seating (chardb.place equivalent — d2linux side reads .d2s from
  PG-saved bytes via the store; see gs-native chardb.zig for the wire shape).

## 4.5 P3.7 THE REAL CLIENT IS IN THE WORLD (2026-11-28)

A real D2VP client joins a d2linux-hosted game on 192.168.0.16 and reaches
the world. Two protocol bugs, both invisible to the Zig reference client:

1. **The stream must be UNCOMPRESSED.** `FlushClientPackets` sent with mode
   `'\x01'`, which Huffman-compresses + length-prefixes. The realm edge greets
   `0xAF00` (the uncompressed dialect), so the client frames opcode-first and
   read a compressed size byte as an opcode. Every other SendPacketToClient
   site already used `'\x02'`. This is exactly what the arm64 does —
   `apps/d2gs/runtime/feature/nocompress.zig` patches the same mode gate.
2. **The server must send `0x02` (LoadSuccess) after GameFlags + state.**
   The client will not send JOINGAME until it sees it. The engine sent nothing
   there, so both sides waited: D2VP sat at 0% on "Please Wait" forever.

**How it was found: tcpdump, not decompilation.** Capture the WORKING stack
(Pi) and d2linux side by side and diff the bytes:

    sudo tcpdump -i any -n -s 0 'tcp port 4000' -w /tmp/join.pcap

The working sequence, byte for byte (client -> GS / GS -> client):

    37  68 00000000 5d00 02 0e000000 ... "VTSTech"   GAMELOGON
    10  01 00 04 00 30 00 01 01 00 02             GameFlags, 0x00, 0x02
    13  6d 0a 1353 18 ...                         ping
    33  8f 00 ...                                 HEARTBEAT_PING
     1  6b                                       JOINGAME (1 byte!)
   506+1460+1087+16  59 01 ... "VTSTech"           world

There is NO `0x0b` HandShake before the join — a comment in the reference
client's source says the 1.14d engine "leads with" one, and that is wrong.
The reference client sends 0x6A/0x6B on the state byte regardless, which is
why it passed while the real client hung: **the Zig client is not a fidelity
oracle for the real one.**

**Also fixed: the intermittent dead server.** `QServer98.cpp` set its socket
options with WIN32 constants (SOL_SOCKET=0xffff, SO_REUSEADDR=4); on Linux
those are 1 and 2, so every setsockopt failed silently and SO_REUSEADDR was
never set. bind() then failed whenever the port sat in TIME_WAIT, and the
failure path closed the socket and carried on — the server printed
"QSERVER running" and published itself with nothing listening. Now set with
the Linux values, and a failed bind is fatal. 4/4 rapid restarts bind.

**e2e status:** `stress-e2e` 2 rounds x 1 client is 2/2 clean. Two
CONCURRENT clients still fail round 2 (round 1 passes) — the engine completes
both joins and sends 0x59 to every client, so this is a race in the harness or
the edge, not the join path. Not chased further.

The ladder bit still differs (working server sets it, we clear it by creating
SINGLEPLAYER games) and may matter for some characters.

## 4.6 P3.8 DONE — gamble refresh works (2026-11-29)

A real D2VP client's gamble-window Refresh button re-rolls the stock in place.
Server side is `Source/D2Game/UNIT/VanillaPlusGamble.cpp`, one thin VP hook in
`SCMD_0x38_NpcMenuSelect` and one in `SUNITNPC_ValidateNpcInteraction`, gated
by `[features] gamble_refresh=1`.

**The decisive method: read the CLIENT source.** The user keeps it at
`~/workspace/D2VP-QoL` (Windows x86, R241 = commit 36ae22e). Three rounds of
guessing the packet contract came out wrong; the source settled it in one read:

- The button sends the EXISTING C->S 0x38 NPC Menu Select with the magic params
  dword `0x5246` (`D2VP_GAMBLE_REFRESH_PARAM`). menuId is NOT part of the
  contract — a capture shows 4 for one character and 5 for another.
- Removals/new items are QUEUED through the inventory update list
  (UNITFLAGEX_ITEMINIT / UNITFLAGEX_ISVENDORITEM + UpsertToUpdateList +
  ITEM_EditItemData_eD2ItemCmd) and flushed with
  `SUNITPROXY_SendProxyItemsToClient`. A direct 0x9D parses fine client-side
  but never touches the open gamble panel — which is why items kept
  "only adding".
- The removal flush passes (pGame, pNpc, pPlayer, pClient): sunitproxy.h's
  parameter names are shifted by one, and passing the player makes every packet
  bail out silently.
- ITEM_RemoveItemFromCurrentLocation halts the process on a gamble item
  (ITEMMODE_DeleteItemFromInventory's "not a normal container" error) — never
  use it here.

**Lesson that keeps repeating this phase:** the decompiled server source does
not tell you what a modded client expects, and the Zig reference client is not
a fidelity oracle. When a client-side feature misbehaves, read the client's
own source first.

**Also fixed:** `ALTTOGGLE_BuildIniPath` produced a backslash path that plain
libc fopen cannot resolve, so EVERY d2vp.ini lookup silently used its default.
Normalised to '/'. The shared-stash gate (P3.9) was inert on Linux for the
same reason — it should work now.

## 4.7 P3.9 DONE — shared stash + character saves (2026-11-29)

**CHARACTER SAVES were broken since P3.5** — invisible until someone actually
played, because the realm service table implemented the LOAD half
(fpGetDatabaseCharacter) and never the SAVE half (fpSaveDatabaseCharacter null
= the engine's save-to-realm path was a no-op).

Implementing it surfaced three things:
- SaveToFileBnet's account name is EMPTY for realm clients (CreateClient is
  handed the account before the field is filled), and the callback's 4th
  argument is the CLIENT CONTAINER handle, not a char name. The save resolves
  char+account through a seat table keyed by that container, captured at join
  when the save is delivered.
- The .d2s rides a 2-byte realm packet header. VERIFY THE MAGIC (aa 55 aa 55)
  before storing and REFUSE otherwise: a corrupt save in redis locks the
  character out of the game entirely (the load falls back to a fresh
  character), which is far worse than a lost session. This bit us once — a
  shifted buffer went out and the user's character came back as a fresh level 1.
- gs-native's save upload (polling <save dir><char>.d2s) is kept as a
  second path, but on THIS engine the realm save goes through the callback;
  the poller also refuses non-.d2s files.

SHARED STASH: VPSHARED_IsSinglePlayerGame refused every realm game
(nGameType is a BNet host type, not SGAMETYPE_SINGLEPLAYER) — the toggle was
dead. A realm game hosted by this server (BattleNetServerService installed) is
now accepted alongside offline. Per-account .sss:
_d2vp_shared_<account>.sss, state re-keys at the toggle (a second account
parks the previous account's page and forces a fresh file read).

ALSO: when the engine reaps an empty game, the realm report loop skipped it
WITHOUT sending the roster's GAMEINFO_LEAVEs — charlocks were then held
forever and every later create failed with "error creating game". Fixed: an
unresolvable tracked game flushes its roster as LEAVEs.

## 4.8 P3.9 closed — per-type stash + the stability fixes (2026-11-29)

The shared stash is now **per character type**: `_d2vp_shared_<account>_<type>.sss`
(type = ladder / hardcore / std, from the character-status bits). Four bugs
stacked behind it, each found only by running the real client:

1. **The key was resolved from a unit pointer**, but the save flush runs
   before any unit is linked — the first write of a session went to the
   untyped file and every type read the same stash. Now resolved from the
   GAME's client list (name → realm join table → account, status bits → type).
2. **mkdir**: `SafeCreateDirectoryTree` only splits on `\\` (a `/`-normalised
   path creates nothing) and stops before the final component — every write
   failed ENOENT and the stash never persisted past the session.
3. **Allocator**: stash blocks came from the game's Fog pool, whose address
   space is recycled when a second game is created; a free against a stale
   pool pointer aborted the process. Now the null pool (tracked heap).
4. **Crash-dump thread**: `d2_tid_of` trusted any `'THR '`-tagged pointer; a
   freed-and-reused D2Thread* passed, and tgkill(SIGSTOP) on the garbage tid
   raised SIGSEGV INSIDE the dump thread — a recoverable error became a hard
   exit ("server down for unknown reasons"). Tids are now verified.

Plus: failed bind/listen is fatal (was logged and ignored), and an empty-game
reap flushes its roster as GAMEINFO_LEAVEs (charlocks were held forever).

**How to debug this class of thing:** the real client + the marks. Every fix
above was found by adding a mark, running the client, and reading the value —
not by reading the decompiled source. Budget for that loop.

## 4.9 Field-verified end state (2026-11-30)

All four stash paths are separate and persist across games — std / stdlad /
hc / hclad (ladder and hardcore are independent axes, expansion only) —
confirmed with the real D2VP client. Empty games ARE reaped: the reap had
counted nClientsCount, which includes the null client the engine files for a
realm game, so an empty game read as 1 player and was never collected; it now
counts clients with a character name.

Ladder/non-ladder game visibility is separated (realmd's record carries the
ladder flag from the create request; the ENGINE game stays SINGLEPLAYER with
bit 21 clear — setting it makes CalculateGetFlags refuse the creator's own
join via eGameType). Ladder games are created and entered. Non-ladder
rejoining an existing game no longer hangs at 0%.

REMAINING: d2linux still dies occasionally with NO trace (supervision
restarts it, but the cause is unknown — grab `journalctl -u d2linux -n 60`
right after a death). The service is installed but was started manually last;
`sudo systemctl start d2linux` if it is not active.

## 5. Gotchas that cost time (do not repeat)

- **Elaborated-type in a namespace**: `struct sockaddr` inside `namespace _Wrappers`
  forward-declares a NEW `_Wrappers::sockaddr` — spell `::sockaddr`.
- **Shim statics must be declared before first use** (forward-declare above the user).
- **Namespace open/close balance** when appending to d2_linux_globals_step1.cpp
  (it already has several namespace blocks; count braces).
- **mk-platform-shadow.sh**: never insert an `apply` call mid-way through another
  multi-line `apply`; z-mode for newline-bearing patches; after editing the script
  `rm -f build-i386/platform-shadow/d2_platform.h` or the stale shadow hides changes.
  Current patches: #17 PALETTEENTRY packed-uint32 operator, #18 GetTickCount __stdcall.
- **bash `$RANDOM` re-expands per reference** — passwords/ids diverge. Capture once.
- **Piping build output through `tail` truncates error detail** — tee to a file.
- **d2_platform.h owns codec/COM/time declarations** (extern "C" __stdcall) — conform
  shim definitions to ITS spellings; don't invent new ones. Codec block:
  d2_platform.h ~line 875-895.
- **The tree owns COM shapes**: DirectDraw.h's IDirectDraw1/D2DDObj vtable structs;
  the M2 ddraw shim's D2DDObjFull is {lpVtbl}-headed — pointers cross by cast.
  DirectDrawCreate's ONE declaration = d2_platform.h (GUID*, IDirectDraw1**,
  IUnknown*); the shim + self-test conform to it (see d2_linux_main.cpp's ddObj).
- **IUnknown on linux** = the compat layer's {lpVtbl} body (QueryInterface/AddRef/
  Release fn pointers); D3D cache TUs + DirectDraw.cpp carry guarded VP edits for the
  C++->lpVtbl spelling switch. PE behavior byte-identical.
- **Fork convention**: guarded edits are `// VP-BEGIN [d2linux ...] ... // VP-END`,
  linux-only `#ifdef _WIN32/#else`, PE behavior identical.
- **glibc-fd HANDLE model**: d2_fd_of(HANDLE) resolves fds (0<h<4096); CloseHandle
  closes fds. VirtualAlloc = 64KB-aligned low-cursor mmap (0x58000000 up, below 2GB —
  the TSList signed-pointer encoding fix from Phase 0).
- **Test accounts/chars**: test/test, VTSTech/VTSTech (admin); chars must be
  **non-ladder expansion** to see idle-host games (game lists filter by char type).
- **gs-native chardb seat leak**: leaked seats need `restart gs-native` (Pi gotcha;
  d2linux's own server should implement the reaper instead).
- **Realms**: x86 = 192.168.0.16 (LAN; P3.7 target), Pi = 192.168.0.15 (public).
  Old `realmd-data` docker volume is a previous-era leftover (bnftp dir, not PG).

## 6. Definitions of done

- P3.4c: `d2linux --server` runs, binds :4000, logs `QSERVER running=1`, and a real
  D2VP client through realmd reaches world entry (P3.7 on LAN .16).
- P3.5: realmd places a game on the d2linux server via redis (fleet registered,
  create/join queues answered, replies consumed).
- P3.7: real client in-world on a d2linux-hosted game; 2 players (clientless idle
  host or second client).
- P3.8: a gamble-refresh click from the real client re-rolls vendor stock
  (server-side d2vp.ini `gamble_refresh=1`; R241 vendor ids 0x93/0xc7/0xfe/0x195/
  0x200/0x202; the fork's gamble server logic is in the compiled D2Game TUs).
- P3.9: shared stash per-account on the realm (VanillaPlusStash.cpp native path;
  pools `_d2vp_shared_<account>.sss`; client 0x4F ClickButton handler now native —
  no DLL hook; the old hook's "dispatch struct vs frame" problem does not exist
  in the native build because we're IN D2Game's real context).
- P3.6: the aarch64 build passes the same e2e on the Pi (zig `-Dtarget=aarch64-linux-musl`
  for host tools; the game slice is i386 — check D2LINUX_ARCH handling for a 64-bit
  host + i386 game slice, mirroring the x86_64 CI shape).

## 7. If resuming after a break

1. `cd ~/workspace/d2-private-server/d2vp-qol && git log --oneline | head -3` — verify
   95e92d4 is tip.
2. Rebuild: `cmake --build build-i386 --target d2linux` (config exists).
3. `./build-i386/d2linux --smoke` must be green before any new work.
4. Read §4 and continue with the `--server` mode in d2_linux_main.cpp.
