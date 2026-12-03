# Handoff — Pi (arm64) deployment of d2-opensource-server

Written 2026-12-01. For whoever picks this up next.

## TL;DR

**There are two engines in this workspace, and the working Pi realm does NOT use d2linux.**

- `d2-server-arm64` / `d2-private-server` — **WORKS on the Pi.** Game server is `gs-native`,
  which maps and executes 1.14d's **own i386 Mach-O** (`DiabloII_macho`). The original
  engine's data-table loader is correct by construction. Pi bundle:
  `d2-private-server/d2-priv-pi.zip` → `pi-bundle/images/deploy-gs-native-pi.tar.gz`.
- `d2-opensource-server` (this repo) — the **decompiled** `d2linux` reimplementation. Its
  `CompileTxt` has a genuine bug that qemu exposes. This is the hard track.

If the goal is a working Pi realm, deploy the gs-native/Mach-O bundle. If the goal is
specifically the open-source d2linux engine, the `CompileTxt` bug must be fixed here.

The realm half (realmd/redis/postgres) is **done and running natively on the Pi**.
The game server (`d2linux`, an i386 ELF) **builds and starts under qemu-user but
crashes during startup**. Two distinct crashes were found; both have patches
written but the latest build has not been re-tested. The prime remaining suspect
is **game data version** (Pi has 1.13d MPQs, engine is a 1.14d decompilation).

### UPDATE 2026-12-01 (validated on x86 .16, no Pi needed)

**The 1.14d data is the fix.** Built `d2linux` natively on the x86 box
(`cmake -S engine -B engine/build-i386 -G Ninja -DD2LINUX_ARCH=i386
-DSDL_UNIX_CONSOLE_BUILD=ON -DSDL_X11=OFF -DSDL_WAYLAND=OFF` →
`cmake --build engine/build-i386 --target d2linux`, ~2 min) and ran it against
the 1.14d MPQs in `~/workspace/D2_MPQ`:

```
d2linux: game 'debug' on :4000
appmode-client: TXT tables done        ← CompileTxt completed, no halt
server: QSERVER running=1 on :4000 — tick loop
realm: thread up
```

No `d2crash-*.txt`, no `ERROR_UnrecoverableInternalError_Halt`, no `abort`.
The server reached the tick loop and stayed up. **Conclusion: the `CompileTxt`
halt was the 1.13d MPQs, exactly as suspected. The engine patches (Fog log-dir
backslash + NULL guards) are also in this build and did not regress anything.**

**Do this on the Pi, in order — no engine rebuild required:**
1. Copy the 1.14d MPQs over the 1.13d set (data only, no rebuild):
   `scp vtstech@192.168.0.16:'/home/vtstech/workspace/D2_MPQ/*.mpq' ~/d2-install/`
2. `git pull` on the Pi so the two engine patches + realm Dockerfile chmod are in
   the tree (the *current* Pi image already has them; a rebuild is only needed if
   the Pi's checkout predates them).
3. `./pi/up.sh` — the engine stage is cached, so this is fast unless the source
   changed. Watch for `TXT tables done` and the container staying in `docker ps`.

**Fast loop for any future engine change (do NOT pay 1.8 h on the Pi):**
build + smoke on x86 `.16` (2 min), then `docker save`/release-image the build
stage and have the Pi's runtime stage pull it. See "Reduce the 2-hour loop" below.
The x86 box is now the place to reproduce and validate; the Pi is deploy-only.

### STILL BROKEN after the 1.14d data copy (2026-12-01, driven over SSH)

Copied the 1.14d MPQs to the Pi (`~/d2-install`, mounted `/game:ro`, all 10
MPQs present, `d2data.mpq`=267,642,202), `git pull`ed `main` (c2e8a45, both
engine patches present), ran `./pi/up.sh`. **d2linux still exits 255**, but the
crash changed character:

```
d2linux: game 'pi' on :4000
d2linux: D2CRASH_ReportHalt line=2279 addr=0x40223ba0 - halting
  #11 abort+0xed
  #13 ERROR_UnrecoverableInternalError_Halt
  #14 CompileTxt+0x31f            ← abort, NOT the load-fail exit(-1) path
```

This is **not** the old load-fail halt (`CompileTxt+0x8c2` → `exit(-1)`). It is
`abort()` (SIGABRT) from inside `CompileTxt` — i.e. glibc malloc detecting a
heap smash, caught by the engine's SIGABRT handler. The `[d2linux P3.4c]` comment
in `DataTbls.cpp:694` predicted exactly this: *"a heap smash during table load
shows up as a malloc abort on a LATER table."*

**x86 control (same 1.14d data, `MALLOC_CHECK_=3`):** clean tick loop, no abort.
So the x86 heap is intact — **the corruption is qemu-user-specific** (qemu 7.2.22
in the Pi image). The data copy was necessary but not sufficient.

**Next diagnostic (cheap, no Pi rebuild):** make the `CompileTxt` per-table
stderr trail survive the abort so it names the last clean table. The trail
(`DataTbls.cpp:697`) is `fprintf(stderr)` + `fflush`, but the SIGABRT handler
re-aborts before the pipe reader sees it. Options: (a) run d2linux on the Pi
host natively under qemu with stderr to a *file* (not a pipe) so the flush
lands, or (b) `setvbuf(stderr, NULL, _IONBF, 0)` at startup. The last
`CompileTxt '<table>' rows=… stride=…` line before the abort is the table whose
parse smashed the heap.

### qemu 10.0 (trixie) still crashes — NOT a qemu bug (2026-12-01)

Built a runtime-only image on the Pi with Debian trixie's qemu-user-static
(**10.0.13**) carrying the same bookworm binary + sysroot. d2linux still
crashes, but with a **different** signal: SIGSEGV (exit 139) instead of SIGABRT.
So the qemu version changes the symptom but does not fix it — this is a **genuine
engine bug in the data-table load path** that qemu's memory model exposes, not a
qemu defect. (Newer-qemu hypothesis ruled out.)

### ROOT CAUSE FOUND: qemu fails to open compcode.bin from the MPQ (2026-12-01)

Built a **bookworm i386** binary (glibc 2.34 — runs on the Pi's 2.36 sysroot;
the x86-native binary needs 2.43 and will NOT load on the Pi). With
`LoadDataTables` + `CompileTxt` traces:

- **x86 native, 1.14d data:** all **77** `LoadDataTables '<path>.bin' -> <ptr>`
  succeed (compcode.bin, itemtypes.bin, …). Clean tick loop.
- **Pi (qemu 7.2), same data:** `LoadDataTables 'DATA\GLOBAL\EXCEL\compcode.bin'`
  returns **NULL** → `CompileTxt` halts at `ERROR_UnrecoverableInternalError_Halt(0x8e7)`
  (`DataTbls.cpp:742`) → `abort`. The `.bin` files ARE in the MPQ (x86 reads them);
  the Pi's qemu fails to open the first one.

So it is **not** a data-version problem and **not** a table-parse bug — it is
qemu-user failing the Storm MPQ `SFileOpenFile` for `compcode.bin`. The forced
`.bin` path (`D2LINUX_USE_BIN=1`) fails at the `.txt` halt `0x8c2` instead, i.e.
both extensions fail on the Pi.

**Precise mechanism (traced):** `compcode.bin` lives in **`patch_d2.mpq`**
(htSize=16384). x86 opens patch_d2.mpq and finds it (slot match `hA=d236f451`).
The **Pi's `patch_d2.mpq` fails to load** (`MPQ load: … patch_d2=(nil)`), so the
search falls through to d2exp.mpq (htSize=65536) where the full-path hash
`2b954c7e` hits an empty slot → `lastError=2` (FILE_NOT_FOUND) → NULL → halt.
The Pi's archive list has 4 archives (d2data, d2sfx, d2speech, d2exp); x86 has 5
(+ patch_d2). The fault is in `SFileOpenArchive` / `SFILE_s_OpenArchive`

### FIX CONFIRMED: case-sensitive filename (2026-12-01)

**The root cause is a case mismatch, not a qemu bug.** The engine opens
`patch_d2.mpq` (lowercase), but the Pi's file was `Patch_D2.mpq` (capital P).
Linux `open()` (via `d2_posix_path`) is case-sensitive, so the open failed silently
and `patch_d2` never loaded. Renaming `Patch_D2.mpq` → `patch_d2.mpq` fixes it:

```
# on the Pi
cd ~/d2-install && cp Patch_D2.mpq patch_d2.mpq   # (or mv)
```

After the rename, the debug-container test showed:
- `MPQ load: … patch_d2=0x...` (success, htSize=16384)
- `LoadDataTables 'DATA\GLOBAL\EXCEL\compcode.bin' -> 0x...` (success)
- `QSERVER running=1 on :4000 (game 'pi')` — **no crash, server running**

This is a **one-line data fix, no engine rebuild needed**. The `d2_posix_path`
case-sensitivity is the reason x86 (case-insensitive `CreateFileA` shim) worked
but the Pi (real `open()`) failed. The bookworm/`SFILE_s_OpenArchive` investigation
was a red herring — the archive-open path was fine; the file just wasn't found.
(line ~5394) for patch_d2.mpq under qemu — likely the 0x1000 scan-buffer read or
header/offset arithmetic. NOT a qemu-version problem (trixie 10.0 still crashes).

### FIX 2: redis hostname rejected (2026-12-01)

After the case fix, the server started (`QSERVER running=1`) but logged
`cannot reach the realm store (redis:6379) — retrying (store-addr-invalid)` and
never registered in the fleet → realmd reported "server down" on game create.
Cause: the engine's `ParseIpv4` (d2_linux_realm.cpp:193) only accepts a **numeric
IPv4**, but `pi/compose.yaml` passed `--realm-store=redis:6379` (hostname).
Fix: `pi/up.sh` now brings redis up first, resolves its container IP
(`docker inspect deploy-redis-1`), and passes `--realm-store=<IP>:6379`.
Verified: `d2linux: published to the realm store gsid=6d0d3b10 192.168.0.15:4010
maxgame=25` and `redis-cli smembers realmd:gs` → `6d0d3b10`. Game create works.

### FIX 3: game port not published (2026-12-01)

After fixes 1+2, the client hung at 0% loading. realmd logged
`game edge: dial GS 192.168.0.15:4010 failed` — the d2linux container listens on
`:4010` internally but `pi/compose.yaml` published **no ports**, so the host's
`:4010` was empty and realmd (dialing the advertised `192.168.0.15:4010`) failed.
Fix: added `ports: ["4010:4010"]` to the d2linux service in `pi/compose.yaml`.
Verified: host `ss -ltn | grep 4010` → listening; realmd `game server 0x... started`.

### FIX 4: postgres volume not mounted — accounts wiped on down/up (2026-12-01)

The `postgres` service in `realm/deploy/compose.yaml` had **no `volumes:` mount**,
so `/var/lib/postgresql/data` was ephemeral and every `down`/`up` re-inited an
empty DB (accounts wiped). Fix: added `pg-data:/var/lib/postgresql/data` and
declared `pg-data:` under `volumes:`. Verified: `docker inspect deploy-postgres-1`
→ `deploy_pg-data -> /var/lib/postgresql/data`. Accounts now persist; only the
first run after this fix needs `bootstrap-accounts.sh` to recreate defaults.

### FIX 5: d2vp.ini missing — shared stash + gamble refresh inert (2026-12-01)

Both features are gated on `d2vp.ini` read from the **exe directory**
(`ALTTOGGLE_BuildIniPath` → `GetModuleFileNameA` → `<exedir>/d2vp.ini`). In the
container the exe is `/d2linux`, so the engine looks for `/d2vp.ini` — which did
not exist, so `GetPrivateProfileIntA` returned the 0 default = inert.
Fix: created `~/d2-install/d2vp.ini` with `shared_stash=1`, `gamble_refresh=1`
(and `portable_save=1`) and mounted it read-only at `/d2vp.ini` in
`pi/compose.yaml`. Verified inside the container: all three keys read back.
`gamble_refresh` is server-side only (not in the client's ini template).

### FIX 7: both features now default ON in the auto-created template (2026-12-01)

`ALTTOGGLE_WriteIniTemplate` (VanillaPlusCore.cpp) wrote every key as `0`, and
`gamble_refresh` was absent from the template entirely. Changed the template so a
freshly auto-created `d2vp.ini` ships `shared_stash=1` and `gamble_refresh=1`
(both documented "Default 1: enabled out of the box"); `gamble_refresh` is now in
the template at all. Verified in the built binary: `strings d2linux | grep -E
'^(shared_stash|gamble_refresh)='` → `shared_stash=1`, `gamble_refresh=1`.
`pi/up.sh` also seeds the same file when missing (CREATE-if-absent, never
overwrites), so a fresh deploy is correct without waiting for the engine rebuild.
NOTE: the engine template change needs a Pi rebuild (~1.8 h) to take effect; the
up.sh seed works immediately.

### FIX 8: public clients got the LAN IP (2026-12-01)

`REALMD_REALM_ADDR` and `REALMD_GAME_ADDR` were hardcoded to `192.168.0.15`, so
only LAN clients could connect. These two are **advertised to clients** (ports
6112 login + 4000 game) — distinct from the internal GS dial. Changed both to
`${D2_PUBLIC_ADDR:-d2vp.vts-tech.org}` in `realm/deploy/compose.yaml`.
`D2_LAN_IP` stays `192.168.0.15` for d2linux's `--realm-ip` (the edge's internal
GS dial at :4010). Verified: realmd `advertising d2vp.vts-tech.org (23.233.37.59):4000`,
d2linux `published ... 192.168.0.15:4010`. Clients only need 6112 + 4000 forwarded;
4010 is internal.

### FIX 9: empty games never left the realm list (2026-12-01)

The engine DOES reap empty games (`Server.cpp:3476` — no real clients for 300 s,
or game frame 1500..7500) and `QSERVER_DestroyGameByToken` calls
`BattleNetServerService->fpCloseGame` to tell realmd. But
`RealmInstallService` (d2_linux_realm.cpp) never assigned `fpCloseGame`, so the
callback was NULL and realmd was never told — the game stayed on the join screen
and in the redis indexes forever. Fix: added `RealmCloseGame(int gameid, int secs)`
sending CLOSEGAME (0x23, `RmCloseGame{h, reserved, gameid}` — matches
packages/realm-proto/protocol.zig) and registered
`g_realmService.fpCloseGame = &RealmCloseGame`. Note the reap is on a 300 s timer,
so a game lingers up to ~5 min after the last player leaves by design.

### FIX 6: shared stash file was ephemeral (2026-12-01)

`portable_save=0` resolves saves to the Saved Games dir under `HOME=/tmp` —
ephemeral, so `_d2vp_shared.sss` (the shared stash) would be wiped every
`down`/`up`, same as accounts were. Fix: `portable_save=1` puts saves at
`<exedir>/save` = `/save`, and `pi/compose.yaml` mounts a `d2vp-save` volume
there. Verified: `deploy_d2vp-save -> /save`.

### Precise state / in-flight debug build

- The Pi's `main` `DataTbls.cpp` is **byte-identical** to local `master` (only a
  trailing newline differs) — the source is the same; the bug is runtime/qemu.
- The crash is a **synchronous `ERROR_Halt` in `CompileTxt+0x31f`** (not a
  heap smash as first thought), before the first table's trail prints. Boot log
  stops at `appmode-client: strings done`; the `before GetLangAbbreviation` /
  `txt: <loader> enter` marks were added to pinpoint it.
- **x86 native (glibc 2.43) cannot run on the Pi** (Pi sysroot is 2.36). A
  bookworm i386 build (glibc 2.36, matches the Pi) is required for the
  instrumented binary to boot there. That build is **~2 h under emulation** and
  is running in the background (`engine/build-bookworm`, container
  `d2build-i386:bookworm` on `.16`). When it finishes: scp
  `engine/build-bookworm/d2linux` to the Pi, `docker build` a debug image
  `FROM deploy-d2linux` + `COPY` it, run with the debug compose override, and
  read the `txt:` / `CompileTxt enter` marks to name the failing loader/table.
- `pi/compose.debug.yaml` (temporary) forces stderr→file + the debug image; do
  not commit it.

## Machines

| | address | user | repo |
|-|-|-|-|
| Pi (arm64) | **192.168.0.15** | vtstech | `~/workspace/d2-opensource-server` |
| x86_64 VM | **192.168.0.16** | vtstech | `/home/vtstech/workspace/d2-opensource-server` |

The Pi is the target. `.16` is the x86 box. **Do not confuse them** — `--realm-ip`
is advertised to clients, so a wrong value sends players to the wrong host.

## What works

- `realmd` + redis + postgres on the Pi, native aarch64. `realmd` is a static musl
  binary; `realm/deploy/compose.arm64.yaml` builds it `aarch64-linux-musl`.
- The engine image builds: `pi/Dockerfile` has a `linux/386` builder stage (native
  i386 gcc, emulated under binfmt) and an arm64 runtime stage carrying the i386
  binary under `qemu-i386 -L /i386-sysroot`.
- Build time is **~1.8 h** for the engine stage on the Pi. Every engine source
  change costs that again — the BuildKit cache mount does **not** make it
  incremental in practice.

## Current failure

`docker ps` shows realmd/postgres/redis only; `deploy-d2linux-1` exits. Last log:

```
d2linux: game dir = /game (registry InstallPath seeded)
d2linux server: driving fAPPMODE_client_ReturnAppMode headless
d2linux server: game 'pi' on :4000
d2linux: TerminateProcess(4294967295) called from: ...
```

Two crashes were seen, in this order:

1. **Fog log writer** — `fwrite` ← `WriteLogFileHeader` ← `FindOrOpenLogFileSlot`
   ← `LOGMANAGER_LogWriterThreadProc`. Cause: the log path is built with Windows
   separators (`Diablo II\GameLogs\`) and `CreateDirectoryA` passed them to
   `mkdir(2)` literally, so the directory never existed, `fopen` returned NULL,
   and `LogManager.cpp:847` never checks it.
2. **`CompileTxt` halt** — `D2Common::DATATBLS::DataTbls::CompileTxt` →
   `ERROR_UnrecoverableInternalError_Halt` → `abort`. Cause: the MPQ tables don't
   match the engine's expectations (see data below).

They raced; which one appeared depended on timing. The last run showed only the
short log, so it is not yet confirmed which one the current binary hits.

## Patches written but NOT yet validated on the Pi

All local, uncommitted. The Pi must `git pull` them.

- `engine/platform/linux/d2_linux_shim_win32.cpp`
  - `CreateDirectoryA` / `RemoveDirectoryA` now route through `d2_posix_path`
    (backslash → slash), with a forward declaration added above first use.
  - Guarded `VP-BEGIN [d2linux log-dir backslash]`.
- `engine/Source/Fog/Src/LogManager.cpp`
  - `WriteLogFileHeader` and `WriteRealmStartupHeader` return early on a NULL
    `FILE*` (`[d2linux log-null]`), so a broken log path cannot kill the server.
- `pi/Dockerfile` — runtime stage: `qemu-i386-static` → `qemu-i386` symlink;
  sysroot laid out as `/i386-sysroot/lib/...` (the loader **must** be at
  `<sysroot>/lib/ld-linux.so.2`, that is the interpreter path in the ELF).
- `pi/compose.yaml` — `HOME: /tmp` for the Fog log tree; `D2_LAN_IP` is now
  required (`${D2_LAN_IP:?...}`) rather than defaulting to `.16`.
- `pi/up.sh`, `scripts/up.sh` — invoke `bootstrap-accounts.sh` via `bash`
  (the exec bit is 0644 in the published repo).
- `scripts/up.sh`, `scripts/d2linux-run.sh`, `realm/deploy/.env.example` —
  removed the `192.168.0.16` fallback.
- `realm/deploy/Dockerfile` — `RUN chmod +x /usr/local/bin/zigbuild` after the
  COPY (the exec bit is lost in the published repo; without it realmd fails with
  `zigbuild: Permission denied`, exit 126). **This one may not have reached the
  remote — check.**

Both engine patches were verified to compile and pass `--smoke` natively on the
x86 box.

## Game data — the prime suspect

| file | Pi `~/d2-install` (from a 1.13d D2GS docker volume) | x86 `~/workspace/D2_MPQ` (1.14d) |
|-|-|-|
| d2data.mpq | 256,225,123 | 267,642,202 |
| d2sfx.mpq | 51,913,383 | 55,321,534 |
| d2char.mpq | **absent** | 269,965,091 |
| D2xMusic/D2xVideo | absent | present |

The startup gate (`D2WinArchive.cpp:171`) needs `d2data`, `d2sfx`, `d2speech`,
`d2exp` (+ `patch_d2`) — the Pi has those. `d2char` is not gated but is missing.

Copy the 1.14d set to the Pi (no rebuild needed, data only):

```bash
# on the Pi
scp vtstech@192.168.0.16:'/home/vtstech/workspace/D2_MPQ/*.mpq' ~/d2-install/
ls -la ~/d2-install/          # want d2char.mpq, d2data.mpq = 267,642,202
./pi/up.sh
```

## Next steps, in order

1. **Copy the 1.14d MPQs to the Pi** (above). This alone may fix `CompileTxt`.
2. `git pull` on the Pi so the two engine patches are in the build.
3. `./pi/up.sh` (~1.8 h). Watch for `published to the realm store gsid=...` and
   the container staying in `docker ps`.
4. If it still crashes, get the message. The Fog log and the `d2crash-*.txt`
   report are both unreliable in the container. Run natively on the x86 box
   against the Pi's data instead, where the report is written next to the binary:

   ```bash
   # on the x86 box, with the 1.14d data
   D2LINUX_GAME_PORT=4010 ./engine/build-i386/d2linux --server \
     --game-dir=/home/vtstech/workspace/D2_MPQ --server-name=debug \
     --realm-store=127.0.0.1:6379 --realm-ip=192.168.0.15 --realm-port=4010
   # then: cat engine/build-i386/d2crash-*.txt
   ```

   (Needs a local redis on `.16`, or point `--realm-store` at the Pi's redis
   with `ports: ["6379:6379"]` published.)

## Reduce the 2-hour loop

Each engine change costs ~1.8 h on the Pi. Build the `build` stage once on the
x86 box (~2 min native) and publish it as a release image; the Pi's runtime stage
then only pulls. This is the single biggest quality-of-life fix left.

## Repo state / gotchas

- Local `master` (709c696) and remote `main` are **unrelated histories** (no
  common ancestor). Do not force-push local over remote; apply changes on top of
  a fresh clone of `main`.
- The published repo has exec bits as `100644` on scripts that must be run
  directly (`zigbuild.sh`, `pi/up.sh`, `scripts/*.sh`). `git ls-files -s` should
  show `100755`.
- The published `main` has no `.gitmodules` and no SDL gitlink, so
  `git submodule update --init` does nothing; `pi/Dockerfile` fetches SDL
  `release-3.4.18` itself as a fallback.
- `docs/UPSTREAMS.md` is stale (still describes `gs-native` and a
  `dockerfile-arm64+localdata.patch` that no longer exist).
- `handoff.md` at the repo root is the previous session's handoff (repo hygiene),
  not this one.

## Useful commands

```bash
# Pi: build + run
cd ~/workspace/d2-opensource-server && ./pi/up.sh

# Pi: what the game server is doing
docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml logs --tail 40 d2linux
docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml ps -a

# Pi: is it in the fleet?
docker exec deploy-redis-1 redis-cli smembers realmd:gs

# Pi: i386 runtime layout inside the image
docker run --rm --platform=linux/arm64 deploy-d2linux sh -c 'find /i386-sysroot -type f'
```