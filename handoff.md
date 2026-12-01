# Handoff — next session

Open-source Diablo II realm: **d2linux** (game server) + **realmd** (login/character DB)
on redis + PostgreSQL. Native Linux, no Wine.

## Layout

```
engine/        d2linux — the game server (C++; builds an i386 game slice + native host)
realm/         realmd + the redis/postgres compose stack (Zig)
scripts/       up.sh (bring the realm up), d2linux supervision
docs/          the current handoff (HANDOFF-P3.md) + phase history
```

Blizzard game data is **not** in the repo. Point `D2_GAME_DATA` at a 1.14d install
(defaults to `~/workspace/D2_MPQ`). The realm's `game-data/` is likewise external.

## Build (not done yet — do this first)

```bash
# engine (d2linux) — configure WITHOUT a CMAKE_BUILD_TYPE
cmake -S engine -B engine/build-i386 -G Ninja -DD2LINUX_ARCH=i386
cmake --build engine/build-i386 --target d2linux
./engine/build-i386/d2linux --smoke        # must pass

# realm (realmd)
cd realm
zig build realmd-bin                        # only realmd; the wine-era steps are gone
```

Zig 0.16.0 is required (system zig is the wrong version). The pinned toolchain is
at `~/workspace/d2-private-server/toolchain/zig-x86_64-linux-0.16.0/`.

`external/SDL` is a git submodule — `git submodule update --init --recursive`
before building the engine.

## Bring it up

```bash
./scripts/up.sh
```

Starts realmd/redis/postgres via compose, waits for health, then starts d2linux
against the realm store. Supervision (optional):

```bash
sudo ./engine/tools/install-d2linux.sh
systemctl status d2linux
journalctl -u d2linux -f
```

## What changed this session (repo hygiene)

- Removed the wine-era game server apps (`apps/d2gs`, `apps/d2gs-native`) and
  their build steps, the `dbghelp`/`d2gs`/`d2net` injected DLLs, the
  `d2host`/`d2fog` steps, and the `macho`/`darwin` packages — d2linux replaced
  all of it. `realmd`, `d2ingress`, the probes and `gamestress` remain.
- `fastcall.zig` moved to `packages/d2engine/` (it was under apps/d2gs).
- Deleted 444 `.map` files (ghidra analysis metadata, not build inputs).
- Untracked the vendored `external/SDL` (submodule) and `realm/zig-pkg/`
  (extracted dependencies).
- `build.zig` parses clean (`zig build --help`); **the build itself has not
  been run** — do that first and fix any fallout.

## Open items

1. **d2linux dies occasionally with NO trace.** Supervision restarts it, but the
   cause is unknown. Right after a death: `journalctl -u d2linux -n 60` — the
   backtrace lands there. This is the top stability item.
2. **Verify the realm build** after the d2gs removal (`zig build realmd-bin`).
3. `stress-e2e` 2-client round-2 race (harness/edge, low priority).
4. Ladder bit: the working server sets it in realmd's record only; the engine
    game stays SINGLEPLAYER (setting it breaks entry via eGameType/CalculateGetFlags).
    Ladder/non-ladder visibility works; don't "fix" this by setting the engine bit.

## Field-proven

Real D2VP 1.14d client: in-world play, gamble refresh (third button), per-account
shared stash with four paths (std / stdlad / hc / hclad), ladder and non-ladder
separation with playable ladder games, character save/load, empty-game reaping.

See `docs/HANDOFF-P3.md` for the full detail.