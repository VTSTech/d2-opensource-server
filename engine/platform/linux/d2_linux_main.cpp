// d2linux - native Linux host, milestone 0 scaffold (branch `linux`).
//
// What this binary IS: the SDL3 host skeleton of the native-Linux port -
// window + renderer + 8-bit palettized presentation + audio device stream,
// with a headless --smoke self-test (SDL dummy drivers, exit code 0) that CI
// runs. What it is NOT: the game. The decompiled game logic is not compiled
// here yet; the port plan, shim inventory and milestone ladder are in
// docs/linux-port.md. The Windows PE line (d2.exe) is untouched and remains
// the shipped artifact on main.
//
// Design anchor (docs/linux-port.md): the game renders 8-bit palettized
// frames and its lighting lives in palette ramps, so the host presents one
// INDEX8 surface through one streaming texture - the DirectDraw shim in M2
// drives exactly this path with the game's own frames.
//
// Failures carry their own evidence (the -m32-gate philosophy at runtime):
// a video-less run prints which backends THIS binary carries, what the
// session offers, and the fix that follows - --list-video prints the same
// report without running.
#include <SDL3/SDL.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <unistd.h>  // chdir/getcwd (the --game-dir seed + the module-dir fallback)
#ifndef _WIN32
#include <mcheck.h>  // [d2linux P3.4c TEMP] heap-smash hunt (remove when found)
#endif

#include "d2_linux.h"
#include "d2_linux_video.h"
#include "d2_linux_audio.h"
#include "d2_linux_shim_ddraw.h"   // [d2linux M2 round 2] the COM shapes the
                                    // self-test drives (and the game will)
#include "D2Client/Message.h"   // [d2linux M2] the GAME's tagMSG — the self-test
                                // fills the exact type the boot-chain pumps use
#ifdef D2LINUX_HAS_GAME_SLICE
// [d2linux M2 round 3] the MPQ probe drives the GAME's own archive layer
// (D2Hell::ARCHIVE_LoadMPQ -> vendored Storm SFileOpenArchive) and reads a
// fixture file back through SFileOpenFileEx/SFileReadFile — the whole
// Storm/MPQ routing rung, end to end, in CI and on the owner's box.
#include "D2Hell/D2Hell.h"
#include "Fog/Fog.h"
#include "Fog/Memory.h"
#include "Fog/Source/SFile.h"
#include "Fog/Src/AsyncData.h"
#include "Fog/Src/ErrorManager.h"
#include "SFile.h"
#include "Storm/D2ArchiveStrc.h"
#include "D2Win/Src/D2WinArchive.h"
#include "D2Win/D2GFX.h"
#include "D2Win/Src/D2WinMain.h"
#include "D2gfx/D2GFX.h"
#include "D2Win/Src/D2WinMain.h"
#include "D2Lang/StrTable/strtable.h"
#include "D2Client/Lng.h"
#include "D2Common/DATATBLS/DataTbls.h"
#include "D2Client/ClientModeInGame.h"
#include "D2Client/GAME/Game/Game.h"
#include "D2Client/D2IniConfigStrc.h"
#include "D2Net/Game/Server.h"
#include "D2Net/SRC/Client.h"
#include "D2Game/GAME/Server.h"
#include "Game/Main.h"
#include "Redivivus/d2_boot.h"
#include "Redivivus/d2_hangwatch.h"
#include "d2_linux_realm.h"
#include <initializer_list>
#endif

namespace d2linux {
namespace {

const char* EnvOr(const char* name, const char* fallback) {
    const char* v = SDL_getenv(name);
    return (v && *v) ? v : fallback;
}

// True when the kernel self-identifies as WSL - the display advice differs
// (Windows 11 WSLg provides the session; plain WSL2 needs an X server on the
// Windows side with DISPLAY set).
bool RunningUnderWSL() {
    FILE* f = std::fopen("/proc/sys/kernel/osrelease", "r");
    if (!f) {
        return false;
    }
    char buf[128] = {0};
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    for (size_t i = 0; i < n; ++i) {
        if (buf[i] >= 'A' && buf[i] <= 'Z') {
            buf[i] = static_cast<char>(buf[i] + 32);
        }
    }
    return std::strstr(buf, "microsoft") != nullptr;
}

// The compiled-in driver enumeration is the ground truth about what THIS
// binary can do (SDL_video.h/SDL_audio.h bootstrappers; safe before SDL_Init).
// The vendored SDL builds these to match the dev libraries present at
// configure time - a dummy-only list is a build-time fact, not a runtime one.
void PrintCompiledDrivers() {
    std::printf("  video drivers compiled in:");
    for (int i = 0; i < SDL_GetNumVideoDrivers(); ++i) {
        std::printf(" %s", SDL_GetVideoDriver(i));
    }
    std::printf("\n  audio drivers compiled in:");
    for (int i = 0; i < SDL_GetNumAudioDrivers(); ++i) {
        std::printf(" %s", SDL_GetAudioDriver(i));
    }
    std::printf("\n");
}

bool HasVideoDriver(const char* want) {
    for (int i = 0; i < SDL_GetNumVideoDrivers(); ++i) {
        const char* d = SDL_GetVideoDriver(i);
        if (d && SDL_strcmp(d, want) == 0) {
            return true;
        }
    }
    return false;
}

void PrintSessionEnv() {
    std::printf("  DISPLAY=%s\n", EnvOr("DISPLAY", "(unset)"));
    std::printf("  WAYLAND_DISPLAY=%s\n", EnvOr("WAYLAND_DISPLAY", "(unset)"));
    std::printf("  XDG_SESSION_TYPE=%s\n", EnvOr("XDG_SESSION_TYPE", "(unset)"));
    std::printf("  SDL_VIDEODRIVER=%s\n", EnvOr("SDL_VIDEODRIVER", "(unset)"));
    if (RunningUnderWSL()) {
        std::printf("  note: WSL kernel detected - Windows 11 WSLg provides the display\n"
                    "    session; plain WSL2 needs an X server on Windows with DISPLAY set\n");
    }
}

}  // namespace

// --list-video: the first move for any display problem. Works without
// SDL_Init (bootstrapper enumeration); exit 0.
void PrintVideoReport() {
    std::printf("d2linux video report:\n");
    PrintCompiledDrivers();
    PrintSessionEnv();
}

// The SDL_Init(SDL_INIT_VIDEO) failure verdict: the binary states its own
// evidence (backends, request, session) and the fix that follows from the
// combination - the runtime twin of the -m32 configure gate's verdict.
void PrintVideoVerdict() {
    std::printf("d2linux: SDL_Init(SDL_INIT_VIDEO) failed: %s\n", SDL_GetError());
    std::printf("d2linux video diagnosis:\n");
    PrintCompiledDrivers();
    PrintSessionEnv();

    const bool x11 = HasVideoDriver("x11");
    const bool wayland = HasVideoDriver("wayland");
    const bool kmsdrm = HasVideoDriver("kmsdrm");
    const char* display = EnvOr("DISPLAY", "");
    const char* wl_display = EnvOr("WAYLAND_DISPLAY", "");

    if (!x11 && !wayland && !kmsdrm) {
        std::printf(
            "  verdict: no desktop or console video backend is compiled into this\n"
            "    binary - only SDL's dummy/offscreen test drivers - so it cannot\n"
            "    open a window on ANY machine, desktop or not. A CI artifact is\n"
            "    console-only by design (SDL_X11=OFF SDL_WAYLAND=OFF: no :i386\n"
            "    X11/Wayland dev libraries exist); a local build landing here means\n"
            "    SDL configured without the dev libraries. Fix: install the X11/\n"
            "    Wayland dev set (docs/linux-port.md, Build) and reconfigure on a\n"
            "    FRESH build dir (rm -rf), e.g.:\n"
            "      cmake -S . -B build-native -G Ninja -DD2LINUX_ARCH=native\n");
        return;
    }
    if (!x11 && !wayland) {
        std::printf(
            "  verdict: this binary is KMS/DRM-only - it draws on the Linux console\n"
            "    (a real VT), not inside a desktop session. Run it from a TTY (may\n"
            "    need video-group/root for DRM master), or rebuild with the X11/\n"
            "    Wayland dev set for a desktop window.\n");
        return;
    }
    if (*display == '\0' && *wl_display == '\0') {
        std::printf(
            "  verdict: a desktop backend is compiled in, but this shell has no\n"
            "    display session (DISPLAY/WAYLAND_DISPLAY unset). Run from inside\n"
            "    a desktop session; over SSH use 'ssh -X' (or run it on the\n"
            "    machine's console); on a bare TTY the KMS path needs a\n"
            "    kmsdrm-enabled build: SDL_VIDEODRIVER=kmsdrm ./d2linux\n");
        return;
    }
    std::printf(
        "  verdict: both backend and session exist - force the backend the\n"
        "    session actually runs and compare the error:\n"
        "      SDL_VIDEODRIVER=x11 ./d2linux      (X11 / XWayland sessions)\n"
        "      SDL_VIDEODRIVER=wayland ./d2linux  (native Wayland)\n"
        "    On a Wayland-only session without XWayland the x11 attempt fails\n"
        "    while the wayland attempt connects (GNOME also needs libdecor-0\n"
        "    for decorations).\n");
}

bool ParseArgs(int argc, char** argv, HostOptions* out) {
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (SDL_strcmp(a, "--smoke") == 0) {
            out->smoke = true;
        } else if (SDL_strcmp(a, "--server") == 0) {
            out->server = true;
        } else if (SDL_strncmp(a, "--server-name=", 14) == 0) {
            out->server = true;
            out->server_name = a + 14;
        } else if (SDL_strncmp(a, "--realm-store=", 14) == 0) {
            out->realm_store = a + 14;
        } else if (SDL_strncmp(a, "--realm-ip=", 11) == 0) {
            out->realm_ip = a + 11;
        } else if (SDL_strncmp(a, "--realm-port=", 13) == 0) {
            out->realm_port = SDL_atoi(a + 13);
        } else if (SDL_strncmp(a, "--realm-max-games=", 18) == 0) {
            out->realm_max_games = SDL_atoi(a + 18);
        } else if (SDL_strcmp(a, "--list-video") == 0) {
            out->list_video = true;
        } else if (SDL_strncmp(a, "--game-dir=", 11) == 0) {
            out->game_dir = a + 11;
        } else if (SDL_strcmp(a, "--mpq-check") == 0) {
            out->mpq_check = true;
        } else if (SDL_strncmp(a, "--mpq-check=", 12) == 0) {
            out->mpq_check = true;
            out->game_dir = a + 12;
        } else if (SDL_strcmp(a, "-h") == 0 || SDL_strcmp(a, "--help") == 0) {
            std::printf("usage: d2linux [--smoke] [--server] [--server-name=NAME] [--list-video] [--game-dir=PATH] [--mpq-check=PATH]\n"
                        "  --server        run the realm game server (QServer :4000, no window)\n"
                        "  --server-name=N the hosted game's name (default d2linux)\n"
                        "  --smoke         headless self-test (dummy video/audio, %d frames, exit 0)\n"
                        "  --list-video    print the video/audio drivers compiled into this binary\n"
                        "                  and the display-session environment, then exit\n"
                        "  --game-dir=PATH chdir to the Diablo II install (the MPQ dir) and seed\n"
                        "                  the file-backed registry's InstallPath for SReg readers\n"
                        "  --mpq-check=PATH open every game-data MPQ through the game's own\n"
                        "                  archive loader and report per-archive verdicts\n"
                        "                  (missing essential MPQ = exit 1, cleanly diagnosed)\n",
                        out->smoke_frames);
            return false;
        } else {
            std::printf("d2linux: unknown argument '%s' (-h for usage)\n", a);
            return false;
        }
    }
    return true;
}

void PrintBanner(const HostOptions& opts) {
    // Self-ID, d2boot.log style - but TWO facts, never fused into one token
    // (the single "milestone 0" line read the project as stalled at M0 on
    // every native build; owner round-3 finding). Line 1 names the build;
    // line 2 is the PROJECT stage (D2LINUX_PROJECT_STAGE, hand-bumped every
    // code round in build.cmake); line 3 is THIS binary's shape
    // (D2LINUX_BINARY_SHAPE, computed - the i386 charter keeps game TUs out
    // of the 64-bit binary, so "no game TUs" is the binary's shape, not the
    // port's status).
    std::printf("d2linux scaffold %s | Vanilla+ native Linux host\n",
                D2LINUX_BUILD_ID);
    std::printf("%s\n", D2LINUX_PROJECT_STAGE);
    std::printf("%s%s\n", D2LINUX_BINARY_SHAPE,
                opts.smoke ? " (smoke: dummy drivers)" : "");
}

// ---------------------------------------------------------------------------
// [d2linux M2] user32 shim self-test — the Win32 contract the game's three
// pump shapes depend on, exercised headlessly before the boot chain needs it.
// Every check here is one the M1 fail-soft stubs would have FAILED: a class
// proc that actually fires, a queue that preserves order and payloads, the
// cursor-count loop that terminates, the WM_DESTROY/WM_QUIT verdicts.
// ---------------------------------------------------------------------------
namespace {

int g_user32TestCalls = 0;

LRESULT __stdcall User32TestWndProc(HWND, UINT msg, WPARAM wp, LPARAM) {
    ++g_user32TestCalls;
    return (msg == 0x0401u /*WM_USER+1*/) ? (LRESULT)wp : 0;
}

const char* RunUser32SelfTest() {
    // 1. Class registration carries the proc through to CreateWindowExA.
    WNDCLASSA wc;
    SDL_zero(wc);
    wc.lpfnWndProc   = User32TestWndProc;
    wc.lpszClassName = "d2test";
    if (!RegisterClassA(&wc)) {
        return "RegisterClassA failed";
    }
    // 2. The single-instance probe acquires the flock claim (no phantom).
    if (FindWindowA("Diablo II", nullptr) != nullptr) {
        return "FindWindowA probe found a phantom instance";
    }
    // 3. The game's creation shape: WS_POPUP, client size handed in directly.
    HWND hwnd = CreateWindowExA(0, "d2test", "d2linux m2 self-test",
                                0x80000000u /*WS_POPUP*/, 0, 0, 320, 240,
                                nullptr, nullptr, nullptr, nullptr);
    if (!hwnd) {
        return "CreateWindowExA failed";
    }
    if (!IsWindow(hwnd)) {
        return "IsWindow false after CreateWindowExA";
    }
    // 4. GetClientRect carries the requested client size.
    RECT rc;
    if (!GetClientRect(hwnd, &rc) || rc.right - rc.left != 320 ||
        rc.bottom - rc.top != 240) {
        return "GetClientRect wrong after create";
    }
    // 5. PM_NOREMOVE peeks without popping; PM_REMOVE pops exactly once.
    tagMSG m;
    if (!PostMessageA(hwnd, 0x0401u, 42, 0)) {
        return "PostMessageA failed";
    }
    if (!PeekMessageA(&m, nullptr, 0, 0, 0 /*PM_NOREMOVE*/)) {
        return "PeekMessageA PM_NOREMOVE missed the post";
    }
    if (m.message != 0x0401u || m.wParam != 42) {
        return "PM_NOREMOVE payload wrong";
    }
    if (!PeekMessageA(&m, nullptr, 0, 0, 1 /*PM_REMOVE*/)) {
        return "PM_REMOVE missed the same post";
    }
    if (PeekMessageA(&m, nullptr, 0, 0, 1)) {
        return "queue not empty after PM_REMOVE";
    }
    // 6. DispatchMessageA routes into the registered class proc.
    PostMessageA(hwnd, 0x0401u, 7, 0);
    PeekMessageA(&m, nullptr, 0, 0, 1);
    const int calls_before = g_user32TestCalls;
    if (DispatchMessageA(&m) != 7) {
        return "DispatchMessageA lost the WndProc echo";
    }
    if (g_user32TestCalls != calls_before + 1) {
        return "WndProc not invoked";
    }
    // 7. SendMessageA is synchronous — a direct proc call, no queue hop.
    if (SendMessageA(hwnd, 0x0401u, 5, 0) != 5) {
        return "SendMessageA echo wrong";
    }
    if (PeekMessageA(&m, nullptr, 0, 0, 1)) {
        return "SendMessageA leaked into the queue";
    }
    // 8. The game's HideOSCursor loop terminates on the display count.
    while (ShowCursor(FALSE) > -1) {
    }
    if (ShowCursor(TRUE) != 0) {
        return "ShowCursor count broken after the hide loop";
    }
    // 9. DestroyWindow: the IsWindow verdict flips and WM_DESTROY is queued.
    if (!DestroyWindow(hwnd)) {
        return "DestroyWindow failed";
    }
    if (IsWindow(hwnd)) {
        return "IsWindow true after DestroyWindow";
    }
    if (!PeekMessageA(&m, nullptr, 0, 0, 1) || m.message != 0x0002u /*WM_DESTROY*/) {
        return "WM_DESTROY not delivered";
    }
    // 10. The GetMessage verdict: WM_QUIT carries the exit code, returns 0.
    PostQuitMessage(42);
    if (GetMessageA(&m, nullptr, 0, 0) != 0 || m.message != 0x0012u /*WM_QUIT*/ ||
        m.wParam != 42) {
        return "GetMessageA WM_QUIT verdict wrong";
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// [d2linux M2 round 2] the DirectDraw shim self-test — the game's own init
// ladder (D2DDraw::Renderer::DirectDraw::InternalOpenWindow's call order and
// flag values) plus the Lock/BltFast/Flip/palette semantics its scene loop
// leans on (BeginScene/EndScene1/EndScene2/GetBackBuffer/PlayCutScene are the
// reference call sites). Every check maps to a named game call site; a fail
// names the step. Runs headless on the dummy drivers like the user32 test.
// ---------------------------------------------------------------------------

LRESULT __stdcall DdrawTestWndProc(HWND, UINT, WPARAM, LPARAM) {
    return 0;
}

uint8_t g_ddrawTestPal[256 * 4];

void BuildDdrawTestPalette() {
    for (int i = 0; i < 256; ++i) {
        g_ddrawTestPal[i * 4 + 0] = (uint8_t)i;                 // peRed
        g_ddrawTestPal[i * 4 + 1] = (uint8_t)(255 - i);         // peGreen
        g_ddrawTestPal[i * 4 + 2] = (uint8_t)((i * 3) & 0xFF);  // peBlue
        g_ddrawTestPal[i * 4 + 3] = 0;                          // peFlags
    }
}

uint8_t DdrawTestPattern(int x, int y) {
    return (uint8_t)((x * 3 + y * 5) & 0xFF);
}

const char* RunDdrawSelfTest() {
    BuildDdrawTestPalette();

    // The test window: the game's creation shape at the game's mode size.
    // Own class ("d2ddtest") so this test is independent of the user32
    // test's registration order; a duplicate registration is benign.
    WNDCLASSA wc;
    SDL_zero(wc);
    wc.lpfnWndProc   = DdrawTestWndProc;
    wc.lpszClassName = "d2ddtest";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowExA(0, "d2ddtest", "d2linux m2 ddraw self-test",
                                0x80000000u /*WS_POPUP*/, 0, 0, 640, 480,
                                nullptr, nullptr, nullptr, nullptr);
    if (!hwnd) {
        return "ddraw test CreateWindowExA failed";
    }

    // 1. The entry point the game links.
    IDirectDraw1* dd = nullptr;
    D2DDObj* ddObj = nullptr;  // typed view; assigned post-create
    if (DirectDrawCreate(nullptr, &dd, nullptr) != DD_OK || !dd) {
        return "DirectDrawCreate failed";
    }
    ddObj = (D2DDObj*)dd;  // {lpVtbl}-headed cast across the two spellings
    // 2. QI stays honest: no COM identity queries are modeled.
    uint32_t fake_iid[4] = {0x12345678u, 0x9abcdef0u, 0x0fedcba9u, 0x87654321u};
    void* qv = nullptr;
    if (ddObj->lpVtbl->QueryInterface(ddObj, fake_iid, &qv) != D2DD_E_NOINTERFACE) {
        return "QueryInterface not refused";
    }
    // 3. Cooperative level: the game's 0x11 on a real window; garbage refused.
    if (ddObj->lpVtbl->SetCooperativeLevel(ddObj, hwnd, 0x11) != DD_OK) {
        return "SetCooperativeLevel(0x11) failed";
    }
    if (ddObj->lpVtbl->SetCooperativeLevel(ddObj, nullptr, 0x11) == DD_OK) {
        return "SetCooperativeLevel accepted a null hwnd";
    }
    // 4. Display mode: 8bpp granted (the game's SetDisplayMode(640,480,8),
    //    3-arg DX1 ABI), other depths refused loudly.
    if (ddObj->lpVtbl->SetDisplayMode(ddObj, 640, 480, 8) != DD_OK) {
        return "SetDisplayMode(640x480x8) failed";
    }
    if (ddObj->lpVtbl->SetDisplayMode(ddObj, 640, 480, 32) == DD_OK) {
        return "SetDisplayMode accepted a non-8bpp mode";
    }
    // 5. The primary: the game's exact desc (VIDEOMEMORY|PRIMARY|FLIP|COMPLEX,
    //    back count 2 — the first ladder rung; the shim grants one back
    //    buffer regardless, indistinguishable through the game's calls).
    D2DDSurfDesc sd;
    SDL_zero(sd);
    sd.dwSize = sizeof(D2DDSurfDesc);
    sd.dwFlags = D2DD_DDSDD_CAPS | D2DD_DDSD_BACKBUFFERCOUNT;
    sd.dwBackBufferCount = 2;
    sd.ddsCaps = D2DD_DDSCAPS_VIDEOMEMORY | D2DD_DDSCAPS_PRIMARYSURFACE |
                 D2DD_DDSCAPS_FLIP | D2DD_DDSCAPS_COMPLEX;
    D2DDSurfaceObj* primary = nullptr;
    if (ddObj->lpVtbl->CreateSurface(ddObj, &sd, (void**)&primary, nullptr) != DD_OK ||
        !primary) {
        return "CreateSurface(primary) failed";
    }
    // 6. The back buffer through the game's GetAttachedSurface(BACKBUFFER).
    D2DDCaps caps;
    caps.dwCaps = D2DD_DDSCAPS_BACKBUFFER;
    D2DDSurfaceObj* back = nullptr;
    if (primary->lpVtbl->GetAttachedSurface(primary, &caps, &back) != DD_OK ||
        !back || back == primary) {
        return "GetAttachedSurface(BACKBUFFER) failed";
    }
    // 7. GetSurfaceDesc reports the mode: 640x480, pitch 640, 8bpp indexed.
    D2DDSurfDesc pd;
    SDL_zero(pd);
    pd.dwSize = sizeof(D2DDSurfDesc);
    if (primary->lpVtbl->GetSurfaceDesc(primary, &pd) != DD_OK ||
        pd.dwWidth != 640 || pd.dwHeight != 480 || pd.lPitch != 640 ||
        !(pd.ddpfPixelFormat.dwFlags & D2DD_DDPF_PALETTEINDEXED8) ||
        pd.ddpfPixelFormat.dwRGBBitCount != 8) {
        return "GetSurfaceDesc(primary) wrong";
    }
    // 8. Palette: CreatePalette(DDPCAPS_8BIT) + SetPalette(primary).
    D2DDPaletteObj* pal = nullptr;
    if (ddObj->lpVtbl->CreatePalette(ddObj, D2DD_DDPCAPS_8BIT, g_ddrawTestPal, &pal,
                                  nullptr) != DD_OK || !pal) {
        return "CreatePalette failed";
    }
    if (primary->lpVtbl->SetPalette(primary, pal) != DD_OK) {
        return "SetPalette failed";
    }
    // 9. The compose surface: the game clones its GetSurfaceDesc(primary)
    //    result with SYSTEMMEMORY|OFFSCREENPLAIN caps (its exact ladder).
    SDL_zero(sd);
    sd.dwSize = sizeof(D2DDSurfDesc);
    sd.dwFlags = D2DD_DDSDD_CAPS | D2DD_DDSD_HEIGHT | D2DD_DDSD_WIDTH;
    sd.dwWidth = pd.dwWidth;
    sd.dwHeight = pd.dwHeight;
    sd.ddsCaps = D2DD_DDSCAPS_SYSTEMMEMORY | D2DD_DDSCAPS_OFFSCREENPLAIN;
    D2DDSurfaceObj* off = nullptr;
    if (ddObj->lpVtbl->CreateSurface(ddObj, &sd, (void**)&off, nullptr) != DD_OK || !off) {
        return "CreateSurface(offscreen) failed";
    }
    // 10. BeginScene's lock shape: Lock(WAIT|WRITEONLY) hands a stable
    //     pointer at pitch 640; the game writes indices; Unlock ignores arg.
    D2DDSurfDesc ld;
    SDL_zero(ld);
    ld.dwSize = sizeof(D2DDSurfDesc);
    if (off->lpVtbl->Lock(off, nullptr, &ld,
                          D2DD_DDLOCK_WAIT | D2DD_DDLOCK_WRITEONLY,
                          nullptr) != DD_OK || !ld.lpSurface || ld.lPitch != 640) {
        return "Lock(offscreen) failed";
    }
    for (int y = 0; y < 480; ++y) {
        uint8_t* row = (uint8_t*)ld.lpSurface + (size_t)y * ld.lPitch;
        for (int x = 0; x < 640; ++x) {
            row[x] = DdrawTestPattern(x, y);
        }
    }
    if (off->lpVtbl->Unlock(off, nullptr) != DD_OK) {
        return "Unlock(offscreen) failed";
    }
    // 11. EndScene2's blit: BltFast(back, 0,0, offscreen, full rect, WAIT).
    RECT full;
    full.left = 0; full.top = 0; full.right = 640; full.bottom = 480;
    if (back->lpVtbl->BltFast(back, 0, 0, off, &full, D2DD_DDBLTFAST_WAIT) != DD_OK) {
        return "BltFast(off->back) failed";
    }
    // 12. GetBackBuffer's read shape: Lock(WAIT|READONLY) round-trips the
    //     exact indices the game wrote.
    SDL_zero(ld);
    ld.dwSize = sizeof(D2DDSurfDesc);
    if (back->lpVtbl->Lock(back, nullptr, &ld,
                           D2DD_DDLOCK_WAIT | D2DD_DDLOCK_READONLY,
                           nullptr) != DD_OK || !ld.lpSurface) {
        return "Lock(back) failed";
    }
    for (int y = 0; y < 480; ++y) {
        const uint8_t* row = (const uint8_t*)ld.lpSurface + (size_t)y * ld.lPitch;
        for (int x = 0; x < 640; ++x) {
            if (row[x] != DdrawTestPattern(x, y)) {
                return "back-buffer round-trip mismatch";
            }
        }
    }
    if (back->lpVtbl->Unlock(back, nullptr) != DD_OK) {
        return "Unlock(back) failed";
    }
    // 13. THE present: Flip(primary) drives staging→texture→screen exactly
    //     once. In this run the M0 window owns the presentation, so this
    //     exercises the letterboxed 640-in-800 path too.
    const int pc0 = d2linux::Video_PresentCount();
    if (primary->lpVtbl->Flip(primary, nullptr, D2DD_DDFLIP_WAIT) != DD_OK ||
        d2linux::Video_PresentCount() != pc0 + 1) {
        return "Flip did not present";
    }
    // 14. PlayCutScene's clear: Blt(primary, COLORFILL black).
    D2DDBltFx fx;
    SDL_zero(fx);
    fx.dwSize = sizeof(D2DDBltFx);
    fx.dwFillColor = 0;
    if (primary->lpVtbl->Blt(primary, nullptr, nullptr, nullptr,
                             D2DD_DDBLT_COLORFILL, &fx) != DD_OK) {
        return "Blt(COLORFILL) failed";
    }
    // 15. EndScene2's deferred palette: SetEntries(0, 1, 255, entries+1).
    if (pal->lpVtbl->SetEntries(pal, 0, 1, 0xFF, g_ddrawTestPal + 4) != DD_OK) {
        return "SetEntries failed";
    }
    // 16. Status stubs stay green: nothing is ever "lost" on this path.
    if (primary->lpVtbl->IsLost(primary) != DD_OK ||
        primary->lpVtbl->Restore(primary) != DD_OK ||
        back->lpVtbl->GetBltStatus(back, 0) != DD_OK) {
        return "status stubs not green";
    }
    // 17. The release ladder (the game's InternalReleaseWindow order:
    //     offscreen, back, primary, palette, dd). The back buffer still
    //     carries the flip chain's reference when the game releases it —
    //     the chain's ref dies with the primary (real DD ownership), so
    //     Release(back) legitimately returns 1 here.
    if (off->lpVtbl->Release(off) != 0) return "offscreen release count wrong";
    if (back->lpVtbl->Release(back) != 1) return "back buffer release count wrong";
    if (primary->lpVtbl->Release(primary) != 0) return "primary release count wrong";
    if (pal->lpVtbl->Release(pal) != 0) return "palette release count wrong";
    if (ddObj->lpVtbl->Release(ddObj) != 0) return "DirectDraw release count wrong";
    // 18. The test window's teardown (DestroyWindow; the M0 presentation
    //     survives — Video_Detach only follows the hosting window).
    if (!DestroyWindow(hwnd)) {
        return "ddraw test DestroyWindow failed";
    }
    return nullptr;
}

#ifdef D2LINUX_HAS_GAME_SLICE
// ---------------------------------------------------------------------------
// [d2linux M2 round 3] the Storm/MPQ routing probe — the game's own archive
// layer driven end to end. ARCHIVE_LoadMPQ is exactly what
// D2WinArchive::MPQ_LoadAllDataMpqFiles runs at boot (relative path first,
// then the module dir, then the CD scan), so its two honest outcomes here are
// the two the boot chain will meet: a clean nullptr on a missing MPQ (the M2
// plan's "not a crash" requirement) and a working archive handle that reads
// files. The fixture (platform/linux/tests/d2vp_smoke.mpq, generated by
// tools/gen-mpq-fixture.py) rides the module-dir fallback, which exercises
// the shim's Win32->POSIX path translation too.
// ---------------------------------------------------------------------------

const char* RunMpqMissingSelfTest() {
    // A name nothing on this box answers to: relative, module dir and the
    // drive-scan fallback all fail. The verdict is a clean nullptr, no
    // dialog, no crash, no retry loop (no fpRequiredUserAction passed).
    D2FogArchiveStrc* pArchive =
        D2Hell::ARCHIVE_LoadMPQ((char*)"d2vp_definitely_absent.mpq", 0, nullptr, 1000);
    if (pArchive) {
        D2Hell::ARCHIVE_FreeMpqFile(pArchive);
        return "a phantom archive opened";
    }
    return nullptr;
}

const char* RunMpqFixtureSelfTest() {
    // The fixture lives next to the binary (CMake copies it into the build
    // dir), so this opens through FindMpqFromDiskOrCd's MODULE-DIR fallback:
    // GetModuleFileNameA + SStrPack("\\") + name — the backslash path the
    // shim's d2_posix_path translates at the open(2) boundary.
    D2FogArchiveStrc* pArchive =
        D2Hell::ARCHIVE_LoadMPQ((char*)"d2vp_smoke.mpq", 0, nullptr, 1000);
    if (!pArchive) {
        return "d2vp_smoke.mpq did not open through the module-dir fallback";
    }

    // Read the fixture file back through the game's own file API and verify
    // both the magic and the deterministic filler pattern.
    void* pFile = nullptr;
    if (!Storm::Source::SFile::SFileOpenFileEx(pArchive->hArchive,
                                               (char*)"d2vp_fix.txt", 0, &pFile) ||
        !pFile) {
        D2Hell::ARCHIVE_FreeMpqFile(pArchive);
        return "d2vp_fix.txt not found inside the fixture";
    }
    DWORD dwSize = Storm::Source::SFile::SFileGetFileSize(
        (D2MPQFileStrc*)pFile, nullptr);
    if (dwSize != 512) {
        Storm::Source::SFile::SFileCloseFile((D2MPQFileStrc*)pFile);
        D2Hell::ARCHIVE_FreeMpqFile(pArchive);
        return "fixture file size wrong";
    }
    static const char kMagic[] = "D2VP-MPQ-SMOKE-FIXTURE-1\n";
    uint8_t buf[512];
    uint32_t nRead = 0;
    if (!Storm::Source::SFile::SFileReadFile((D2MPQFileStrc*)pFile, buf, sizeof(buf),
                                             &nRead, 0) ||
        nRead != sizeof(buf)) {
        Storm::Source::SFile::SFileCloseFile((D2MPQFileStrc*)pFile);
        D2Hell::ARCHIVE_FreeMpqFile(pArchive);
        return "fixture read failed";
    }
    Storm::Source::SFile::SFileCloseFile((D2MPQFileStrc*)pFile);
    if (SDL_memcmp(buf, kMagic, sizeof(kMagic) - 1) != 0) {
        D2Hell::ARCHIVE_FreeMpqFile(pArchive);
        return "fixture magic mismatch";
    }
    for (unsigned i = sizeof(kMagic) - 1; i < sizeof(buf); ++i) {
        if (buf[i] != (uint8_t)((i * 7 + 3) & 0xFF)) {
            D2Hell::ARCHIVE_FreeMpqFile(pArchive);
            return "fixture filler pattern mismatch";
        }
    }
    D2Hell::ARCHIVE_FreeMpqFile(pArchive);
    return nullptr;
}

const char* RunMpqCaseFoldSelfTest() {
    // [d2linux M2 round 3] the NTFS-at-home contract: MPQ_LoadAllDataMpqFiles
    // asks for the lowercase "patch_d2.mpq" baked into the PE, while modern
    // installs ship "Patch_D2.mpq" (mixed case). Windows resolves that at the
    // filesystem; POSIX answers ENOENT — the shim's d2_casefold_path boundary
    // now does. The fixture bytes ride the module-dir fallback under an
    // all-uppercase on-disk name (d2vp-namespaced, so no real-install data
    // dir can collide), opened through the exact lowercase request string.
    D2FogArchiveStrc* pArchive =
        D2Hell::ARCHIVE_LoadMPQ((char*)"d2vp_case.mpq", 0, nullptr, 1000);
    if (!pArchive) {
        return "d2vp_case.mpq did not open against on-disk D2VP_CASE.MPQ "
               "(the case-fold boundary failed)";
    }
    // Prove it is the fixture archive: the file round-trip inside it.
    void* pFile = nullptr;
    bool bOk = Storm::Source::SFile::SFileOpenFileEx(pArchive->hArchive,
                                                     (char*)"d2vp_fix.txt", 0, &pFile) && pFile;
    DWORD dwSize = bOk ? Storm::Source::SFile::SFileGetFileSize(
                             (D2MPQFileStrc*)pFile, nullptr)
                       : 0;
    if (pFile) Storm::Source::SFile::SFileCloseFile((D2MPQFileStrc*)pFile);
    D2Hell::ARCHIVE_FreeMpqFile(pArchive);
    if (!bOk) return "case-folded archive opened but d2vp_fix.txt is missing";
    if (dwSize != 512) return "case-folded archive file size wrong";
    return nullptr;
}

bool GameDirPrepare(const char* szDir) {
    if (chdir(szDir) != 0) {
        std::printf("d2linux: --game-dir '%s': %s\n", szDir, strerror(errno));
        return false;
    }
    char szCwd[1024];
    if (!getcwd(szCwd, sizeof(szCwd))) szCwd[0] = '\0';
    // Seed the file-backed registry the way the game's SReg layer reads it
    // ("Software\Blizzard Entertainment\<game>\InstallPath") in both roots;
    // SFILE_GetInstallPath and every SRegLoadString consumer agree from here.
    for (HKEY hRoot : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        HKEY hk = nullptr;
        if (RegCreateKeyExA(hRoot, "Software\\Blizzard Entertainment\\Diablo II",
                            0, nullptr, 0, 0, nullptr, &hk, nullptr) == 0) {
            RegSetValueExA(hk, "InstallPath", 0, 1 /*REG_SZ*/,
                           (const BYTE*)szCwd, (DWORD)strlen(szCwd) + 1);
            RegCloseKey(hk);
        }
    }
    std::printf("d2linux: game dir = %s (registry InstallPath seeded)\n", szCwd);
    return true;
}

int RunMpqCheck() {
    // The seven data MPQs in MPQ_LoadAllDataMpqFiles's exact order
    // (D2Win/Src/D2WinArchive.cpp:127-134). The boot verdict there is NARROW:
    // it fails only when d2data+d2sfx+d2speech are not all loaded (and, for
    // an expansion game, when d2exp is missing on top). d2delta/d2kfixup are
    // legacy rungs modern installs don't ship — the PE loads them if present
    // and boots without them, so the probe reports them but does not fail on
    // them (this check used to; a real 1.14d data dir would false-FAIL).
    // Names stay lowercase — they mirror the PE's baked strings; real
    // installs' mixed-case "Patch_D2.mpq" resolves through the shim's
    // case-fold boundary (pinned by RunMpqCaseFoldSelfTest in --smoke).
    struct Probe { const char* name; const char* note_if_missing; };
    static const Probe kProbes[] = {
        {"d2data.mpq", nullptr},
        {"d2sfx.mpq", nullptr},
        {"d2speech.mpq", nullptr},
        {"d2delta.mpq", "legacy MPQ, absent on modern installs (boot-tolerant)"},
        {"d2kfixup.mpq", "legacy MPQ, absent on modern installs (boot-tolerant)"},
        {"patch_d2.mpq", "no patch installed (boot-tolerant — the PE boots unpatched the same way)"},
        {"d2exp.mpq", "classic-only install (boot-tolerant)"},
    };
    int nOpened = 0, nRequiredMissing = 0, nToleratedMissing = 0;
    std::printf("d2linux mpq-check (through D2Hell::ARCHIVE_LoadMPQ):\n");
    for (const Probe& p : kProbes) {
        D2FogArchiveStrc* pArchive =
            D2Hell::ARCHIVE_LoadMPQ((char*)p.name, 0, nullptr, 1000);
        if (pArchive) {
            std::printf("  %-16s OK\n", p.name);
            D2Hell::ARCHIVE_FreeMpqFile(pArchive);
            ++nOpened;
        } else if (p.note_if_missing) {
            std::printf("  %-16s ABSENT (%s)\n", p.name, p.note_if_missing);
            ++nToleratedMissing;
        } else {
            std::printf("  %-16s MISSING\n", p.name);
            ++nRequiredMissing;
        }
    }
    if (nRequiredMissing) {
        std::printf(
            "d2linux mpq-check FAILED: %d required MPQ(s) missing — the boot\n"
            "  verdict (MPQ_LoadAllDataMpqFiles) needs d2data+d2sfx+d2speech.\n"
            "  The archive layer above is fine; the game data is not reachable\n"
            "  from here.\n", nRequiredMissing);
        return 1;
    }
    std::printf("d2linux mpq-check OK: %d/%d archives opened%s\n", nOpened,
                (int)(sizeof(kProbes) / sizeof(kProbes[0])),
                nToleratedMissing ? " (absent MPQs are boot-tolerant — the PE boots the same way)"
                                 : "");
    return 0;
}
#endif  // D2LINUX_HAS_GAME_SLICE

}  // namespace


// ---------------------------------------------------------------------------
// [d2linux P3.4c] --server: the realm game server.
//
// Drives the decomp's own server path headless (the 1.14d server mode's app
// slot is an empty shell — APPMODE_server's bootstrap is {nullptr, nullptr}
// — so the pieces are called directly, in the order NET_QServer_StartServer's
// OBNET_HOST branch + fAPPMODE_client_ReturnAppMode's data setup run them):
//   foundations -> data MPQs -> language + strings -> TXT tables ->
//   QServer game state -> QSERVER_CreateAndInit (binds :4000) ->
//   SetGlobalInstance + InitializeServerState -> the tick loop
//   (HandleAnyIncomingPacket / SrvProcessAllGames / DispatchAndCleanup).
// No client leg, no window: the realm protocol (P3.5) drives game create/join
// through D2Game's own entry points.
// ---------------------------------------------------------------------------
// [d2linux P3.4c] the server's WndProc placeholder: the D2Win UI layer stores
// it globally (INIT_SetWndProcBGlobalPointer); with no window nothing pumps
// messages through it, but the pointer must be set for the chain to run.
long __stdcall ServerWndProcStub(void* hWnd, unsigned int uMsg, unsigned int wParam, long lParam) {
    (void)hWnd; (void)uMsg; (void)wParam; (void)lParam;
    return 0;
}
static char g_srvLangAbbrevSlot[8] = {};

int RunServer(const HostOptions& opts) {
    using namespace Fog;
    using namespace Fog::Source;
    using namespace Fog::Src;
    using namespace D2Win::Src;
    using namespace D2Lang::StrTable::strtable;
    using namespace D2Common::DATATBLS::DataTbls;
    using namespace D2Client::ClientModeInGame;
    using namespace D2Net::Game::Server;
    using namespace D2Game::GAME::Server;

    D2BOOT_Mark("== d2linux server mode (fAPPMODE_client path) ==");
    std::printf("d2linux server: driving fAPPMODE_client_ReturnAppMode headless\n");
    std::printf("d2linux server: game '%s' on :4000\n", opts.server_name);

    // 1. Fog init (global pool system + SMem + the bit-mask self-check).
    Fog::Src::ErrorManager::ERRORMANAGER_InitErrorManager(nullptr, (char*)"d2linux server", 1);
    D2BOOT_Mark("server: fog/pool init ok");

    // 2. Memory managers (the client chain's opening move).
    Fog::Memory::InitializeMemoryManagers(nullptr);
    Fog::Memory::SetPoolIdForMemoryManager(nullptr, 1);

    // 3. Filesystem + async data.
    SFile::SFILE_InitializeFileSystem(0, 0);
    D2BOOT_Mark("server: filesystem init ok");
    AsyncData::STRUCT_AllocAsyncData(1, 0);
    D2BOOT_Mark("server: async data ok");

    // 4. Data MPQs.
    if (!D2WinArchive::MPQ_LoadAllDataMpqFiles()) {
        D2BOOT_Fail("server: data MPQ load failed");
        return 1;
    }
    D2BOOT_Mark("server: data MPQs ok");

    // 5. Craft the ini: OBNET_HOST so NET_QServer_StartServer takes the
    //    OBNET_HOST branch (QSERVER_CreateAndInit + InitializeServerState).
    D2IniConfigStrc ini;
    memset(&ini, 0, sizeof(ini));
    ini.nGAMETYPE = GAMETYPE_OBNET_HOST;
    // [d2linux P3.4c] force the .bin load path (bUseTxt = !bTXT) for the
    // heap-smash hunt: D2LINUX_USE_BIN=1 makes CompileTxt load .bin instead of
    // parsing .txt (with the per-table trail). Default keeps the .txt path.
    ini.bTXT = (EnvOr("D2LINUX_USE_BIN", "0")[0] == '1') ? true : false;

    // 5b. Create the game window BEFORE fAPPMODE_client — UI_Init registers
    //     window handlers against GetHwnd(), which is NULL without this.
    //     The SDL shim's CreateWindowExA makes a real SDL_Window (invisible
    //     with the dummy video driver); D2GFX stores it for GetHwnd().
    if (!D2Win::Src::D2WinMain::D2GFX_PreSetupBeforeCreatingWindow(
            (HINSTANCE)(uintptr_t)0x2100, RENDERER_Windowed, 1, 1)) {
        D2BOOT_Fail("server: D2GFX_PreSetup failed");
        return 1;
    }
    if (!D2Win::D2GFX::CreateWindowWithChecks(1, 0)) {
        D2BOOT_Fail("server: CreateWindowWithChecks failed");
        return 1;
    }
    D2BOOT_Mark("server: window created ok");

    // 5c. The QServer game state: the hash table every game lands in. The
    //     PE's client chain builds it implicitly; this headless chain must
    //     construct it explicitly (BSS zeros = NULL bucket array = the
    //     MonitorFullness SEGV on the first realm create).
    D2Client::ClientModeInGame::QSERVER_InitGlobalGameState();
    D2BOOT_Mark("server: QServer game state ok");

    // 6. Drive fAPPMODE_client_ReturnAppMode — the REAL client chain runs:
    //    memory managers -> LoadDataForGameAndSetupServer -> LNG -> UI_Init ->
    //    SetWndProcB -> strings -> TXT tables -> pfModes loop ->
    //    NET_QServer_StartServer (OBNET_HOST branch) -> QServer :4000.
    //    The server ticks inside CLIENTMODE_WaitForQServerConnection.
    //    hModule is unused by the linux chain (the shim's LoadLibraryExA
    //    issues a token).
    // Arm the freeze watchdog: the fAPPMODE pump beats it (Message.cpp), and
    // a stall anywhere past the first beat dumps EVERY thread's stack into
    // d2boot.log — the only stack source we have for a hung headless run
    // (ptrace attach is blocked by yama on this box).
    D2HANGWATCH_Start();

    HMODULE hFakeModule = (HMODULE)(uintptr_t)0x2100;
    int32_t nResult = D2Client::ClientModeInGame::fAPPMODE_client_ReturnAppMode(hFakeModule, &ini);
    D2BOOT_MarkFmt("server: fAPPMODE_client returned %d", (int)nResult);
    std::printf("d2linux server: fAPPMODE_client_ReturnAppMode returned %d\n", (int)nResult);

    if (nResult == 100) {
        // [d2linux P3.4c] the realm-server steady state: the QServer owns
        // :4000 and the game list — service it forever with the cooperative
        // thread's trio (mac-tcpip-host path). P3.5 wakes this loop from the
        // realm queue; for now it answers any client that dials :4000.
        std::printf("d2linux server: QSERVER running=1 on :4000 (game '%s')\n", opts.server_name);
        D2BOOT_Mark("server: QSERVER running=1 on :4000 — tick loop");

        // [d2linux P3.5] realm presence: join the redis fleet, take creates.
        if (opts.realm_store[0]) {
            RealmOptions ro;
            ro.enabled = true;
            snprintf(ro.store_host, sizeof(ro.store_host), "%s", opts.realm_store);
            // store arg may be host:port — split on the last colon
            char* colon = strrchr(ro.store_host, ':');
            if (colon) { *colon = 0; ro.store_port = SDL_atoi(colon + 1); }
            snprintf(ro.public_ip, sizeof(ro.public_ip), "%s",
                     opts.realm_ip[0] ? opts.realm_ip : "192.168.0.16");
            ro.public_port = opts.realm_port;
            ro.max_games = (unsigned)opts.realm_max_games;
            if (!RealmStart(ro)) {
                D2BOOT_Fail("server: realm options invalid");
                return 1;
            }
            D2BOOT_Mark("server: realm client started");
        }
        for (;;) {
            D2HANGWATCH_Heartbeat();  // the main thread lives here now — the
                                      // client pump that used to beat is gone
            RealmPump();  // [d2linux P3.5] engine-side realm work (creates)
D2Game::GAME::Server::NET_D2GS_SERVER_HandleAnyIncomingPacket();
            // [d2linux P3.9] SrvProcessAllGames' return is an ELAPSED-TIME
            // report, not a "did anything tick" flag — and it reads 0 here, so
            // gating the cleanup on it meant QSERVER_DispatchAndCleanup never
            // ran and empty games were never reaped. Run it unconditionally;
            // it self-throttles to 40 ms.
            D2Game::GAME::Server::SrvProcessAllGames(1);
            D2Game::GAME::Server::QSERVER_DispatchAndCleanup(nullptr, 0);
            Sleep(10);
        }
    }

    // 7. Cleanup (NET_QServer_ShutdownServer's cleanup path).
    D2Net::SRC::Client::NET_CLIENT_ShutdownConnection();
    D2Net::Game::Server::NET_QServer_FreeAndSend0xB0ToEveryone();
    D2Win::Src::D2WinArchive::MPQ_UnloadAllDataMpqFiles();
    D2BOOT_Mark("server: shutdown complete");
    return 0;
}


}  // namespace d2linux

int main(int argc, char** argv) {
    // [d2linux P3.4c] the boot marks and fault text are the debugging surface
    // for headless runs — they must survive redirection (a killed/dying
    // process loses block-buffered stdout, and the log reads empty).
    setvbuf(stdout, nullptr, _IOLBF, 1024);
    // [d2linux P3.4c] stderr carries the CompileTxt per-table trail; the
    // SIGABRT handler re-aborts before a block-buffered stderr would flush,
    // so make it unbuffered — the last "CompileTxt '<table>'" line before an
    // abort names the table whose parse smashed the heap.
    setvbuf(stderr, nullptr, _IONBF, 0);
#ifndef _WIN32
    // [d2linux P3.4c TEMP DIAGNOSTIC] the heap-smash hunt: mcheck pads every
    // malloc'd block and validates at free — a double free or an overrun
    // aborts AT THE GUILTY CALL with a backtrace under gdb, instead of
    // detonating later inside a random malloc (remove once the smasher is
    // found).
    mcheck(nullptr);
#endif
    d2linux::HostOptions opts;
    if (!d2linux::ParseArgs(argc, argv, &opts)) {
        return 2;
    }
    d2linux::PrintBanner(opts);

    if (opts.list_video) {
        d2linux::PrintVideoReport();
        return 0;
    }

#ifdef D2LINUX_HAS_GAME_SLICE
    // [d2linux M2 round 3] --game-dir: chdir + registry seed BEFORE any
    // archive work; --mpq-check: run the probe and exit with its verdict
    // (no window needed - the archive layer is renderer-free).
    if (opts.game_dir && d2linux::GameDirPrepare(opts.game_dir) == false) {
        return 2;
    }
    if (opts.mpq_check) {
        return d2linux::RunMpqCheck();
    }
    if (opts.server) {
        // [d2linux P3.4c] the server's window (UI_Init's handler registration
        // needs a live GetHwnd()) is invisible by design — SDL's dummy video
        // driver, same contract as --smoke. Without this SDL_CreateWindow in
        // the user32 shim fails on a display-less box (no X11/Wayland to open).
        SDL_setenv_unsafe("SDL_VIDEODRIVER", "dummy", 1);
        SDL_setenv_unsafe("SDL_AUDIODRIVER", "dummy", 1);
        SDL_SetHint("SDL_VIDEODRIVER", "dummy");
        SDL_SetHint("SDL_AUDIODRIVER", "dummy");
        return d2linux::RunServer(opts);
    }
#else
    // [d2linux M2 round 3] the skeleton binary has no game TUs (charter R1:
    // the game slice is i386-only), so there is no archive layer behind
    // these flags. Say so instead of silently ignoring the flag and opening
    // the test window — that is exactly the "SKIPPED" line the smoke prints.
    if (opts.mpq_check) {
        std::printf(
            "d2linux: --mpq-check needs the game-slice build (charter R1: the\n"
            "  game TUs are i386-only and this is the native skeleton). Rebuild\n"
            "  with -DD2LINUX_ARCH=i386 (g++-multilib) or run the CI artifact.\n");
        return 2;
    }
    if (opts.game_dir) {
        std::printf(
            "d2linux: --game-dir noted, but this native skeleton has no game\n"
            "  TUs (charter R1) — nothing consumes the install path yet.\n");
    }
#endif
    if (opts.smoke) {
        // Before SDL_Init: force the dummy backends so the self-test runs
        // headless (CI, containers). SDL reads these as environment variables
        // (SDL_hints.c: SDL_getenv("SDL_VIDEODRIVER")), so set the env vars -
        // a same-named hint alone is not what the driver picker consults.
        SDL_setenv_unsafe("SDL_VIDEODRIVER", "dummy", 1);
        SDL_setenv_unsafe("SDL_AUDIODRIVER", "dummy", 1);
        SDL_SetHint("SDL_VIDEODRIVER", "dummy");
        SDL_SetHint("SDL_AUDIODRIVER", "dummy");
    }

    // Video is fatal and self-diagnosing; audio is best-effort - splitting
    // the SDL_Init call means a soundcard-less box fails on video only (if
    // at all), instead of a combined failure with no clue which side died.
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        d2linux::PrintVideoVerdict();
        return 1;
    }
    const bool audio_subsystem = SDL_InitSubSystem(SDL_INIT_AUDIO);
    if (!audio_subsystem) {
        std::printf("d2linux: SDL audio subsystem unavailable (%s) - continuing without\n",
                    SDL_GetError());
    }

    SDL_Window* window = nullptr;
    if (!d2linux::Video_Init(opts.window_w, opts.window_h, &window)) {
        SDL_Quit();
        return 1;
    }
    // Audio is non-fatal for the scaffold: a silent host is still a host.
    if (audio_subsystem && !d2linux::Audio_Init()) {
        std::printf("d2linux: audio unavailable (%s) - continuing without\n", SDL_GetError());
    }

    int frame = 0;
    bool quit = false;
    while (!quit) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) {
                quit = true;
            } else if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.scancode == SDL_SCANCODE_ESCAPE) {
                quit = true;
            }
        }
        if (quit) {
            break;
        }
        d2linux::Video_Frame(frame++);
        if (opts.smoke && frame >= opts.smoke_frames) {
            break;
        }
        SDL_Delay(16);  // ~60 fps cap; M2 replaces this with the game's frame pacing
    }

    if (opts.smoke) {
        // [d2linux M2] the user32 contract rides the same headless run —
        // the pump the boot chain will drive is verified HERE, in CI, on
        // dummy drivers, before any game TU exists to drive it.
        const char* user32_fail = d2linux::RunUser32SelfTest();
        if (user32_fail) {
            std::printf("d2linux user32 self-test FAILED: %s\n", user32_fail);
            d2linux::Audio_Shutdown();
            d2linux::Video_Shutdown();
            SDL_Quit();
            return 1;
        }
        std::printf("d2linux user32 self-test OK (class/window/pump/cursor/destroy/quit)\n");
        // [d2linux M2 round 2] the DirectDraw contract: the game's init
        // ladder + scene-loop semantics, verified headless before a game TU
        // drives them for real. Flip's present rides the M0 window here.
        const char* ddraw_fail = d2linux::RunDdrawSelfTest();
        if (ddraw_fail) {
            std::printf("d2linux ddraw self-test FAILED: %s\n", ddraw_fail);
            d2linux::Audio_Shutdown();
            d2linux::Video_Shutdown();
            SDL_Quit();
            return 1;
        }
        std::printf("d2linux ddraw self-test OK (create/coop/mode/flipchain/palette/lock/blt/flip)\n");
#ifdef D2LINUX_HAS_GAME_SLICE
        // [d2linux M2 round 3] the Storm/MPQ contract: a missing MPQ fails
        // CLEAN (null, no crash), the fixture opens through the game's own
        // ARCHIVE_LoadMPQ ladder and its file round-trips byte-exact.
        const char* mpq_fail = d2linux::RunMpqMissingSelfTest();
        if (mpq_fail) {
            std::printf("d2linux mpq self-test FAILED: %s\n", mpq_fail);
            d2linux::Audio_Shutdown();
            d2linux::Video_Shutdown();
            SDL_Quit();
            return 1;
        }
        mpq_fail = d2linux::RunMpqFixtureSelfTest();
        if (mpq_fail) {
            std::printf("d2linux mpq self-test FAILED: %s\n", mpq_fail);
            d2linux::Audio_Shutdown();
            d2linux::Video_Shutdown();
            SDL_Quit();
            return 1;
        }
        mpq_fail = d2linux::RunMpqCaseFoldSelfTest();
        if (mpq_fail) {
            std::printf("d2linux mpq self-test FAILED: %s\n", mpq_fail);
            d2linux::Audio_Shutdown();
            d2linux::Video_Shutdown();
            SDL_Quit();
            return 1;
        }
        std::printf("d2linux mpq self-test OK (missing-MPQ clean null + fixture open/read/close + case-fold boundary)\n");
#else
        std::printf("d2linux mpq self-test SKIPPED (skeleton build: no game TUs, i386 charter)\n");
#endif
        // The CI-verdict line: tools/check-build-linux.sh greps for this.
        std::printf("d2linux smoke OK (%d frames, dummy video/audio)\n", frame);
    }

    d2linux::Audio_Shutdown();
    d2linux::Video_Shutdown();
    SDL_Quit();
    return 0;
}
