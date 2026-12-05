# Deploying on a Raspberry Pi (arm64)

The Pi has its own compose and Dockerfiles, in this directory. The linux/amd64
path (`scripts/up.sh` at the repo root) is untouched by any of it.

```bash
sudo apt-get install -y docker.io curl
git clone https://github.com/VTSTech/d2-opensource-server && cd d2-opensource-server
git submodule update --init --recursive          # engine/external/SDL
cp realm/deploy/.env.example realm/deploy/.env   # set D2_LAN_IP to the Pi's LAN IP
export D2_GAME_DATA=/path/to/your/d2-1.14d-install
pi/up.sh
```

`pi/up.sh` is `docker compose -f realm/deploy/compose.yaml -f pi/compose.yaml`
plus a health wait and the account bootstrap. Run the compose line by hand if
you want the raw output.

Real client on the LAN: realm list server = the Pi's LAN IP, ports **6112**
(bnet login) and **4000** (game traffic). Admin/web UI on `:18080`.

## Why the game server is emulated

`realmd` is a static musl binary and builds natively for aarch64 — that half is
at home on the Pi. `d2linux` is not, and the reason is the code rather than the
licence: it is a decompilation of 32-bit x86 `Game.exe`, and its correctness is
load-bearing on 32-bit x86 layout.

- Struct layouts are byte-matched to the original with embedded pointers, so
  LP64 moves every field after the first pointer. `d2_platform.h:756` guards its
  asserts with `sizeof(void*) != 4 ||`, i.e. "only true when pointers are 4
  bytes".
- `wchar_t` is modelled as 16-bit (Windows); aarch64 Linux is 32-bit.
- Storm's TSList encodes its end marker as `~(int)&terminator` and walks with
  *signed* compares, which only works while every pointer is positive — the shim
  therefore carves game heaps below 2 GB (`d2_linux_shim_win32.cpp:268`).
- `Redivivus/d2_link_support.s` is hand-written i386 assembly (`__stdcall` stubs,
  `.long` data symbols).

`-DD2LINUX_ARCH=native` is not a Pi build: it compiles the host skeleton and
shims and **omits all 481 game TUs** by design (`platform/linux/build.cmake:469`),
because they "compile and would corrupt game state". So the i386 slice is the
only server there is, and on an aarch64 kernel it runs under qemu-user.

`pi/Dockerfile` reflects that split:

- **build** — `linux/386` Debian, native i386 gcc, no multilib and no cross
  toolchain. Emulated under binfmt on the Pi, so the first build is slow
  (hundreds of translation units). Two BuildKit cache mounts make rebuilds
  cheap: the build dir lets ninja resume after a failed run, and **ccache**
  (content-keyed, not mtime-keyed) means only changed TUs recompile — the
  `COPY engine/` layer bumps every source mtime, so without ccache a one-line
  change would still rebuild all ~481 TUs.
- **runtime** — the Pi's own arch, with `qemu-user-static` and the i386 loader
  plus the four libraries copied out of the builder. Nothing is staged by hand.

## What to expect

Emulation is the trade: the game loop is a 250 Hz tick on a 32-bit x86 binary
under a user-mode translator, so expect a fraction of native speed. Treat a real
client as the only reliable verdict — `stress-e2e`'s readiness probe is known to
be unreliable under qemu.

If the game server dies at startup, look for `D2CRASH_ReportHalt` in
`pi/up.sh`'s log tail. That is the engine's own handler firing under emulation,
not a realm fault; the realm half is native and will still be up.

## Faster alternative

The emulated engine build is the one slow step. If it hurts, build the `build`
stage once on any amd64 machine and publish it as a release image, then have the
Pi's runtime stage consume that instead. The runtime stage is a normal arm64
image and needs no emulation to pull or run.
