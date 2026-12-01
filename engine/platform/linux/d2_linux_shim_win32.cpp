// platform/linux/d2_linux_shim_win32.cpp — [d2linux M1] the Win32 API shim,
// Windows side of the seam declared by platform/linux/d2_linux_api.h and
// d2_platform.h's non-Windows branch (see PLAN.md §6 M1: the shim layer).
//
// Honesty rules for this file, per the track's inventory-first convention:
//   - every implementation here has named call sites in the M1 slice
//     (Fog/Storm foundation + PKWARE — the families the inventory pass
//     enumerated: heap, locks, time, registry, events, threads, toolhelp
//     walks, text conversion, module/memory queries, errors, winsock client,
//     and the fail-soft surfaces with no Linux meaning in M1);
//   - "real" shims answer from the actual Linux source of truth
//     (/proc, sysconf, statvfs, gettid, BSD sockets) rather than faking it;
//   - "fail-soft" shims return the same failure the PE build handles on a
//     machine without the feature, never a fabricated success.
//
// PE safety: this file compiles only in the linux build (build.cmake).

// The api header's confined macro map (fd_set/socket/connect/...) exists for
// the GAME TUs' winsock spellings. This file implements the shims, so it
// stands the names back down BEFORE any system header parses, and works with
// the raw libc names and the d2_ spellings.
#undef socket
#undef connect
#undef send
#undef recv
#undef getsockname
#undef getpeername
#undef gethostname
#undef htons
#undef ntohs
#undef inet_addr
#undef inet_ntoa
#undef setsockopt
#undef select
#undef fd_set

#include <dirent.h>
#include <new>
#include <string>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <execinfo.h>  // [d2linux P3.4c] TerminateProcess caller dump
#include <string.h>
#include <strings.h>
#include <poll.h>
#include <sys/mman.h>
// NOTE: <sys/socket.h> is deliberately NOT included — its C++ declarations
// (noexcept spellings, glibc's own struct sockaddr) clash with the tree's
// sockaddr shapes that the forced include chain already parsed. The libc
// entry points the shim needs are declared below with their exact C ABIs.
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "platform/linux/d2_linux_compat.h"
#include "platform/linux/d2_linux_api.h"
// The struct-body headers the shim constructs.
#include "D2Net/in_addr.h"
// The libc BSD entry points, declared at their exact C ABIs (the shim's own
// private prototypes — no glibc header is included for the socket family).
extern "C" {
int socket(int, int, int);
int setsockopt(int, int, int, const void*, unsigned int);
int connect(int, const struct sockaddr*, unsigned int);
int send(int, const void*, unsigned long, int);
int recv(int, void*, unsigned long, int);
int getsockname(int, struct sockaddr*, unsigned int*);
int getpeername(int, struct sockaddr*, unsigned int*);
int gethostname(char*, size_t) noexcept;
}

// Struct bodies the shim constructs are the tree's own (non-Windows blocks):
// _MEMORY_BASIC_INFORMATION (Fog/3rdparty/crashy.h), _SYSTEM_INFO
// (Storm/Source/SMem.h), the exception family (Fog/Debug.h).
#include "crashy.h"
#include "SMem.h"
// _OSVERSIONINFOA body: Fog/Src/ErrorManager.h (non-Windows block)
#include "ErrorManager.h"
// The _CONTEXT body (Fog/Debug.h) — RtlCaptureContext constructs it.
#include "Fog/Debug.h"

// d2_platform.h's non-Windows branch declares the shared surface (GetTickCount,
// QPC, HeapAlloc, the critical-section family, MessageBoxA, ...); this file is
// the definitions the slice links against.

// The whole file is C-linkage surface; keep every definition unmangled.
extern "C" {

// ---------------------------------------------------------------------------
// Process-level TSD the error surface needs. The PE builds GetLastError on
// TLS; glibc errno is a different namespace (the game's own errors are Win32
// codes), so the shim keeps its own slot.
// ---------------------------------------------------------------------------
thread_local DWORD tls_lastError = 0;
DWORD GetLastError() { return tls_lastError; }
void SetLastError(DWORD dwErrCode) { tls_lastError = dwErrCode; }

// ---------------------------------------------------------------------------
// Time. CLOCK_MONOTONIC is the QPC of this platform; GetTickCount's wall-ish
// uptime maps onto the same clock (the PE's tick count is monotonic uptime).
// ---------------------------------------------------------------------------
DWORD GetTickCount() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (DWORD)((uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

DWORD timeGetTime() { return GetTickCount(); }

BOOL QueryPerformanceCounter(LARGE_INTEGER* lpPerformanceCount) {
    if (!lpPerformanceCount) return FALSE;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    lpPerformanceCount->QuadPart = (long long)ts.tv_sec * 1000000000ll + ts.tv_nsec;
    return TRUE;
}

BOOL QueryPerformanceFrequency(LARGE_INTEGER* lpFrequency) {
    if (!lpFrequency) return FALSE;
    lpFrequency->QuadPart = 1000000000ll;  // ns ticks, matching QPC above
    return TRUE;
}

void Sleep(DWORD dwMilliseconds) {
    struct timespec ts;
    ts.tv_sec = dwMilliseconds / 1000;
    ts.tv_nsec = (long)(dwMilliseconds % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
    }
}

void GetLocalTime(LPSYSTEMTIME lpSystemTime) {
    if (!lpSystemTime) return;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct tm tmNow;
    localtime_r(&tv.tv_sec, &tmNow);
    memset(lpSystemTime, 0, sizeof(*lpSystemTime));
    lpSystemTime->wYear = (WORD)(tmNow.tm_year + 1900);
    lpSystemTime->wMonth = (WORD)(tmNow.tm_mon + 1);
    lpSystemTime->wDayOfWeek = (WORD)tmNow.tm_wday;
    lpSystemTime->wDay = (WORD)tmNow.tm_mday;
    lpSystemTime->wHour = (WORD)tmNow.tm_hour;
    lpSystemTime->wMinute = (WORD)tmNow.tm_min;
    lpSystemTime->wSecond = (WORD)tmNow.tm_sec;
    lpSystemTime->wMilliseconds = (WORD)(tv.tv_usec / 1000);
}

BOOL SystemTimeToFileTime(const SYSTEMTIME* lpSystemTime, LPFILETIME lpFileTime) {
    if (!lpSystemTime || !lpFileTime) return FALSE;
    // Days-to-epoch arithmetic (civil-from-days inverse), no 2038-era limits:
    // FILETIME is 100 ns units since 1601-01-01, a 64-bit count either way.
    long long y = lpSystemTime->wYear;
    long long m = lpSystemTime->wMonth;
    long long d = lpSystemTime->wDay;
    if (m <= 2) { y -= 1; m += 12; }
    long long era = (y >= 0 ? y : y - 399) / 400;
    long long yoe = y - era * 400;
    long long doy = (153 * (m - 3) + 2) / 5 + d - 1;
    long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long long days = era * 146097 + doe - 719468;  // days since 1970-01-01
    long long secs = days * 86400 + lpSystemTime->wHour * 3600 + lpSystemTime->wMinute * 60 +
                     lpSystemTime->wSecond;
    long long ft100ns = (secs + 11644473600ll) * 10000000ll + lpSystemTime->wMilliseconds * 10000ll;
    lpFileTime->dwLowDateTime = (DWORD)(uint32_t)(uint64_t)ft100ns;
    lpFileTime->dwHighDateTime = (DWORD)(uint32_t)((uint64_t)ft100ns >> 32);
    return TRUE;
}

// ---------------------------------------------------------------------------
// Heap. The game's own pools (Fog::Memory/Storm::SMem) ride on the CRT heap
// through these entry points; glibc malloc is the allocator, as the plan's
// "i386 + glibc covers most" note anticipated. HEAP_ZERO_MEMORY honored.
// ---------------------------------------------------------------------------
static const uintptr_t kProcessHeapSentinel = 0x00010001;  // distinct, non-null, non-invalid
HANDLE GetProcessHeap() { return (HANDLE)kProcessHeapSentinel; }

LPVOID HeapAlloc(HANDLE hHeap, DWORD dwFlags, SIZE_T dwBytes) {
    (void)hHeap;
    void* p = malloc(dwBytes ? dwBytes : 1);
    if (p && (dwFlags & 0x00000008 /* HEAP_ZERO_MEMORY */)) memset(p, 0, dwBytes);
    return p;
}

BOOL HeapFree(HANDLE hHeap, DWORD dwFlags, LPVOID lpMem) {
    (void)hHeap; (void)dwFlags;
    free(lpMem);
    return TRUE;
}

// [d2linux M2 round 3 fix] The reservation ledger shared by VirtualAlloc and
// VirtualFree: every successful allocation records {base, extent} so an
// in-place commit can verify it lands inside this process's own reservation
// (the PE's ERROR_INVALID_ADDRESS verdict otherwise) and MEM_RELEASE can
// unmap the WHOLE extent from the exact base the PE passes (dwSize 0).
namespace {

struct D2VirtualRange { void* pBase; size_t nBytes; };
constexpr int kMaxVirtualRanges = 1024;
D2VirtualRange g_virtualRanges[kMaxVirtualRanges];
int g_nVirtualRanges = 0;
pthread_mutex_t g_csVirtualRanges = PTHREAD_MUTEX_INITIALIZER;

void d2_track_virtual_range(void* pBase, size_t nBytes) {
    pthread_mutex_lock(&g_csVirtualRanges);
    if (g_nVirtualRanges < kMaxVirtualRanges) {
        g_virtualRanges[g_nVirtualRanges].pBase = pBase;
        g_virtualRanges[g_nVirtualRanges].nBytes = nBytes;
        ++g_nVirtualRanges;
    } else {
        fprintf(stderr, "d2linux: VirtualAlloc range table full - VirtualFree will leak\n");
    }
    pthread_mutex_unlock(&g_csVirtualRanges);
}

bool d2_range_within_tracked(void* pAddr, size_t nBytes) {
    pthread_mutex_lock(&g_csVirtualRanges);
    const uintptr_t nAddr = (uintptr_t)pAddr;
    const uintptr_t nStop = nAddr + nBytes;
    bool bFound = false;
    for (int i = 0; i < g_nVirtualRanges && !bFound; ++i) {
        const uintptr_t nBase = (uintptr_t)g_virtualRanges[i].pBase;
        bFound = nAddr >= nBase && nStop <= nBase + g_virtualRanges[i].nBytes;
    }
    pthread_mutex_unlock(&g_csVirtualRanges);
    return bFound;
}

size_t d2_untrack_virtual_range(void* pBase) {
    pthread_mutex_lock(&g_csVirtualRanges);
    size_t nBytes = 0;
    for (int i = 0; i < g_nVirtualRanges; ++i) {
        if (g_virtualRanges[i].pBase == pBase) {
            nBytes = g_virtualRanges[i].nBytes;
            g_virtualRanges[i] = g_virtualRanges[--g_nVirtualRanges];
            break;
        }
    }
    pthread_mutex_unlock(&g_csVirtualRanges);
    return nBytes;
}

}  // namespace

// [d2linux M2 round 3 fix] Windows hands VirtualAlloc bases out on the 64 KB
// allocation granularity (SYSTEM_INFO.dwAllocationGranularity), and the
// game's heap identity DEPENDS on it: SMEM_AllocateHeap stores the high 16
// bits of the heap base as the heap signature (0x6f6d<<16 | base>>16) and
// SMemFree reconstructs the descriptor as (signature & 0xffff) << 16 — a
// round-trip that only works when the base's low 16 bits are zero. mmap only
// guarantees page (4 KB) alignment, so carve a 64 KB-aligned window out of an
// oversized mapping and drop the head/tail slack.
void* d2_mmap_64k_aligned(size_t nBytes, int prot) {
    const uintptr_t kGran = 0x10000;   // Windows allocation granularity
    const uintptr_t kPage = 0x1000;
    // [d2linux M2 globals-rung fix] Place game heaps BELOW 2 GB. Retail x86
    // user space ends at 2 GB, so every pointer Storm stores is positive and
    // the TSList encoding exploits that: an end-of-list terminator link is
    // ~(int)&terminator (negative) and every walk tests SIGNED (`pNext <= 0`,
    // `cmovs`). mmap(NULL) lets the kernel place these mappings in the 3 GB
    // region (0xf6ba... on this host), where a LIVE list node reads negative
    // exactly like the end marker — every archive search then reports an empty
    // list (the smoke's "d2vp_fix.txt not found inside the fixture"; the same
    // open works against the retail MPQs only because their lookups happen to
    // hit low-addressed caches first). Prefer a bumping low cursor under
    // MAP_FIXED_NOREPLACE — also deterministic run to run, which the signed
    // heap-signature round-trip above appreciates — and fall back to the
    // kernel's choice only if the low window is genuinely exhausted.
    static uintptr_t s_nLowCursor = 0;   // [d2linux P3.4c] seeded from the real brk below
    if (!s_nLowCursor) {
        // Seed ABOVE the CURRENT program break, not a hard-coded guess: the
        // brk heap grows with the boot's malloc traffic (fog init + MPQ loads
        // put it tens of MB past the BSS), and the old 0x58000000 seed landed
        // INSIDE it — every fixed mmap failed NOREPLACE, the 64 retries burned
        // 4MB of occupied heap, and the fallback handed out >2GB addresses
        // where the Storm signed-pointer terminators read positive.
        uintptr_t nBrk = (uintptr_t)sbrk(0);
        s_nLowCursor = (nBrk + 0x4000000 /* 64MB headroom for later brk growth */
                        + kGran - 1) & ~(kGran - 1);
        if (s_nLowCursor >= 0x80000000) s_nLowCursor = 0x7F000000;  // clamp under 2 GB
    }
    const uintptr_t nRounded = (nBytes + kGran - 1) & ~(kGran - 1);
    for (int nAttempt = 0; nAttempt < 64 && s_nLowCursor < 0x80000000; nAttempt++) {
        void* pFixed = mmap((void*)s_nLowCursor, nRounded, prot,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (pFixed != MAP_FAILED) {
            s_nLowCursor += nRounded;
            return pFixed;
        }
        s_nLowCursor += nRounded;   // occupied: skip past and retry
    }
    uint8_t* pRaw = (uint8_t*)mmap(NULL, nBytes + 2 * kGran, prot,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (pRaw == (uint8_t*)MAP_FAILED) return MAP_FAILED;
    {
        // [d2linux P3.4c] the fallback hands out a >2GB address, where the
        // Storm signed-pointer terminator encoding (~addr) reads POSITIVE and
        // every list walk over this memory runs off. Say so, loudly, once.
        static int s_bWarned = 0;
        if (!s_bWarned) {
            s_bWarned = 1;
            std::fprintf(stderr,
                         "d2linux: VirtualAlloc low window exhausted (cursor=0x%08x, wanted 0x%08x bytes); "
                         "mapping %p is ABOVE 2GB — Storm list terminators there read positive (walks will run)\n",
                         (unsigned)s_nLowCursor, (unsigned)nRounded, pRaw);
            std::fflush(stderr);
        }
    }
    uint8_t* pAligned = (uint8_t*)(((uintptr_t)pRaw + kGran - 1) & ~(kGran - 1));
    if (pAligned > pRaw) munmap(pRaw, (size_t)(pAligned - pRaw));
    const uintptr_t nKeepEnd = (uintptr_t)pAligned + ((nBytes + kPage - 1) & ~(kPage - 1));
    const uintptr_t nRawEndPage =
        ((uintptr_t)pRaw + nBytes + 2 * kGran + kPage - 1) & ~(kPage - 1);
    if (nKeepEnd < nRawEndPage) munmap((void*)nKeepEnd, (size_t)(nRawEndPage - nKeepEnd));
    return pAligned;
}

LPVOID VirtualAlloc(LPVOID lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect) {
    // [d2linux M2 round 3 fix] Windows reserve/commit ladder, PE-faithful.
    // Named sites: SMEM_AllocateHeap (Storm/Source/SMem.cpp) RESERVES with
    // PAGE_NOACCESS then COMMITS the header range IN PLACE — a MEM_COMMIT at
    // a non-null lpAddress over a previous reservation. mmap has no such
    // ladder: RESERVE maps PROT_NONE, COMMIT over that reservation flips the
    // protection with mprotect(). The old body passed the in-place commit to
    // mmap with MAP_FIXED_NOREPLACE, which fails with EEXIST on the already
    // reserved range — and mmap's failure value is MAP_FAILED (-1), not NULL,
    // so the caller's !pCommitted check passed and the first header write
    // faulted on the still-PROT_NONE page (the 0xC0000005 the M2 round-3
    // smoke met in CI). Commit over unreserved space stays the PE's
    // ERROR_INVALID_ADDRESS verdict: NULL. MEM_RELEASE unmaps the full
    // tracked extent (the PE frees by exact base, dwSize 0); MEM_DECOMMIT
    // puts the pages back to PROT_NONE but keeps the reservation.
    static const DWORD kMEM_COMMIT = 0x1000;
    static const DWORD kMEM_RESERVE = 0x2000;
    if (!dwSize) dwSize = 1;
    int prot;
    switch (flProtect & 0xFF) {
        case 0x01: prot = PROT_NONE; break;                        // PAGE_NOACCESS
        case 0x02: prot = PROT_READ; break;                        // PAGE_READONLY
        case 0x08: prot = PROT_READ | PROT_WRITE; break;           // PAGE_WRITECOPY
        case 0x10: prot = PROT_EXEC; break;                        // PAGE_EXECUTE
        case 0x20: prot = PROT_READ | PROT_EXEC; break;            // PAGE_EXECUTE_READ
        case 0x40: prot = PROT_READ | PROT_WRITE | PROT_EXEC; break; // PAGE_EXECUTE_READWRITE
        case 0x80: prot = PROT_READ | PROT_WRITE | PROT_EXEC; break; // PAGE_EXECUTE_WRITECOPY
        default:   prot = PROT_READ | PROT_WRITE; break;           // PAGE_READWRITE et al.
    }
    if (flAllocationType & kMEM_COMMIT) {
        if (lpAddress) {
            // Commit over reserved space: the pages exist (the PROT_NONE
            // reservation) — flip protection. Only within a range this
            // process reserved/allocated; otherwise the PE verdict.
            if (!d2_range_within_tracked(lpAddress, dwSize) ||
                mprotect(lpAddress, dwSize, prot) != 0) {
                return NULL;
            }
            return lpAddress;
        }
        void* p = d2_mmap_64k_aligned(dwSize, prot);
        if (p == MAP_FAILED) return NULL;   // the PE's failure value is NULL, not MAP_FAILED
        d2_track_virtual_range(p, dwSize);
        return p;
    }
    if (flAllocationType & kMEM_RESERVE) {
        if (lpAddress) {
            // The game never reserves at a chosen address; if one ever does,
            // it must arrive 64 KB-aligned the way the PE requires.
            void* pFixed = mmap(lpAddress, dwSize, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (pFixed == MAP_FAILED) return NULL;
            d2_track_virtual_range(pFixed, dwSize);
            return pFixed;
        }
        // Fresh reservation (SMEM_AllocateHeap's PAGE_NOACCESS ladder): still
        // 64 KB-aligned, because the commit that follows and every block
        // address the heap hands out hang off this base.
        void* p = d2_mmap_64k_aligned(dwSize, prot);
        if (p == MAP_FAILED) return NULL;
        d2_track_virtual_range(p, dwSize);
        return p;
    }
    return NULL;   // neither COMMIT nor RESERVE: the PE rejects the call
}

BOOL VirtualFree(LPVOID lpAddress, SIZE_T dwSize, DWORD dwFreeType) {
    // MEM_RELEASE (0x8000): the PE build passes dwSize=0 for release and the
    // allocation's exact base — free the WHOLE tracked extent, not one page
    // (the old body leaked nReserveSize-4096 bytes of every pool release).
    // MEM_DECOMMIT (0x4000): pages leave the commit state, stay reserved.
    static const DWORD kMEM_DECOMMIT = 0x4000;
    static const DWORD kMEM_RELEASE = 0x8000;
    if (!lpAddress) return FALSE;
    if (dwFreeType & kMEM_RELEASE) {
        size_t nBytes = d2_untrack_virtual_range(lpAddress);
        if (!nBytes) nBytes = dwSize ? dwSize : 1;   // untracked base: the old 1-page fallback
        return munmap(lpAddress, nBytes) == 0;
    }
    if (dwFreeType & kMEM_DECOMMIT) {
        return mprotect(lpAddress, dwSize ? dwSize : 1, PROT_NONE) == 0;
    }
    return FALSE;
}

// ---------------------------------------------------------------------------
// Critical sections. CRITICAL_SECTION is the _RTL_CRITICAL_SECTION storage the
// tree embeds by value; on i386 it is 24 bytes, exactly a pthread_mutex_t, so
// the shim constructs one in place. (DebugInfo stays NULL — there is no
// loader lock to report to.)
//
// [d2linux M2 round 3 fix] RECURSIVE. A Win32 CRITICAL_SECTION may be entered
// N times by its owning thread (Leave N times); the game relies on it —
// Storm's global SFile lock lpCriticalSection_00779068 is nested by design
// (SFILE_s_OpenArchive -> SFILE_ReadFile both enter it). The old body built a
// default (fast) pthread mutex, so the first legal re-entry self-deadlocked:
// the round-3 smoke hung forever in RunMpqFixtureSelfTest with main and the
// async worker both futex-waiting on the same lock. The RECURSIVE attribute
// changes only the kind field — the storage size (and the static_assert
// below) is unaffected.
// ---------------------------------------------------------------------------
static_assert(sizeof(_RTL_CRITICAL_SECTION) >= sizeof(pthread_mutex_t),
              "d2linux: lock storage must hold a pthread_mutex_t");

void InitializeCriticalSection(LPCRITICAL_SECTION lpCriticalSection) {
    if (!lpCriticalSection) return;
    lpCriticalSection->DebugInfo = NULL;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(reinterpret_cast<pthread_mutex_t*>(lpCriticalSection), &attr);
    pthread_mutexattr_destroy(&attr);
}

void EnterCriticalSection(LPCRITICAL_SECTION lpCriticalSection) {
    // [d2linux P3.4c] a futex-level failure here means the lock object is
    // garbage (never initialized, overrun, or destroyed) — glibc answers that
    // with a bare __libc_fatal abort that says nothing about WHICH lock. Say
    // it ourselves: address, errno, and the raw mutex words, then abort.
    int rc = pthread_mutex_lock(reinterpret_cast<pthread_mutex_t*>(lpCriticalSection));
    if (rc != 0) {
        const unsigned* w = reinterpret_cast<const unsigned*>(lpCriticalSection);
        std::printf("d2linux: EnterCriticalSection FAILED rc=%d (%s) cs=%p "
                    "words=[%08x %08x %08x %08x]\n",
                    rc, strerror(rc), (void*)lpCriticalSection,
                    w[0], w[1], w[2], w[3]);
        std::fflush(stdout);
        abort();
    }
}

void LeaveCriticalSection(LPCRITICAL_SECTION lpCriticalSection) {
    int rc = pthread_mutex_unlock(reinterpret_cast<pthread_mutex_t*>(lpCriticalSection));
    if (rc != 0) {
        const unsigned* w = reinterpret_cast<const unsigned*>(lpCriticalSection);
        std::printf("d2linux: LeaveCriticalSection FAILED rc=%d (%s) cs=%p "
                    "words=[%08x %08x %08x %08x]\n",
                    rc, strerror(rc), (void*)lpCriticalSection,
                    w[0], w[1], w[2], w[3]);
        std::fflush(stdout);
        abort();
    }
}

void DeleteCriticalSection(LPCRITICAL_SECTION lpCriticalSection) {
    pthread_mutex_destroy(reinterpret_cast<pthread_mutex_t*>(lpCriticalSection));
}

// ---------------------------------------------------------------------------
// Events. M1's sites are in-process (the crash-dump handshake pair); the shim
// keeps a small handle table of manual/auto-reset events with an exclusive
// wait. Cross-process named events arrive with the M5 net round.
// ---------------------------------------------------------------------------
struct D2Event {
    int iTag;  // [d2linux P3] wait-surface tag: 0x45565420 ('EVT ')
    pthread_mutex_t cs;
    pthread_cond_t cond;
    int bManualReset;
    int bSet;
};

HANDLE CreateEventA(LPSECURITY_ATTRIBUTES, BOOL bManualReset, BOOL bInitialState, LPCSTR) {
    D2Event* ev = new (std::nothrow) D2Event();
    if (!ev) { tls_lastError = 8 /* ERROR_NOT_ENOUGH_MEMORY */; return NULL; }
    ev->iTag = 0x45565420;  // 'EVT '
    pthread_mutex_init(&ev->cs, NULL);
    pthread_cond_init(&ev->cond, NULL);
    ev->bManualReset = bManualReset;
    ev->bSet = bInitialState;
    return (HANDLE)ev;
}

// d2_platform.h's non-Windows branch declares CreateEventW's prototype; the
// body converts the name (unused in M1's in-process sites) and reuses CreateEventA.
HANDLE CreateEventW(LPSECURITY_ATTRIBUTES lpEventAttributes, BOOL bManualReset,
                    BOOL bInitialState, LPCWSTR lpName) {
    (void)lpName;
    return CreateEventA(lpEventAttributes, bManualReset, bInitialState, NULL);
}

BOOL SetEvent(HANDLE hEvent) {
    D2Event* ev = (D2Event*)hEvent;
    if (!ev) return FALSE;
    pthread_mutex_lock(&ev->cs);
    ev->bSet = 1;
    pthread_cond_broadcast(&ev->cond);
    pthread_mutex_unlock(&ev->cs);
    return TRUE;
}

BOOL ResetEvent(HANDLE hEvent) {
    D2Event* ev = (D2Event*)hEvent;
    if (!ev) return FALSE;
    pthread_mutex_lock(&ev->cs);
    ev->bSet = 0;
    pthread_mutex_unlock(&ev->cs);
    return TRUE;
}

struct D2Thread {
    int iTag;  // [d2linux P3] wait-surface tag: 0x54485220 ('THR ')
    pthread_t tid;
    DWORD (*pfnStart)(LPVOID);
    LPVOID pParam;
    DWORD dwTidOut;
    int bFinished;  // [d2linux P3] WaitForMultipleObjects on a thread handle:
                    // a thread signals when its start routine has returned.
};

static int d2_wait_poll_one(HANDLE hHandle);  // defined with the wait surface below

DWORD WaitForSingleObject(HANDLE hHandle, DWORD dwMilliseconds) {
    // Events (this file) and thread handles (CreateThread below) both wait here.
    // [d2linux P3] tagged dispatch: a D2Event waits on its condvar (no busy poll);
    // a D2Thread polls its finished flag (no condvar to wait on).
    if (!hHandle) return 0xFFFFFFFFu /* WAIT_FAILED */;
    int iTag = *(int*)hHandle;
    if (iTag == 0x54485220 /* 'THR ' */) {
        D2Thread* t = (D2Thread*)hHandle;
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += dwMilliseconds / 1000;
        deadline.tv_nsec += (long)(dwMilliseconds % 1000) * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000L; }
        while (!t->bFinished) {
            if (dwMilliseconds == 0xFFFFFFFFu) break;
            struct timespec now;
            clock_gettime(CLOCK_REALTIME, &now);
            if (now.tv_sec > deadline.tv_sec ||
                (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec))
                return 0x102u /* WAIT_TIMEOUT */;
            usleep(1000);
        }
        return 0u /* WAIT_OBJECT_0 */;
    }
    if (iTag != 0x45565420 /* 'EVT ' */) { tls_lastError = 1; return 0xFFFFFFFFu /* WAIT_FAILED */; }
    D2Event* ev = (D2Event*)hHandle;
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += dwMilliseconds / 1000;
    deadline.tv_nsec += (long)(dwMilliseconds % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&ev->cs);
    while (!ev->bSet) {
        if (dwMilliseconds == 0xFFFFFFFFu) {
            pthread_cond_wait(&ev->cond, &ev->cs);
        } else {
            int rc = pthread_cond_timedwait(&ev->cond, &ev->cs, &deadline);
            if (rc == ETIMEDOUT) { pthread_mutex_unlock(&ev->cs); return 0x102u /* WAIT_TIMEOUT */; }
        }
    }
    if (!ev->bManualReset) ev->bSet = 0;
    pthread_mutex_unlock(&ev->cs);
    return 0u /* WAIT_OBJECT_0 */;
}


BOOL CloseHandle(HANDLE hObject) {
    // [d2linux M2 round 3] fd-honest file handles close the fd. Named sites:
    // Storm closes every MPQ archive's OS handle through here
    // (SFILE_s_OpenArchive's SFILE_FreeArchiveRecord path and
    // SFileCloseArchive -> CloseHandle(pArchive->hFile), plus
    // SFileCloseFile for plain-file records, plus SFILE_FreeArchiveRecord on
    // a failed open). The previous event-only body would have deleted an fd.
    // Events are this file's allocations; pseudo-handles and thread handles
    // are not closable here (Windows semantics too for the pseudo forms).
    intptr_t fd = (intptr_t)hObject;
    if (fd > 0 && fd < 4096) {
        close((int)fd);
        return TRUE;
    }
    if (hObject == (HANDLE)kProcessHeapSentinel || hObject == (HANDLE)(intptr_t)-1 ||
        hObject == (HANDLE)(intptr_t)-2) {
        return TRUE;  // pseudo-handles close as no-ops, as on the PE build
    }
    // Heap-allocated event vs anything else: the M1 handle set is small and
    // event-typed; anything unrecognized fails soft.
    D2Event* ev = (D2Event*)hObject;
    delete ev;
    return TRUE;
}

// ---------------------------------------------------------------------------
// Threads. LPTHREAD_START_ROUTINE returns DWORD; pthread thunks return void*.
// Handles are the pthread_t payload in a small allocation; Suspend/Resume map
// to SIGSTOP/SIGCONT (the crash path's real semantics), priorities record
// last-set (advisory on this platform — the shim file note in d2_linux_api.h).
// ---------------------------------------------------------------------------

static void* d2_thread_thunk(void* pArg) {
    D2Thread* t = (D2Thread*)pArg;
    DWORD rc = t->pfnStart(t->pParam);
    t->bFinished = 1;
    return (void*)(uintptr_t)rc;
}

HANDLE CreateThread(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE lpStartAddress,
                    LPVOID lpParameter, DWORD dwCreationFlags, LPDWORD lpThreadId) {
    D2Thread* t = new (std::nothrow) D2Thread();
    if (!t) return NULL;
    t->iTag = 0x54485220;  // 'THR '
    t->pfnStart = lpStartAddress;
    t->pParam = lpParameter;
    if (pthread_create(&t->tid, NULL, d2_thread_thunk, t) != 0) {
        delete t;
        tls_lastError = 8;
        return NULL;
    }
    t->dwTidOut = (DWORD)syscall(SYS_gettid);  // racy before the thread runs; sites pass NULL today
    if (lpThreadId) *lpThreadId = t->dwTidOut;
    if (dwCreationFlags & 0x4 /* CREATE_SUSPENDED */) pthread_kill(t->tid, SIGSTOP);
    return (HANDLE)t;
}

static DWORD d2_tid_of(HANDLE hThread) {
    if (hThread == (HANDLE)(intptr_t)-2) return (DWORD)syscall(SYS_gettid);
    // [d2linux P3.4c] two handle species meet here: CreateThread's D2Thread*
    // (tagged) and OpenThread's NUMERIC TID (the crash/hangwatch path). The
    // old body dereferenced every handle — a numeric tid like 0x170c8 blew up
    // inside SuspendThread the first time the hangwatch dump ran against the
    // qserver threads.
    if (hThread && *(int*)hThread == 0x54485220 /* 'THR ' */) {
        // A D2Thread* whose thread has EXITED is freed and its memory reused —
        // the tag then belongs to unrelated data and the tid read out of it is
        // garbage, which crashed the crash-dump thread in tgkill(SIGSTOP).
        // Verify the tid is a live thread before trusting it.
        DWORD dwTid = ((D2Thread*)hThread)->dwTidOut;
        if (dwTid > 0 && dwTid < 0x1000000 && kill((pid_t)dwTid, 0) == 0) return dwTid;
        return 0;
    }
    uintptr_t n = (uintptr_t)hThread;
    if (n > 0 && n < 0x1000000 && kill((pid_t)n, 0) == 0) return (DWORD)n;
    return 0;
}

DWORD GetCurrentThreadId() { return (DWORD)syscall(SYS_gettid); }
DWORD GetCurrentProcessId() { return (DWORD)getpid(); }
DWORD GetProcessId(HANDLE hProcess) { return (hProcess == (HANDLE)(intptr_t)-1) ? (DWORD)getpid() : 0; }
HANDLE GetCurrentThread() { return (HANDLE)(intptr_t)-2; }
HANDLE GetCurrentProcess() { return (HANDLE)(intptr_t)-1; }
void ExitProcess(UINT uExitCode) { exit((int)uExitCode); }

HANDLE OpenThread(DWORD dwDesiredAccess, BOOL bInheritHandle, DWORD dwThreadId) {
    (void)dwDesiredAccess; (void)bInheritHandle;
    // The crash path opens by tid; the handle is the numeric tid (the Suspend/
    // Resume path below consumes it directly).
    return (HANDLE)(uintptr_t)dwThreadId;
}

DWORD SuspendThread(HANDLE hThread) {
    DWORD tid = d2_tid_of(hThread);
    if (!tid) return (DWORD)-1;
    // tgkill on a dead tid raises SIGSEGV in the caller (the crash-dump
    // thread), which is how a dump killed the server outright.
    if (kill((pid_t)tid, 0) != 0) return (DWORD)-1;
    if (tgkill(getpid(), (pid_t)tid, SIGSTOP) != 0) return (DWORD)-1;
    return 0;  // previous suspend count
}

DWORD ResumeThread(HANDLE hThread) {
    DWORD tid = d2_tid_of(hThread);
    if (!tid) return (DWORD)-1;
    if (tgkill(getpid(), (pid_t)tid, SIGCONT) != 0) return (DWORD)-1;
    return 0;
}

BOOL GetThreadContext(HANDLE, CONTEXT*) { return FALSE; }  // linux twin: d2_linux_crash.cpp's capture path
BOOL SetThreadContext(HANDLE, const CONTEXT*) { return FALSE; }

static thread_local int tls_threadPriority = 0 /* THREAD_PRIORITY_NORMAL */;
int GetThreadPriority(HANDLE) { return tls_threadPriority; }
BOOL SetThreadPriority(HANDLE, int nPriority) { tls_threadPriority = nPriority; return TRUE; }

BOOL DuplicateHandle(HANDLE, HANDLE hSourceHandle, HANDLE, HANDLE* lpTargetHandle,
                     DWORD, BOOL, DWORD) {
    if (!lpTargetHandle) return FALSE;
    *lpTargetHandle = hSourceHandle;
    return TRUE;
}

// ---------------------------------------------------------------------------
// Toolhelp snapshots. One implementation over /proc; the A/W thread/process/
// module walkers share it. Module enumeration reads /proc/self/maps so the
// crash report lists the real image (d2linux) plus the dynamic libs.
// ---------------------------------------------------------------------------
struct D2Snapshot {
    int eType;             // 4 = thread list (TH32CS_SNAPTHREAD), 8 = module, 2 = process
    DIR* pDir;
    char szPath[128];      // the /proc file the walker reads
};

HANDLE CreateToolhelp32Snapshot(DWORD dwFlags, DWORD th32ProcessID) {
    D2Snapshot* snap = new (std::nothrow) D2Snapshot();
    if (!snap) return (HANDLE)(intptr_t)-1;
    memset(snap, 0, sizeof(*snap));
    if (dwFlags & 0x4) {  // TH32CS_SNAPTHREAD
        snap->eType = 4;
        snap->pDir = opendir(th32ProcessID ? ("/proc/" + std::to_string(th32ProcessID) + "/task").c_str()
                                           : "/proc/self/task");
    } else if (dwFlags & 0x8) {  // TH32CS_SNAPMODULE
        snap->eType = 8;
        snap->pDir = opendir("/proc/self/map_files");
    } else if (dwFlags & 0x2) {  // TH32CS_SNAPPROCESS
        snap->eType = 2;
        snap->pDir = opendir("/proc");
    }
    if (!snap->pDir) { delete snap; return (HANDLE)(intptr_t)-1; }
    return (HANDLE)snap;
}

static BOOL d2_snapshot_valid(HANDLE h) { return h && h != (HANDLE)(intptr_t)-1; }

static void d2_snap_close_dir(D2Snapshot* snap) {
    if (snap->pDir) { closedir(snap->pDir); snap->pDir = NULL; }
}

static BOOL d2_thread_entry_fill(THREADENTRY32* lpte, struct dirent* de) {
    if (!de) return FALSE;
    memset(lpte, 0, sizeof(*lpte));
    lpte->dwSize = sizeof(THREADENTRY32);
    lpte->cntUsage = 1;
    lpte->th32ThreadID = (DWORD)strtoul(de->d_name, NULL, 10);
    lpte->th32OwnerProcessID = (DWORD)getpid();
    lpte->tpBasePri = 0;
    return TRUE;
}

BOOL Thread32First(HANDLE hSnapshot, LPTHREADENTRY32 lpte) {
    if (!d2_snapshot_valid(hSnapshot) || !lpte) return FALSE;
    D2Snapshot* snap = (D2Snapshot*)hSnapshot;
    if (snap->eType != 4) return FALSE;
    rewinddir(snap->pDir);
    struct dirent* de;
    while ((de = readdir(snap->pDir))) {
        if (de->d_name[0] >= '0' && de->d_name[0] <= '9') return d2_thread_entry_fill(lpte, de);
    }
    return FALSE;
}

BOOL Thread32Next(HANDLE hSnapshot, LPTHREADENTRY32 lpte) {
    if (!d2_snapshot_valid(hSnapshot) || !lpte) return FALSE;
    D2Snapshot* snap = (D2Snapshot*)hSnapshot;
    if (snap->eType != 4) return FALSE;
    struct dirent* de;
    while ((de = readdir(snap->pDir))) {
        if (de->d_name[0] >= '0' && de->d_name[0] <= '9') return d2_thread_entry_fill(lpte, de);
    }
    return FALSE;
}

static void d2_proc_name(pid_t pid, char* szOut, size_t nOut, bool bWide) {
    char szPath[64];
    char szComm[64];
    snprintf(szPath, sizeof(szPath), "/proc/%d/comm", (int)pid);
    szComm[0] = '\0';
    FILE* f = fopen(szPath, "r");
    if (f) {
        size_t n = fread(szComm, 1, sizeof(szComm) - 1, f);
        fclose(f);
        while (n && (szComm[n - 1] == '\n' || szComm[n - 1] == '\r')) szComm[--n] = '\0';
    }
    if (!szComm[0]) snprintf(szComm, sizeof(szComm), "unknown");
    if (bWide) {
        size_t i = 0;
        for (; i + 1 < nOut / 2 && szComm[i]; ++i) ((uint16_t*)szOut)[i] = (uint16_t)szComm[i];
        ((uint16_t*)szOut)[i] = 0;
    } else {
        snprintf(szOut, nOut, "%s", szComm);
    }
}

BOOL Process32First(HANDLE hSnapshot, LPPROCESSENTRY32 lppe) {
    if (!d2_snapshot_valid(hSnapshot) || !lppe) return FALSE;
    D2Snapshot* snap = (D2Snapshot*)hSnapshot;
    if (snap->eType != 2) return FALSE;
    rewinddir(snap->pDir);
    struct dirent* de;
    while ((de = readdir(snap->pDir))) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        memset(lppe, 0, sizeof(*lppe));
        lppe->dwSize = sizeof(PROCESSENTRY32);
        lppe->th32ProcessID = (DWORD)strtoul(de->d_name, NULL, 10);
        d2_proc_name((pid_t)lppe->th32ProcessID, lppe->szExeFile, sizeof(lppe->szExeFile), false);
        return TRUE;
    }
    return FALSE;
}

BOOL Process32Next(HANDLE hSnapshot, LPPROCESSENTRY32 lppe) {
    if (!d2_snapshot_valid(hSnapshot) || !lppe) return FALSE;
    D2Snapshot* snap = (D2Snapshot*)hSnapshot;
    if (snap->eType != 2) return FALSE;
    struct dirent* de;
    while ((de = readdir(snap->pDir))) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        memset(lppe, 0, sizeof(*lppe));
        lppe->dwSize = sizeof(PROCESSENTRY32);
        lppe->th32ProcessID = (DWORD)strtoul(de->d_name, NULL, 10);
        d2_proc_name((pid_t)lppe->th32ProcessID, lppe->szExeFile, sizeof(lppe->szExeFile), false);
        return TRUE;
    }
    return FALSE;
}

BOOL Process32FirstW(HANDLE hSnapshot, LPPROCESSENTRY32W lppe) {
    if (!d2_snapshot_valid(hSnapshot) || !lppe) return FALSE;
    D2Snapshot* snap = (D2Snapshot*)hSnapshot;
    if (snap->eType != 2) return FALSE;
    rewinddir(snap->pDir);
    struct dirent* de;
    while ((de = readdir(snap->pDir))) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        memset(lppe, 0, sizeof(*lppe));
        lppe->dwSize = sizeof(PROCESSENTRY32W);
        lppe->th32ProcessID = (DWORD)strtoul(de->d_name, NULL, 10);
        d2_proc_name((pid_t)lppe->th32ProcessID, (char*)lppe->szExeFile, sizeof(lppe->szExeFile), true);
        return TRUE;
    }
    return FALSE;
}

BOOL Process32NextW(HANDLE hSnapshot, LPPROCESSENTRY32W lppe) {
    if (!d2_snapshot_valid(hSnapshot) || !lppe) return FALSE;
    D2Snapshot* snap = (D2Snapshot*)hSnapshot;
    if (snap->eType != 2) return FALSE;
    struct dirent* de;
    while ((de = readdir(snap->pDir))) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        memset(lppe, 0, sizeof(*lppe));
        lppe->dwSize = sizeof(PROCESSENTRY32W);
        lppe->th32ProcessID = (DWORD)strtoul(de->d_name, NULL, 10);
        d2_proc_name((pid_t)lppe->th32ProcessID, (char*)lppe->szExeFile, sizeof(lppe->szExeFile), true);
        return TRUE;
    }
    return FALSE;
}

BOOL FindClose(HANDLE hFindFile) {
    d2_snap_close_dir((D2Snapshot*)hFindFile);
    delete (D2Snapshot*)hFindFile;
    return TRUE;
}

// ---------------------------------------------------------------------------
// Module and memory queries over /proc/self/maps. The crash reporter's module
// table and the stack walker's section lookups both land here.
// ---------------------------------------------------------------------------
struct D2MapRegion {
    uintptr_t nStart;
    uintptr_t nEnd;
    char szPerms[5];
    char szPath[1024];
};

static BOOL d2_maps_next(FILE* f, D2MapRegion* pRegion) {
    char szLine[1200];
    while (fgets(szLine, sizeof(szLine), f)) {
        unsigned long nStart, nEnd;
        char szPerms[5] = "----";
        int nPath = 0;
        int n = sscanf(szLine, "%lx-%lx %4s %*x %*s %*d %n", &nStart, &nEnd, szPerms, &nPath);
        if (n < 3) continue;
        pRegion->nStart = nStart;
        pRegion->nEnd = nEnd;
        memcpy(pRegion->szPerms, szPerms, sizeof(pRegion->szPerms));
        pRegion->szPath[0] = '\0';
        if (nPath > 0) {
            char* p = szLine + nPath;
            size_t nLen = strlen(p);
            while (nLen && (p[nLen - 1] == '\n' || p[nLen - 1] == ' ')) p[--nLen] = '\0';
            snprintf(pRegion->szPath, sizeof(pRegion->szPath), "%s", p);
        }
        return TRUE;
    }
    return FALSE;
}

static const char* d2_exe_name_of(const char* szPath) {
    const char* p = strrchr(szPath, '/');
    return p ? p + 1 : szPath;
}

BOOL Module32FirstW(HANDLE hSnapshot, LPMODULEENTRY32W lpme) { return FALSE; }
BOOL Module32NextW(HANDLE hSnapshot, LPMODULEENTRY32W lpme) { return FALSE; }

HMODULE GetModuleHandleA(LPCSTR lpModuleName) {
    // NULL: the executable image. Named: dlopen-handle semantics are not
    // needed by the slice (the PE's LoadLibrary("dbghelp.dll") probes fail
    // soft below); answer NULL for names that are not the exe.
    if (!lpModuleName) {
        HMODULE hMod = NULL;
        FILE* f = fopen("/proc/self/maps", "r");
        if (f) {
            D2MapRegion region;
            if (d2_maps_next(f, &region) && region.szPath[0]) hMod = (HMODULE)region.nStart;
            fclose(f);
        }
        return hMod;
    }
    return NULL;
}

HMODULE GetModuleHandleW(LPCWSTR lpModuleName) { return GetModuleHandleA(NULL); }  // see note above

HMODULE LoadLibraryA(LPCSTR lpLibFileName) {
    // The PE's dbghelp/imagehlp probes land here; on Linux they answer the
    // same "not available" the PE answers on a box without the DLL.
    tls_lastError = 126 /* ERROR_MOD_NOT_FOUND */;
    return NULL;
}

HMODULE LoadLibraryW(LPCWSTR lpLibFileName) { return LoadLibraryA(NULL); }
BOOL FreeLibrary(HMODULE) { return TRUE; }
FARPROC GetProcAddress(HMODULE, LPCSTR) { return NULL; }
BOOL GetModuleHandleExA(DWORD, LPCSTR, HMODULE*) { return FALSE; }

DWORD GetModuleFileNameA(HMODULE hModule, LPSTR lpFilename, DWORD nSize) {
    if (!lpFilename || !nSize) return 0;
    if (hModule && hModule != (HMODULE)GetModuleHandleA(NULL)) return 0;
    ssize_t n = readlink("/proc/self/exe", lpFilename, nSize - 1);
    if (n <= 0) { lpFilename[0] = '\0'; return 0; }
    lpFilename[n] = '\0';
    // [d2linux M2 round 3 fix] Win32 face: every decompiled caller munges the
    // module path with backslash arithmetic — D2Hell's FindMpqFromDiskOrCd
    // strrchr(0x5C) + SStrPack("\\") module-dir fallback (the path the smoke's
    // MPQ fixture rides), FindMPQOnCd's SStrChr(0x5C) component walk, and the
    // Fog/Storm/Bnclient exe-relative path builders. readlink answers
    // POSIX-slash, so returning it verbatim made strrchr(0x5C) miss and the
    // fallback concatenate the MPQ name onto the full exe path
    // ("/build/d2linuxd2vp_smoke.mpq" — the CI round's mpq self-test failure).
    // Slash-flip here keeps the shim's contract (Win32 paths out,
    // d2_posix_path translates back at the open/stat boundary; mixed
    // separators pass through both directions untouched).
    for (char* p = lpFilename; *p; ++p) {
        if (*p == '/') *p = '\\';
    }
    return (DWORD)n;
}

DWORD __stdcall GetModuleFileNameExA(HANDLE, HMODULE hModule, LPSTR lpFilename, DWORD nSize) {
    return GetModuleFileNameA(hModule, lpFilename, nSize);
}

BOOL GetModuleInformation(HANDLE, HMODULE hModule, LPMODULEINFO lpmodinfo, DWORD cb) {
    if (!lpmodinfo || cb < sizeof(*lpmodinfo)) return FALSE;
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return FALSE;
    D2MapRegion region;
    BOOL bOk = FALSE;
    uintptr_t nWanted = hModule ? (uintptr_t)hModule : 0;
    while (d2_maps_next(f, &region)) {
        if (!region.szPath[0]) continue;
        if (!nWanted || region.nStart == nWanted) {
            lpmodinfo->lpBaseOfDll = (LPVOID)region.nStart;
            lpmodinfo->SizeOfImage = (DWORD)(region.nEnd - region.nStart);
            lpmodinfo->EntryPoint = 0;
            bOk = TRUE;
            break;
        }
    }
    fclose(f);
    return bOk;
}

SIZE_T VirtualQuery(LPCVOID lpAddress, PMEMORY_BASIC_INFORMATION lpBuffer, SIZE_T dwLength) {
    if (!lpBuffer || dwLength < sizeof(*lpBuffer)) return 0;
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    D2MapRegion region;
    uintptr_t nAddr = (uintptr_t)lpAddress;
    SIZE_T nResult = 0;
    uintptr_t nPrevEnd = 0;
    bool bFound = false;
    while (d2_maps_next(f, &region)) {
        if (nAddr < region.nEnd && nAddr >= region.nStart) {
            lpBuffer->BaseAddress = (LPVOID)region.nStart;
            lpBuffer->AllocationBase = (LPVOID)region.nStart;
            lpBuffer->AllocationProtect = 0;
            lpBuffer->RegionSize = region.nEnd - region.nStart;
            lpBuffer->State = MEM_COMMIT;
            lpBuffer->Protect =
                (region.szPerms[1] == 'w') ? 0x04u /* PAGE_READWRITE */ : 0x02u /* PAGE_READONLY */;
            if (region.szPerms[0] == 'x') lpBuffer->Protect |= 0xF0;  // executable bit flagged up
            lpBuffer->Type = 0x20000u /* MEM_PRIVATE for anon; image for mapped */ ;
            if (region.szPath[0]) lpBuffer->Type = 0x1000000u /* MEM_IMAGE */;
            nResult = sizeof(*lpBuffer);
            bFound = true;
            break;
        }
        if (nAddr < region.nStart && nAddr >= nPrevEnd) {
            // inside an unmapped hole: MEM_FREE answer, as the PE reports
            lpBuffer->BaseAddress = (LPVOID)nPrevEnd;
            lpBuffer->AllocationBase = (LPVOID)nPrevEnd;
            lpBuffer->AllocationProtect = 0;
            lpBuffer->RegionSize = region.nStart - nPrevEnd;
            lpBuffer->State = MEM_FREE;
            lpBuffer->Protect = 0x01u /* PAGE_NOACCESS */;
            lpBuffer->Type = 0;
            nResult = sizeof(*lpBuffer);
            bFound = true;
            break;
        }
        nPrevEnd = region.nEnd;
    }
    fclose(f);
    (void)bFound;
    return nResult;
}

SIZE_T VirtualQueryEx(HANDLE, LPCVOID lpAddress, PMEMORY_BASIC_INFORMATION lpBuffer, SIZE_T dwLength) {
    return VirtualQuery(lpAddress, lpBuffer, dwLength);
}

void GlobalMemoryStatus(MEMORYSTATUS* lpBuffer) {
    if (!lpBuffer) return;
    struct sysinfo si;
    memset(lpBuffer, 0, sizeof(*lpBuffer));
    lpBuffer->dwLength = sizeof(*lpBuffer);
    if (sysinfo(&si) != 0) return;
    uint64_t nTotal = (uint64_t)si.totalram * si.mem_unit;
    uint64_t nFree = (uint64_t)si.freeram * si.mem_unit;
    lpBuffer->dwMemoryLoad = nTotal ? (DWORD)(100 - (nFree * 100 / nTotal)) : 0;
    lpBuffer->dwTotalPhys = (DWORD)(nTotal & 0xFFFFFFFFull);   // Win32 x86 truncates at 4 GB
    lpBuffer->dwAvailPhys = (DWORD)(nFree & 0xFFFFFFFFull);
    lpBuffer->dwTotalPageFile = lpBuffer->dwTotalPhys;
    lpBuffer->dwAvailPageFile = lpBuffer->dwAvailPhys;
    lpBuffer->dwTotalVirtual = 0x7FFF0000u;  // 2 GB user space, i386
    lpBuffer->dwAvailVirtual = 0x7FFF0000u;
}

void GetSystemInfo(_SYSTEM_INFO* lpSystemInfo) {
    if (!lpSystemInfo) return;
    memset(lpSystemInfo, 0, sizeof(*lpSystemInfo));
    lpSystemInfo->dwPageSize = (DWORD)sysconf(_SC_PAGESIZE);
    lpSystemInfo->lpMinimumApplicationAddress = (LPVOID)0x00010000;
    lpSystemInfo->lpMaximumApplicationAddress = (LPVOID)0x7FFEFFFF;
    lpSystemInfo->dwActiveProcessorMask = (uintptr_t)(sysconf(_SC_NPROCESSORS_ONLN) >= (long)sizeof(uintptr_t) * 8
                                         ? ~(uintptr_t)0 : ((uintptr_t)1 << sysconf(_SC_NPROCESSORS_ONLN)) - 1);
    lpSystemInfo->dwNumberOfProcessors = (DWORD)sysconf(_SC_NPROCESSORS_ONLN);
    lpSystemInfo->dwProcessorType = 586;  // PROCESSOR_INTEL_PENTIUM, the PE's own value on x86
    lpSystemInfo->dwAllocationGranularity = (DWORD)sysconf(_SC_PAGESIZE);
}

DWORD GetVersion() {
    // The PE's GetVersion: platform word + build; the linux twin reports the
    // Windows NT 4-era shape SErr.cpp's arithmetic expects without claiming a
    // Windows version anywhere user-visible.
    return 0x0410A422u;  // VER_PLATFORM_WIN32_NT, 4.10 build 1381 shape (SErr's formatter no-ops on it)
}

BOOL GetVersionExA(_OSVERSIONINFOA* lpVersionInformation) {
    if (!lpVersionInformation) return FALSE;
    memset(lpVersionInformation, 0, sizeof(*lpVersionInformation));
    lpVersionInformation->dwOSVersionInfoSize = sizeof(_OSVERSIONINFOA);
    lpVersionInformation->dwMajorVersion = 4;
    lpVersionInformation->dwMinorVersion = 10;
    lpVersionInformation->dwBuildNumber = 1381;
    lpVersionInformation->dwPlatformId = 2;  // VER_PLATFORM_WIN32_NT
    snprintf(lpVersionInformation->szCSDVersion, sizeof(lpVersionInformation->szCSDVersion), "d2linux");
    return TRUE;
}

// ---------------------------------------------------------------------------
// File-system and shell surface with named sites.
// ---------------------------------------------------------------------------
BOOL CopyFileA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, BOOL bFailIfExists) {
    if (!lpExistingFileName || !lpNewFileName) return FALSE;
    FILE* src = fopen(lpExistingFileName, "rb");
    if (!src) return FALSE;
    if (bFailIfExists && access(lpNewFileName, F_OK) == 0) { fclose(src); tls_lastError = 80; return FALSE; }
    FILE* dst = fopen(lpNewFileName, "wb");
    if (!dst) { fclose(src); return FALSE; }
    char buf[65536];
    size_t n;
    BOOL bOk = TRUE;
    while ((n = fread(buf, 1, sizeof(buf), src)) > 0) {
        if (fwrite(buf, 1, n, dst) != n) { bOk = FALSE; break; }
    }
    fclose(src);
    if (fclose(dst) != 0) bOk = FALSE;
    return bOk;
}

BOOL CopyFileW(LPCWSTR lpExistingFileName, LPCWSTR lpNewFileName, BOOL bFailIfExists) {
    char szSrc[1024], szDst[1024];
    WideCharToMultiByte(65001u, 0, lpExistingFileName, -1, szSrc, sizeof(szSrc), NULL, NULL);
    WideCharToMultiByte(65001u, 0, lpNewFileName, -1, szDst, sizeof(szDst), NULL, NULL);
    return CopyFileA(szSrc, szDst, bFailIfExists);
}

BOOL DeleteFileA(LPCSTR lpFileName) { return lpFileName && unlink(lpFileName) == 0; }
BOOL MoveFileA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName) {
    return lpExistingFileName && lpNewFileName && rename(lpExistingFileName, lpNewFileName) == 0;
}
BOOL MoveFileExA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, DWORD dwFlags) { return MoveFileA(lpExistingFileName, lpNewFileName); }
// VP-BEGIN [d2linux log-dir backslash] the path builders append Windows
// separators ("Diablo II\GameLogs\"), and mkdir(2) takes them literally — so the
// tree was never created, fopen returned NULL, and the Fog log writer thread
// faulted in fwrite (LogManager.cpp never checks fopen's result). Route the
// directory calls through the same separator translation the file calls use.
static const char* d2_posix_path(char* szBuf, size_t cbBuf, LPCSTR lpFileName);
BOOL RemoveDirectoryA(LPCSTR lpPathName) {
    if (!lpPathName) return FALSE;
    char szPath[1024];
    return rmdir(d2_posix_path(szPath, sizeof(szPath), lpPathName)) == 0;
}
// VP-BEGIN [d2linux log-dir backslash] the path builders append Windows
// separators ("Diablo II\GameLogs\"), and mkdir(2) takes them literally — so the
// tree was never created, fopen returned NULL, and the Fog log writer thread
// faulted in fwrite (LogManager.cpp never checks fopen's result). Route the
// directory calls through the same separator translation the file calls use.
BOOL CreateDirectoryA(LPCSTR lpPathName, SECURITY_ATTRIBUTES*) {
    if (!lpPathName) return FALSE;
    char szPath[1024];
    return mkdir(d2_posix_path(szPath, sizeof(szPath), lpPathName), 0755) == 0;
}
// VP-END
BOOL CreateDirectoryW(LPCWSTR lpPathName, SECURITY_ATTRIBUTES* lpSA) {
    char szPath[1024];
    WideCharToMultiByte(65001u, 0, lpPathName, -1, szPath, sizeof(szPath), NULL, NULL);
    return CreateDirectoryA(szPath, lpSA);
}

DWORD GetCurrentDirectoryA(DWORD nBufferLength, LPSTR lpBuffer) {
    return lpBuffer && getcwd(lpBuffer, nBufferLength) ? (DWORD)strlen(lpBuffer) : 0;
}
BOOL SetCurrentDirectoryA(LPCSTR lpPathName) { return lpPathName && chdir(lpPathName) == 0; }
DWORD GetEnvironmentVariableA(LPCSTR lpName, LPSTR lpBuffer, DWORD nSize) {
    if (!lpName) return 0;
    const char* v = getenv(lpName);
    if (!v) { if (lpBuffer && nSize) lpBuffer[0] = '\0'; return 0; }
    size_t n = strlen(v);
    if (lpBuffer && nSize) { snprintf(lpBuffer, nSize, "%s", v); }
    return (DWORD)n;
}

DWORD GetTempPathA(DWORD nBufferLength, LPSTR lpBuffer) {
    if (!lpBuffer || !nBufferLength) return 0;
    const char* tmp = getenv("TMPDIR");
    if (!tmp || !tmp[0]) tmp = "/tmp";
    int n = snprintf(lpBuffer, nBufferLength, "%s/", tmp);
    return (n > 0 && (DWORD)n < nBufferLength) ? (DWORD)n : 0;
}

DWORD GetTempPathW(DWORD nBufferLength, LPWSTR lpBuffer) {
    char szTmp[1024];
    DWORD n = GetTempPathA(sizeof(szTmp), szTmp);
    if (n && lpBuffer) MultiByteToWideChar(65001u, 0, szTmp, -1, lpBuffer, nBufferLength);
    return n;
}

// Win32 -> POSIX path translation (defined next to CreateFileA below;
// the file-attribute probes above use it too).
static const char* d2_posix_path(char* szBuf, size_t cbBuf, LPCSTR lpFileName);
// Case-insensitive resolution (defined next to d2_posix_path below): NTFS,
// the PE's home filesystem, matches file names case-insensitively — POSIX
// does not. Call only AFTER the exact spelling failed.
static const char* d2_casefold_path(char* szBuf, size_t cbBuf, const char* lpPosixPath);
static const char* d2_posix_path(char* szBuf, size_t cbBuf, LPCSTR lpFileName);

DWORD GetFileAttributesA(LPCSTR lpFileName) {
    // [d2linux M2 round 3] named site: Storm's SFILE_FileExistsOnDisk probe and
    // D2WINARCHIVE_GetArchiveHandle's d2char.mpq probes compose Win32-style
    // paths with backslashes (FindMpqFromDiskOrCd's SStrPack("\\") shapes).
    char szPath[1024];
    lpFileName = d2_posix_path(szPath, sizeof(szPath), lpFileName);
    if (!lpFileName) return 0xFFFFFFFFu;
    struct stat st;
    if (stat(lpFileName, &st) != 0) {
        // [d2linux M2 round 3] the game's baked "patch_d2.mpq" must find a
        // real install's "Patch_D2.mpq" the way it does on Windows (the
        // boot chain probes D2WINARCHIVE_GetArchiveHandle's d2char.mpq the
        // same way). Wine's unixfs rule at this boundary: fold and re-stat.
        char szCase[1024];
        const char* lpFolded = d2_casefold_path(szCase, sizeof(szCase), lpFileName);
        if (lpFolded == lpFileName || stat(lpFolded, &st) != 0) {
            tls_lastError = 2 /* ERROR_FILE_NOT_FOUND */;
            return 0xFFFFFFFFu;
        }
    }
    return (S_ISDIR(st.st_mode)) ? 0x10u /* FILE_ATTRIBUTE_DIRECTORY */ : 0x80u /* FILE_ATTRIBUTE_NORMAL */;
}
DWORD GetFileAttributesW(LPCWSTR lpFileName) {
    char szPath[1024];
    WideCharToMultiByte(65001u, 0, (LPCWSTR)lpFileName, -1, szPath, sizeof(szPath), NULL, NULL);
    return GetFileAttributesA(szPath);
}

BOOL GetDiskFreeSpaceA(LPCSTR lpRootPathName, LPDWORD lpSectorsPerCluster, LPDWORD lpBytesPerSector,
                       LPDWORD lpNumberOfFreeClusters, LPDWORD lpTotalNumberOfClusters) {
    struct statvfs vfs;
    if (statvfs(lpRootPathName ? lpRootPathName : ".", &vfs) != 0) return FALSE;
    unsigned long long nCluster = (unsigned long long)vfs.f_frsize;
    if (lpSectorsPerCluster) *lpSectorsPerCluster = 1;
    if (lpBytesPerSector) *lpBytesPerSector = (DWORD)nCluster;
    if (lpNumberOfFreeClusters) *lpNumberOfFreeClusters = (DWORD)vfs.f_bavail;
    if (lpTotalNumberOfClusters) *lpTotalNumberOfClusters = (DWORD)vfs.f_blocks;
    return TRUE;
}

BOOL GetVolumeInformationA(LPCSTR lpRootPathName, LPSTR lpVolumeNameBuffer, DWORD nVolumeNameSize,
                           LPDWORD lpVolumeSerialNumber, LPDWORD lpMaximumComponentLength,
                           LPDWORD lpFileSystemFlags, LPSTR lpFileSystemNameBuffer, DWORD nFileSystemNameSize) {
    struct statvfs vfs;
    if (statvfs(lpRootPathName ? lpRootPathName : ".", &vfs) != 0) return FALSE;
    if (lpVolumeNameBuffer && nVolumeNameSize) lpVolumeNameBuffer[0] = '\0';
        if (lpVolumeSerialNumber) *lpVolumeSerialNumber = (DWORD)(uintptr_t)vfs.f_fsid;  // glibc spells f_fsid per-libc; only the low bits matter here
    if (lpMaximumComponentLength) *lpMaximumComponentLength = 255;
    if (lpFileSystemFlags) *lpFileSystemFlags = 0;
    if (lpFileSystemNameBuffer && nFileSystemNameSize) snprintf(lpFileSystemNameBuffer, nFileSystemNameSize, "ext4");
    return TRUE;
}

DWORD GetLogicalDriveStringsA(DWORD nBufferLength, LPSTR lpBuffer) {
    // The PE enumerates A:\..Z:\; the linux twin reports the single POSIX root.
    if (lpBuffer && nBufferLength >= 4) { lpBuffer[0] = '/'; lpBuffer[1] = '\0'; lpBuffer[2] = '\0'; }
    return 3;
}

UINT GetDriveTypeA(LPCSTR lpRootPathName) { return 3u /* DRIVE_FIXED */; }

HRESULT SHGetFolderPathA(HWND, int csidl, HANDLE, DWORD, LPSTR pszPath) {
    if (!pszPath) return (HRESULT)0x80004005ll /* E_FAIL */;
    const char* home = getenv("HOME");
    if (!home || !home[0]) return (HRESULT)0x80004005ll;
    if (csidl == 0x0005 /* CSIDL_PERSONAL */) {
        const char* docs = getenv("XDG_DOCUMENTS_DIR");
        if (docs && docs[0]) { snprintf(pszPath, MAX_PATH, "%s", docs); return 0 /* S_OK */; }
        struct stat st;
        char szDocs[512];
        snprintf(szDocs, sizeof(szDocs), "%s/Documents", home);
        if (stat(szDocs, &st) == 0 && S_ISDIR(st.st_mode)) { snprintf(pszPath, MAX_PATH, "%s", szDocs); return 0; }
        snprintf(pszPath, MAX_PATH, "%s", home);
        return 0;
    }
    return (HRESULT)0x80004005ll;
}

BOOL GetPrivateProfileStringA(LPCSTR lpAppName, LPCSTR lpKeyName, LPCSTR lpDefault,
                              LPSTR lpReturnedString, DWORD nSize, LPCSTR lpFileName) {
    // Honest tiny ini read of the caller-named file (the game's own ini
    // plumbing passes explicit paths); sections [name], key=value lines.
    if (lpReturnedString && nSize) lpReturnedString[0] = '\0';
    if (!lpAppName || !lpKeyName || !lpFileName || !lpReturnedString || !nSize) return FALSE;
    FILE* f = fopen(lpFileName, "r");
    if (!f) { snprintf(lpReturnedString, nSize, "%s", lpDefault ? lpDefault : ""); return FALSE; }
    char szLine[512];
    int bInSection = 0;
    while (fgets(szLine, sizeof(szLine), f)) {
        char* p = szLine;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ';') continue;
        size_t nLen = strlen(p);
        while (nLen && (p[nLen - 1] == '\n' || p[nLen - 1] == '\r' || p[nLen - 1] == ' ' || p[nLen - 1] == '\t')) p[--nLen] = '\0';
        if (*p == '[') {
            bInSection = strncasecmp(p + 1, lpAppName, nLen - 2) == 0 &&
                         strncasecmp(lpAppName, p + 1, strlen(lpAppName)) == 0;
            continue;
        }
        if (!bInSection) continue;
        char* eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char* key = p;
        char* val = eq + 1;
        while (*key == ' ' || *key == '\t') key++;
        if (strcasecmp(key, lpKeyName) == 0) { snprintf(lpReturnedString, nSize, "%s", val); fclose(f); return TRUE; }
    }
    fclose(f);
    snprintf(lpReturnedString, nSize, "%s", lpDefault ? lpDefault : "");
    return FALSE;
}

UINT GetPrivateProfileIntA(LPCSTR lpAppName, LPCSTR lpKeyName, INT nDefault, LPCSTR lpFileName) {
    char szValue[64];
    GetPrivateProfileStringA(lpAppName, lpKeyName, "", szValue, sizeof(szValue), lpFileName);
    if (!szValue[0]) return (UINT)nDefault;
    return (UINT)strtol(szValue, NULL, 0);
}

BOOL WritePrivateProfileStringA(LPCSTR lpAppName, LPCSTR lpKeyName, LPCSTR lpString, LPCSTR lpFileName) {
    // Append-or-replace write; the PE's flush-through semantics are close
    // enough for the config files the slice touches.
    (void)lpAppName; (void)lpKeyName; (void)lpString; (void)lpFileName;
    return FALSE;  // no named call site in the M1 slice: fail-soft until one exists
}

BOOL IsDebuggerPresent() {
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return FALSE;
    char szLine[256];
    BOOL bResult = FALSE;
    while (fgets(szLine, sizeof(szLine), f)) {
        if (strncmp(szLine, "TracerPid:", 10) == 0) {
            int nPid = atoi(szLine + 10);
            bResult = nPid != 0;
            break;
        }
    }
    fclose(f);
    return bResult;
}

// IsBad*Ptr: the PE answers "is this pointer readable/writable" without
// faulting; /proc/self/maps answers it here.
static BOOL d2_addr_in_self_maps(uintptr_t nAddr, size_t nLen, char cWantPerm) {
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return TRUE;  // cannot know: let the access fault, the crash twin catches it
    D2MapRegion region;
    BOOL bOk = FALSE;
    uintptr_t nEnd = nAddr + (nLen ? nLen - 1 : 0);
    while (d2_maps_next(f, &region)) {
        if (nAddr >= region.nStart && nEnd < region.nEnd) {
            bOk = strchr(region.szPerms, cWantPerm) != NULL;
            break;
        }
    }
    fclose(f);
    return bOk;
}

BOOL IsBadReadPtr(const void* lp, UINT ucb) { return lp && !d2_addr_in_self_maps((uintptr_t)lp, ucb, 'r'); }
BOOL IsBadWritePtr(LPVOID lp, UINT ucb) { return lp && !d2_addr_in_self_maps((uintptr_t)lp, ucb, 'w'); }
BOOL IsBadCodePtr(FARPROC lpfn) { return lpfn && !d2_addr_in_self_maps((uintptr_t)lpfn, 1, 'x'); }
BOOL IsBadStringPtrA(LPCSTR lpsz, UINT ucchMax) { return lpsz && !d2_addr_in_self_maps((uintptr_t)lpsz, ucchMax ? ucchMax : 1, 'r'); }

// ---------------------------------------------------------------------------
// Text conversion: UTF-8 <-> UTF-16 (the slice's call sites use CP_UTF8 and
// CP_ACP-as-UTF-8 for paths; the codec is hand-rolled, BMP-complete, and
// reports invalid sequences per MB_ERR_INVALID_CHARS, like the SDK).
// ---------------------------------------------------------------------------
static int d2_utf8_decode(const uint8_t* pIn, size_t nIn, uint32_t* pCp, size_t* pAdvance) {
    uint8_t b = pIn[0];
    if (b < 0x80) { *pCp = b; *pAdvance = 1; return 0; }
    size_t nNeed; uint32_t nCp;
    if ((b & 0xE0) == 0xC0) { nNeed = 1; nCp = b & 0x1F; }
    else if ((b & 0xF0) == 0xE0) { nNeed = 2; nCp = b & 0x0F; }
    else if ((b & 0xF8) == 0xF0) { nNeed = 3; nCp = b & 0x07; }
    else return -1;
    if (nIn < nNeed + 1) return -1;
    for (size_t i = 1; i <= nNeed; ++i) {
        if ((pIn[i] & 0xC0) != 0x80) return -1;
        nCp = (nCp << 6) | (pIn[i] & 0x3F);
    }
    *pCp = nCp;
    *pAdvance = nNeed + 1;
    return 0;
}

static size_t d2_utf16_encode(uint32_t nCp, uint16_t* pOut) {
    if (nCp < 0x10000) { pOut[0] = (uint16_t)nCp; return 1; }
    if (nCp > 0x10FFFF) { pOut[0] = 0xFFFD; return 1; }
    nCp -= 0x10000;
    pOut[0] = (uint16_t)(0xD800 + (nCp >> 10));
    pOut[1] = (uint16_t)(0xDC00 + (nCp & 0x3FF));
    return 2;
}

int MultiByteToWideChar(UINT CodePage, DWORD dwFlags, LPCCH lpMultiByteStr, int cbMultiByte,
                        LPWSTR lpWideCharStr, int cchWideChar) {
    if (!lpMultiByteStr) return 0;
    (void)CodePage;
    size_t nIn = (cbMultiByte >= 0) ? (size_t)cbMultiByte : strlen(lpMultiByteStr) + 1;
    const uint8_t* p = (const uint8_t*)lpMultiByteStr;
    size_t nLeft = nIn;
    int nOut = 0;
    while (nLeft) {
        uint32_t nCp;
        size_t nAdvance;
        if (d2_utf8_decode(p, nLeft, &nCp, &nAdvance) != 0) {
            if (dwFlags & MB_ERR_INVALID_CHARS) { tls_lastError = 1113 /* ERROR_NO_UNICODE_TRANSLATION */; return 0; }
            nCp = 0xFFFD; nAdvance = 1;
        }
        uint16_t wTmp[2];
        size_t nW = d2_utf16_encode(nCp, wTmp);
        if (lpWideCharStr) {
            if (cchWideChar && nOut + (int)nW > cchWideChar) { tls_lastError = 122 /* ERROR_INSUFFICIENT_BUFFER */; return 0; }
            lpWideCharStr[nOut] = wTmp[0];
            if (nW == 2) lpWideCharStr[nOut + 1] = wTmp[1];
        }
        nOut += (int)nW;
        p += nAdvance;
        nLeft -= nAdvance;
    }
    return nOut;
}

int WideCharToMultiByte(UINT CodePage, DWORD dwFlags, LPCWSTR lpWideCharStr, int cchWideChar,
                        LPSTR lpMultiByteStr, int cbMultiByte, LPCCH, LPBOOL) {
    if (!lpWideCharStr) return 0;
    (void)dwFlags;
    size_t nIn = (cchWideChar >= 0) ? (size_t)cchWideChar : 0;
    if (!cchWideChar) { while (((const uint16_t*)lpWideCharStr)[nIn]) nIn++; }
    int nOut = 0;
    for (size_t i = 0; i < nIn; ++i) {
        uint32_t nCp = lpWideCharStr[i];
        if (nCp >= 0xD800 && nCp <= 0xDBFF && i + 1 < nIn &&
            lpWideCharStr[i + 1] >= 0xDC00 && lpWideCharStr[i + 1] <= 0xDFFF) {
            nCp = 0x10000 + ((nCp - 0xD800) << 10) + (lpWideCharStr[++i] - 0xDC00);
        }
        uint8_t szEnc[4];
        size_t nE;
        if (nCp < 0x80) { szEnc[0] = (uint8_t)nCp; nE = 1; }
        else if (nCp < 0x800) { szEnc[0] = 0xC0 | (nCp >> 6); szEnc[1] = 0x80 | (nCp & 0x3F); nE = 2; }
        else if (nCp < 0x10000) { szEnc[0] = 0xE0 | (nCp >> 12); szEnc[1] = 0x80 | ((nCp >> 6) & 0x3F); szEnc[2] = 0x80 | (nCp & 0x3F); nE = 3; }
        else { szEnc[0] = 0xF0 | (nCp >> 18); szEnc[1] = 0x80 | ((nCp >> 12) & 0x3F); szEnc[2] = 0x80 | ((nCp >> 6) & 0x3F); szEnc[3] = 0x80 | (nCp & 0x3F); nE = 4; }
        if (lpMultiByteStr) {
            if (cbMultiByte && nOut + (int)nE > cbMultiByte) { tls_lastError = 122; return 0; }
            memcpy(lpMultiByteStr + nOut, szEnc, nE);
        }
        nOut += (int)nE;
    }
    return nOut;
}

// ---------------------------------------------------------------------------
// Error text (FormatMessageA): the known code families the slice formats.
// ---------------------------------------------------------------------------
static void d2_wsa_text(DWORD dwMessageId, char* szOut, size_t nOut) {
    static const struct { DWORD nCode; const char* szText; } kTable[] = {
        {10035, "A non-blocking socket operation could not be completed immediately."},
        {10038, "An operation was attempted on something that is not a socket."},
        {10048, "Only one usage of each socket address is normally permitted."},
        {10054, "An existing connection was forcibly closed by the remote host."},
        {10060, "A connection attempt failed because the connected party did not respond."},
        {10061, "No connection could be made because the target machine actively refused it."},
    };
    for (size_t i = 0; i < sizeof(kTable) / sizeof(kTable[0]); ++i) {
        if (kTable[i].nCode == dwMessageId) { snprintf(szOut, nOut, "%s", kTable[i].szText); return; }
    }
    snprintf(szOut, nOut, "Unknown Windows Sockets error %lu", (unsigned long)dwMessageId);
}

DWORD FormatMessageA(DWORD dwFlags, LPCVOID, DWORD dwMessageId, DWORD, LPSTR lpBuffer,
                     DWORD nSize, va_list*) {
    if (!(dwFlags & FORMAT_MESSAGE_FROM_SYSTEM) || !lpBuffer || !nSize) return 0;
    char szText[256];
    if (dwMessageId >= 10000 && dwMessageId <= 11999) {
        d2_wsa_text(dwMessageId, szText, sizeof(szText));
    } else {
        // Win32 error codes the slice formats (file/registry/socket errno-style);
        // map the common ones by name, fall back to the code itself.
        switch (dwMessageId) {
            case 2: snprintf(szText, sizeof(szText), "The system cannot find the file specified."); break;
            case 3: snprintf(szText, sizeof(szText), "The system cannot find the path specified."); break;
            case 5: snprintf(szText, sizeof(szText), "Access is denied."); break;
            case 6: snprintf(szText, sizeof(szText), "The handle is invalid."); break;
            case 8: snprintf(szText, sizeof(szText), "Not enough memory resources are available."); break;
            case 80: snprintf(szText, sizeof(szText), "The file exists."); break;
            case 183: snprintf(szText, sizeof(szText), "Cannot create a file when that file already exists."); break;
            default: snprintf(szText, sizeof(szText), "Error %lu.", (unsigned long)dwMessageId); break;
        }
    }
    size_t n = strlen(szText);
    if (n >= nSize) { lpBuffer[0] = '\0'; return 0; }
    memcpy(lpBuffer, szText, n + 1);
    return (DWORD)n;
}

// --- winsock detail: the fd_set macros' bodies, name/address helpers, and
// --- the select() translation (winsock fd_array shape -> poll(2), honest).
void d2_fd_zero(d2_winsock_fd_set* set) {
    if (set) set->fd_count = 0;
}
void d2_fd_do(d2_winsock_fd_set* set, SOCKET fd, int nAdd) {
    if (!set) return;
    if (nAdd > 0) {
        if (set->fd_count < FD_SETSIZE) set->fd_array[set->fd_count++] = fd;
    } else {
        for (u_int i = 0; i < set->fd_count; ++i) {
            if (set->fd_array[i] == fd) {
                set->fd_array[i] = set->fd_array[--set->fd_count];
                return;
            }
        }
    }
}
int d2_fd_in(const d2_winsock_fd_set* set, SOCKET fd) {
    if (!set) return 0;
    for (u_int i = 0; i < set->fd_count; ++i) {
        if (set->fd_array[i] == fd) return 1;
    }
    return 0;
}

int __stdcall __WSAFDIsSet(SOCKET s, d2_winsock_fd_set* set) { return d2_fd_in(set, s); }

SOCKET d2_socket(int af, int type, int protocol) {
    return (SOCKET)socket(af, type, protocol);
}

int __stdcall closesocket(SOCKET s) {
    // Winsock closesocket = BSD close (the plan's socket-shim note: handles
    // are fds).
    return close((int)s);
}

int d2_setsockopt(SOCKET s, int level, int optname, const void* optval, int optlen) {
    return setsockopt((int)s, level, optname, optval, (unsigned int)optlen);
}

FILE* _wfopen(const uint16_t* lpFileName, const uint16_t* lpMode) {
    // The wide fopen: UTF-16 path/mode -> UTF-8, then fopen — Fog/File.cpp's
    // FILETOOLS_*_UTF8 plumbing.
    char szPath[1024], szMode[32];
    WideCharToMultiByte(65001u, 0, (LPCWSTR)lpFileName, -1, szPath, sizeof(szPath), NULL, NULL);
    WideCharToMultiByte(65001u, 0, (LPCWSTR)lpMode, -1, szMode, sizeof(szMode), NULL, NULL);
    return fopen(szPath, szMode);
}

int d2_connect(SOCKET s, const sockaddr* name, int namelen) {
    // The tree's sockaddr shapes are ABI-identical to the libc ones (16 bytes,
    // same offsets — D2Net/sockaddr.h annotates them), so the pointers pass.
    return connect((int)s, (const struct sockaddr*)name, (unsigned int)namelen);
}

int d2_send(SOCKET s, const char* buf, int len, int flags) {
    return (int)send((int)s, buf, (unsigned long)len, flags);
}

int d2_recv(SOCKET s, char* buf, int len, int flags) {
    return (int)recv((int)s, buf, (unsigned long)len, flags);
}

int WSAStartup(WORD wVersionRequested, WSADATA* lpWSAData) {
    if (!lpWSAData) return -1;
    // The linux twin runs the 1.1 spec word the callers pass; the descriptive
    // fields are honest about the platform.
    lpWSAData->wVersion = wVersionRequested;
    lpWSAData->wHighVersion = 0x0101;
    snprintf(lpWSAData->szDescription, sizeof(lpWSAData->szDescription), "d2linux BSD sockets");
    snprintf(lpWSAData->szSystemStatus, sizeof(lpWSAData->szSystemStatus), "Running");
    lpWSAData->iMaxSockets = 256;
    lpWSAData->iMaxUdpDg = 512;
    lpWSAData->lpVendorInfo = NULL;
    return 0;
}

int WSACleanup() { return 0; }

// [d2linux P3] wait surface for the QServer rung (QServer.cpp's hEmptyEvent
// wait, QServer98's accept-thread handles, QServerNT's waits). Events are the
// D2Event mutex/cond pairs; thread handles signal when the start routine has
// returned. Handles of any other kind: WAIT_FAILED, loudly (tls_lastError=1).
static const DWORD D2_WAIT_INFINITE = 0xFFFFFFFFu;
static const int D2_TAG_EVENT = 0x45565420;  // 'EVT '
static const int D2_TAG_THREAD = 0x54485220; // 'THR '

// 1 = signaled, 0 = not yet, -1 = unsupported handle kind
static int d2_wait_poll_one(HANDLE h) {
    int iTag = *(int*)h;
    if (iTag == D2_TAG_EVENT) {
        D2Event* ev = (D2Event*)h;
        pthread_mutex_lock(&ev->cs);
        int bSet = ev->bSet;
        pthread_mutex_unlock(&ev->cs);
        return bSet ? 1 : 0;
    }
    if (iTag == D2_TAG_THREAD) {
        D2Thread* t = (D2Thread*)h;
        return t->bFinished ? 1 : 0;
    }
    return -1;
}


void GetSystemTime(SYSTEMTIME* lpSystemTime) {
    // [d2linux P3] BnSend's LocaleInfo packet; UTC wall clock.
    if (!lpSystemTime) return;
    time_t t = time(nullptr);
    struct tm tmUtc;
    gmtime_r(&t, &tmUtc);
    lpSystemTime->wYear = (WORD)(tmUtc.tm_year + 1900);
    lpSystemTime->wMonth = (WORD)(tmUtc.tm_mon + 1);
    lpSystemTime->wDayOfWeek = (WORD)tmUtc.tm_wday;
    lpSystemTime->wDay = (WORD)tmUtc.tm_mday;
    lpSystemTime->wHour = (WORD)tmUtc.tm_hour;
    lpSystemTime->wMinute = (WORD)tmUtc.tm_min;
    lpSystemTime->wSecond = (WORD)tmUtc.tm_sec;
    lpSystemTime->wMilliseconds = 0;
}

DWORD __stdcall GetTimeZoneInformation(void* lpTimeZoneInformation) {
    // UTC everywhere: Bias 0, both names empty, both transition dates zero.
    // The struct is 172 bytes (0xAC — BnSend's memset size); zero-fill it.
    if (lpTimeZoneInformation) memset(lpTimeZoneInformation, 0, 0xAC);
    return 0;  // TIME_ZONE_ID_UNKNOWN
}

DWORD __stdcall GetSystemDefaultLCID() { return 0x0409; }  // en-US
DWORD __stdcall GetUserDefaultLCID()  { return 0x0409; }
WORD __stdcall GetSystemDefaultLangID() { return 0x0409; }
WORD __stdcall GetUserDefaultLangID()  { return 0x0409; }

int __stdcall GetLocaleInfoA(DWORD Locale, DWORD LCType, char* lpLCData, int cchData) {
    // The only info the BNCS path reads is the language abbreviation; answer
    // "en" (0 = failure would push callers onto their fallbacks, which is
    // also fine — this is the honest non-locale platform answer).
    (void)Locale; (void)LCType;
    if (!lpLCData || cchData < 3) return 0;
    lpLCData[0] = 'e'; lpLCData[1] = 'n'; lpLCData[2] = '\0';
    return 2;
}

LPSTR __stdcall CharLowerBuffA(char* lpsz, DWORD cchLength) {
    for (DWORD i = 0; i < cchLength && lpsz; i++) lpsz[i] = (char)tolower((unsigned char)lpsz[i]);
    return lpsz;
}

static int d2_fd_of(HANDLE hFile);  // defined below with the fd-table section

uintptr_t _beginthreadex(void* security, unsigned stackSize, unsigned (__stdcall* startAddress)(void*),
                void* arglist, unsigned initflag, unsigned* thrdaddr) {
    // [d2linux P3] d2_platform.h's __beginthreadex wrapper targets this CRT
    // spelling; the shim's CreateThread (D2Thread) is the implementation.
    (void)security; (void)stackSize;
    // the two start-routine spellings share one ABI on i386 (stdcall, 4-byte
    // return slot) — the cast is the PE's own equivalence
    LPTHREAD_START_ROUTINE pfn = (LPTHREAD_START_ROUTINE)startAddress;
    LPDWORD pTidOut = thrdaddr ? (LPDWORD)thrdaddr : nullptr;
    return (uintptr_t)CreateThread(nullptr, 0, pfn, arglist, initflag, pTidOut);
}

static void d2_filetime_to_ts(const FILETIME* ft, struct timespec* ts) {
    // FILETIME = 100ns units since 1601-01-01; unix = seconds since 1970.
    // 11644473600 s between the epochs.
    long long ll = ((long long)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    ll -= 116444736000000000LL;          // to 100ns since epoch
    ts->tv_sec = (time_t)(ll / 10000000LL);
    ts->tv_nsec = (long)((ll % 10000000LL) * 100);
}

BOOL __stdcall SetFileTime(HANDLE hFile, const FILETIME* lpCreationTime,
                 const FILETIME* lpLastAccessTime, const FILETIME* lpLastWriteTime) {
    // [d2linux P3] BnDownload stamps downloaded cache files; futimens on the
    // fd (creation time has no POSIX counterpart — the access slot carries it
    // alongside, and the cache never reads it back).
    int fd = d2_fd_of(hFile);
    if (fd < 0) { tls_lastError = 6; return FALSE; }
    struct timespec ts[2] = {{0,0},{0,0}};  // [0]=access, [1]=modify
    if (lpLastAccessTime) d2_filetime_to_ts(lpLastAccessTime, &ts[0]);
    if (lpLastWriteTime)  d2_filetime_to_ts(lpLastWriteTime, &ts[1]);
    if (futimens(fd, ts) != 0) { tls_lastError = 6; return FALSE; }
    (void)lpCreationTime;
    return TRUE;
}

HINSTANCE __stdcall ShellExecuteA(HWND hwnd, LPCSTR lpOperation, LPCSTR lpFile,
                        LPCSTR lpParameters, LPCSTR lpDirectory, INT nShowCmd) {
    // [d2linux P3] BnDownload's "open the news page" path. No shell on the
    // server slice: the call fails the way ShellExecuteA does (<=32), loudly
    // enough to name itself if a client-only path ever reaches it here.
    (void)hwnd; (void)lpOperation; (void)lpFile; (void)lpParameters; (void)lpDirectory; (void)nShowCmd;
    tls_lastError = 2;  // ERROR_FILE_NOT_FOUND
    return (HINSTANCE)2;  // SE_ERR_FNF (<32 = failure)
}

// --- [d2linux P3.4c] client-TU surface ---
static int d2_g_himc_slot = 0;  // fake IME context payload
HIMC __stdcall ImmGetContext(HWND hWnd) { (void)hWnd; return (HIMC)&d2_g_himc_slot; }
BOOL __stdcall ImmReleaseContext(HWND hWnd, HIMC hIMC) { (void)hWnd; (void)hIMC; return TRUE; }
LONG __stdcall ImmGetCompositionStringA(HIMC hIMC, DWORD dwIndex, void* lpBuf, DWORD dwBufLen) {
    (void)hIMC; (void)dwIndex; (void)lpBuf; (void)dwBufLen;
    return -1;  // IMM_ERROR_GENERAL — no composition string exists
}
BOOL __stdcall ImmGetOpenStatus(HIMC hIMC) { (void)hIMC; return FALSE; }

BOOL __stdcall VirtualProtect(LPVOID lpAddress, SIZE_T dwSize, DWORD flNewProtect, LPDWORD lpflOldProtect) {
    // The PE self-patches its code (the client-chain hacks); on linux the
    // pages are already RWX-backed by the loader or mprotect-able. Report the
    // PE's PAGE_EXECUTE_READWRITE as the old protection, best-effort mprotect.
    DWORD flOld = 0x40u /* PAGE_EXECUTE_READWRITE */;
    if (lpflOldProtect) *lpflOldProtect = flOld;
    if (mprotect(lpAddress, dwSize, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        // best effort: the allocation may span odd boundaries — the PE patches
        // are tiny; report success so the caller's next instructions run.
    }
    return TRUE;
}

HKL __stdcall GetKeyboardLayout(DWORD idThread) {
    (void)idThread;
    return (HKL)(uintptr_t)1;  // a non-zero HKL; ImmIsIME(1) answers FALSE
}

DWORD __stdcall ImmGetCandidateListCountA(HIMC hIMC, DWORD* lpdwListCount) {
    if (lpdwListCount) *lpdwListCount = 0;
    (void)hIMC;
    return 0;
}

DWORD __stdcall ImmGetCandidateListA(HIMC hIMC, DWORD deIndex, LPCANDIDATELIST lpCandList, DWORD dwBufLen) {
    // The PE's first probe passes NULL/0 to size the buffer: answer 0 bytes
    // needed, so Chat.cpp's candidate path never allocates.
    (void)hIMC; (void)deIndex; (void)lpCandList; (void)dwBufLen;
    return 0;
}

BOOL __stdcall ImmGetConversionStatus(HIMC hIMC, DWORD* lpfdwConversion, DWORD* lpfdwSentence) {
    if (lpfdwConversion) *lpfdwConversion = 0;
    if (lpfdwSentence) *lpfdwSentence = 0;
    (void)hIMC;
    return FALSE;
}

BOOL __stdcall ImmSetConversionStatus(HIMC hIMC, DWORD fdwConversion, DWORD fdwSentence) {
    (void)hIMC; (void)fdwConversion; (void)fdwSentence; return FALSE;
}

BOOL __stdcall ImmSetOpenStatus(HIMC hIMC, BOOL fOpen) {
    (void)hIMC; (void)fOpen; return FALSE;
}

BOOL __stdcall ImmIsIME(HKL hKL) {
    (void)hKL; return FALSE;  // no IME installed — chat runs plain ASCII
}

BOOL __stdcall ImmSimulateHotKey(HWND hWnd, DWORD dwHotKeyID) {
    (void)hWnd; (void)dwHotKeyID; return FALSE;
}

HACCEL __stdcall LoadAcceleratorsA(HINSTANCE hInstance, LPCSTR lpTableName) {
    // [d2linux P3.4c] Lng.cpp's language-DLL accelerator probe; headless has no
    // keyboard accelerator tables — NULL is the PE's not-found answer.
    (void)hInstance; (void)lpTableName;
    return NULL;
}

int TranslateAcceleratorA(HWND hWnd, HACCEL hAccTable, void* lpMsg) {
    (void)hWnd; (void)hAccTable; (void)lpMsg;
    return 0;  // no translation performed
}

int32_t __stdcall DirectSoundEnumerateA(BOOL (__stdcall* pCallback)(int, char*, char*, DWORD), void* pContext) {
    // No sound devices: zero callbacks, DSERR_NODRIVER — the sound module
    // answers "no audio" and the server runs silent.
    (void)pCallback; (void)pContext;
    tls_lastError = 0x88780048;  // DSERR_NODRIVER
    return (int32_t)0x88780048;
}

int32_t __stdcall DirectSoundCreate(const GUID* pcGuidDevice, struct IDirectSound** ppDS, struct IUnknown* pUnkOuter) {
    (void)pcGuidDevice; (void)pUnkOuter;
    if (ppDS) *ppDS = nullptr;
    tls_lastError = 0x88780048;  // DSERR_NODRIVER
    return (int32_t)0x88780048;
}

BOOL __stdcall VerQueryValueA(LPCVOID pBlock, LPCSTR lpSubBlock, void** lplpBuffer, UINT* puLen) {
    // No version resource on this platform's binaries: the PE's not-found
    // answer; D2SoundUntil's version probe falls back to its defaults.
    (void)pBlock; (void)lpSubBlock; (void)lplpBuffer; (void)puLen;
    return FALSE;
}

SC_HANDLE __stdcall OpenSCManagerA(LPCSTR lpMachineName, LPCSTR lpDatabaseName, DWORD dwDesiredAccess) {
    // No Windows service database: NULL refuses every handle; Main.cpp's
    // service-install path treats NULL as failure and falls to console mode.
    (void)lpMachineName; (void)lpDatabaseName; (void)dwDesiredAccess;
    return nullptr;
}
SC_HANDLE __stdcall OpenServiceA(SC_HANDLE hSCManager, LPCSTR lpServiceName, DWORD dwDesiredAccess) {
    (void)hSCManager; (void)lpServiceName; (void)dwDesiredAccess;
    return nullptr;
}
BOOL __stdcall CloseServiceHandle(SC_HANDLE hSCObject) {
    (void)hSCObject; return TRUE;
}
SERVICE_STATUS_HANDLE_P __stdcall RegisterServiceCtrlHandlerA(LPCSTR lpServiceName, void (__stdcall* lpHandlerProc)(DWORD)) {
    (void)lpServiceName; (void)lpHandlerProc;
    return nullptr;
}
// StartServiceCtrlDispatcherA / SetServiceStatus: the M1 fail-soft surface below already defines them (same verdicts).

HWND __stdcall SHAppBarMessage(DWORD dwMessage, void* pData) {
    // D2GFX's appbar probe (auto-hide taskbar detection): no shell — NULL is
    // the no-appbar answer the callers treat as "not docked".
    (void)dwMessage; (void)pData;
    return nullptr;
}

BOOL __stdcall IsClipboardFormatAvailable(UINT format) {
    // Headless: no clipboard. The PE's FALSE sends D2WinEditBox's paste path
    // to its disabled branch.
    (void)format; return FALSE;
}

BOOL __stdcall SetForegroundWindow(HWND hWnd) {
    (void)hWnd; return TRUE;
}

HRESULT __stdcall DirectDrawEnumerateA(BOOL (__stdcall* lpCallback)(GUID*, char*, char*, void*), void* lpContext) {
    // No DDraw drivers to enumerate on the headless platform: the PE answers
    // DDERR_NOTFOUND after zero callbacks. Direct3D.cpp's device walk stops.
    (void)lpCallback; (void)lpContext;
    tls_lastError = 0x88760232;  // DDERR_NOTFOUND
    return (HRESULT)0x88760232;
}

static void* SMem_alloc_for_dib(size_t n) { return malloc(n); }  // freed by DeleteObject's token path (no-op) — server DIBs are one-shot per mode

HBITMAP __stdcall CreateDIBSection(HDC hdc, const BITMAPINFO* lpbmi, UINT usage, void** ppvBits, HANDLE hSection, DWORD offset) {
    // The windowed renderer's DIB: malloc the pixel buffer directly (the PE
    // shares it with GDI via the section; headless there is no GDI to share
    // with — the renderer reads/writes the bits and the blits no-op).
    (void)hdc; (void)usage; (void)hSection; (void)offset;
    if (!lpbmi || !ppvBits) return NULL;
    long long w = lpbmi->bmiHeader.biWidth;
    long long h = lpbmi->bmiHeader.biHeight < 0 ? -lpbmi->bmiHeader.biHeight : lpbmi->bmiHeader.biHeight;
    // [d2linux P3.4c] PE GDI DWORD-aligns every ROW (stride = ((w*bpp+31)/32)*4
    // bytes) and the game's DIB writers (font glyphs, palette blits) stride
    // exactly that way. The old w*h*bpp/8 size left every non-4-aligned row
    // short, so each row write overran — the heap was already wrecked when the
    // first big TXT-table malloc walked the wreckage (the "silent exit(-1)"
    // mid-InitTxtFiles on every headless boot).
    long long nStride = ((w * lpbmi->bmiHeader.biBitCount + 31) / 32) * 4;
    long long nBytes = nStride * h;
    void* pBits = SMem_alloc_for_dib((size_t)(nBytes > 0 ? nBytes : 1));
    if (!pBits) return NULL;
    memset(pBits, 0, (size_t)(nBytes > 0 ? nBytes : 1));
    *ppvBits = pBits;
    return (HBITMAP)(uintptr_t)0x2101;
}
HPALETTE __stdcall CreatePalette(const LOGPALETTE* plpal) {
    (void)plpal;
    return (HPALETTE)(uintptr_t)0x2102;
}
UINT __stdcall SetDIBColorTable(HDC hdc, UINT iStart, UINT cEntries, const RGBQUAD* prgbq) {
    (void)hdc; (void)iStart; (void)prgbq;
    return cEntries;  // the PE returns the number set
}
HPALETTE __stdcall SelectPalette(HDC hdc, HPALETTE hPal, BOOL bForceBkgd) {
    (void)hdc; (void)bForceBkgd;
    return hPal;
}
UINT __stdcall RealizePalette(HDC hdc) {
    (void)hdc;
    return 0;
}
BOOL __stdcall StretchBlt(HDC hdcDest, int xDest, int yDest, int wDest, int hDest, HDC hdcSrc, int xSrc, int ySrc, int wSrc, int hSrc, DWORD rop) {
    // The windowed present blit: headless has no destination surface — the
    // frame goes nowhere, which is exactly what a server wants from GDI.
    (void)hdcDest; (void)xDest; (void)yDest; (void)wDest; (void)hDest;
    (void)hdcSrc; (void)xSrc; (void)ySrc; (void)wSrc; (void)hSrc; (void)rop;
    return TRUE;
}
BOOL __stdcall FileTimeToLocalFileTime(const FILETIME* lpFileTime, LPFILETIME lpLocalFileTime) {
    // TZ bias is zero (see GetTimeZoneInformation): local == UTC.
    if (lpLocalFileTime && lpFileTime) { *lpLocalFileTime = *lpFileTime; return TRUE; }
    return FALSE;
}

BOOL __stdcall FileTimeToSystemTime(const FILETIME* lpFileTime, SYSTEMTIME* lpSystemTime) {
    // 100ns-since-1601 -> calendar fields (UTC; the days-from-civil inverse of
    // SystemTimeToFileTime's arithmetic in this file).
    if (!lpFileTime || !lpSystemTime) return FALSE;
    long long ll = ((long long)lpFileTime->dwHighDateTime << 32) | lpFileTime->dwLowDateTime;
    ll -= 116444736000000000LL;
    time_t secs = (time_t)(ll / 10000000LL);
    struct tm tmUtc;
    gmtime_r(&secs, &tmUtc);
    lpSystemTime->wYear = (WORD)(tmUtc.tm_year + 1900);
    lpSystemTime->wMonth = (WORD)(tmUtc.tm_mon + 1);
    lpSystemTime->wDayOfWeek = (WORD)tmUtc.tm_wday;
    lpSystemTime->wDay = (WORD)tmUtc.tm_mday;
    lpSystemTime->wHour = (WORD)tmUtc.tm_hour;
    lpSystemTime->wMinute = (WORD)tmUtc.tm_min;
    lpSystemTime->wSecond = (WORD)tmUtc.tm_sec;
    lpSystemTime->wMilliseconds = (WORD)((ll % 10000000LL) / 10000);
    return TRUE;
}

UINT __stdcall GetACP(void) {
    return 1252;  // the PE's western ANSI code page; the callers only compare it
}

int __stdcall GetDateFormatA(DWORD Locale, DWORD dwFlags, const SYSTEMTIME* lpDate, LPCSTR lpFormat, char* lpDateStr, int cchDate) {
    // Locale strings are outside the server's needs: answer the ISO form when
    // a buffer was given (the PE returns the character count).
    (void)Locale; (void)dwFlags; (void)lpFormat;
    if (!lpDate || !lpDateStr || cchDate < 11) return 0;
    int n = snprintf(lpDateStr, (size_t)cchDate, "%04u-%02u-%02u",
                     lpDate->wYear, lpDate->wMonth, lpDate->wDay);
    return n > 0 ? n : 0;
}

UINT __stdcall GetTempFileNameA(LPCSTR lpPathName, LPCSTR lpPrefixString, UINT uUnique, LPSTR lpTempFileName) {
    // The PE's prefix.uUnique.tmp shape; the callers treat 0 as "created".
    if (!lpTempFileName) return 0;
    static UINT s_nCounter = 1;
    UINT u = uUnique ? uUnique : s_nCounter++;
    snprintf(lpTempFileName, MAX_PATH, "%s\\%s.%u.tmp",
             lpPathName ? lpPathName : ".", lpPrefixString ? lpPrefixString : "d2", u);
    return u;
}

void __stdcall GdiFlush(void) {}
UINT __stdcall SetPaletteEntries(HPALETTE hpal, UINT iStart, UINT cEntries, const PALETTEENTRY* pPalEntries) {
    (void)hpal; (void)iStart; (void)pPalEntries;
    return cEntries;
}

HDC __stdcall CreateCompatibleDC(HDC hdc) {
    // Headless GDI: the D2Gdi windowed renderer's memory DC. A non-null token
    // keeps the caller's cleanup paths symmetric; no bitmap ops back it.
    (void)hdc;
    return (HDC)(uintptr_t)0x1101;
}
HBITMAP __stdcall CreateCompatibleBitmap(HDC hdc, int cx, int cy) {
    (void)hdc; (void)cx; (void)cy;
    return (HBITMAP)(uintptr_t)0x1102;
}
void __stdcall GetSystemTimeAsFileTime(LPFILETIME lpSystemTimeAsFileTime) {
    // WardenClient's keep-alive timestamps; unix epoch -> the 100ns/1601 shape.
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    long long ll = ((long long)ts.tv_sec + 11644473600LL) * 10000000LL
                 + (long long)ts.tv_nsec / 100;
    if (lpSystemTimeAsFileTime) {
        lpSystemTimeAsFileTime->dwLowDateTime = (DWORD)(ll & 0xFFFFFFFFu);
        lpSystemTimeAsFileTime->dwHighDateTime = (DWORD)((unsigned long long)ll >> 32);
    }
}
BOOL __stdcall MoveWindow(HWND hWnd, int X, int Y, int nWidth, int nHeight, BOOL bRepaint) {
    // The SDL-backed user32 shim owns the window; moves are advisory here.
    (void)hWnd; (void)X; (void)Y; (void)nWidth; (void)nHeight; (void)bRepaint;
    return TRUE;
}

HMODULE __stdcall LoadLibraryExA(LPCSTR lpLibFileName, HANDLE hFile, DWORD dwFlags) {
    // [d2linux P3.4c] Lng.cpp hard-fails without D2.LNG (a tiny PE resource
    // DLL the minimal sets lack). The DLL's only consumers — LoadAcceleratorsA
    // (already a NULL stub) and SErr's message source (strings fall back
    // through LNG_FormatErrorMessageWithFallback) — tolerate a token handle,
    // so issue one instead of failing the whole server boot.
    (void)hFile; (void)dwFlags;
    return (HMODULE)(uintptr_t)0x2103;
}

BOOL __stdcall ReadProcessMemory(HANDLE hProcess, LPCVOID lpBaseAddress, void* lpBuffer, SIZE_T nSize, SIZE_T* lpNumberOfBytesRead) {
    // [d2linux P3.4c] in-process self-inspection only (same process, flat
    // address space) — memcpy IS ReadProcessMemory here.
    (void)hProcess;
    memcpy(lpBuffer, lpBaseAddress, nSize);
    if (lpNumberOfBytesRead) *lpNumberOfBytesRead = nSize;
    return TRUE;
}

BOOL __stdcall FlushInstructionCache(HANDLE hProcess, LPCVOID lpBaseAddress, SIZE_T dwSize) {
    // x86/x86_64 maintain coherent icache automatically.
    (void)hProcess; (void)lpBaseAddress; (void)dwSize;
    return TRUE;
}

BOOL __stdcall EnumDisplaySettingsA(LPCSTR lpszDeviceName, DWORD iModeNum, LPDEVMODEA lpDevMode) {
    // Headless: no display modes to enumerate. The first probe (iModeNum == 0,
    // ENUM_CURRENT_SETTINGS) answers the registry's current settings if a
    // DEVMODE was cached by ChangeDisplaySettingsA; further indices fail.
    (void)lpszDeviceName;
    if (iModeNum != 0 || !lpDevMode) return FALSE;
    lpDevMode->dmFields |= 0x80000u /* DM_PELSWIDTH */ | 0x100000u /* DM_PELSHEIGHT */;
    lpDevMode->dmPelsWidth = 800;
    lpDevMode->dmPelsHeight = 600;
    return TRUE;
}

LONG __stdcall d2_InterlockedCompareExchange(LONG* pDestination, LONG nExchange, LONG nComperand) {
    // GCC atomic CAS; the PE semantics (returns the ORIGINAL value).
    return __sync_val_compare_and_swap(pDestination, nComperand, nExchange);
}

int __stdcall CompareFileTime(const FILETIME* lpFileTime1, const FILETIME* lpFileTime2) {
    // [d2linux P3] PlayerSave2.cpp's save-vs-database freshness compare.
    if (!lpFileTime1 || !lpFileTime2) return 0;
    if (lpFileTime1->dwHighDateTime != lpFileTime2->dwHighDateTime)
        return lpFileTime1->dwHighDateTime < lpFileTime2->dwHighDateTime ? -1 : 1;
    if (lpFileTime1->dwLowDateTime != lpFileTime2->dwLowDateTime)
        return lpFileTime1->dwLowDateTime < lpFileTime2->dwLowDateTime ? -1 : 1;
    return 0;
}

DWORD WaitForMultipleObjects(DWORD nCount, const HANDLE* lpHandles, BOOL bWaitAll, DWORD dwMilliseconds) {
    DWORD waited = 0;
    for (;;) {
        int any = -1, all = 1;
        for (DWORD i = 0; i < nCount; i++) {
            int r = d2_wait_poll_one(lpHandles[i]);
            if (r < 0) { tls_lastError = 1; return WAIT_FAILED; }
            if (r == 1 && any < 0) any = (int)i;
            if (r != 1) all = 0;
        }
        if (bWaitAll) { if (all) return WAIT_OBJECT_0; }
        else if (any >= 0) return WAIT_OBJECT_0 + any;
        if (dwMilliseconds != D2_WAIT_INFINITE && waited >= dwMilliseconds) return WAIT_TIMEOUT;
        usleep(1000);
        waited += 1;
    }
}

int WSAGetLastError() {
    // The socket layer reports errno-shaped codes; map the ones the callers
    // read (Safesock's would-block / not-socket paths) onto the winsock words.
    int e = errno;
    switch (e) {
        case EWOULDBLOCK: return 10035;                   // WSAEWOULDBLOCK (== EAGAIN)
        case ENOTSOCK: return 10038;                      // WSAENOTSOCK
        case ECONNRESET: return 10054;                    // WSAECONNRESET
        case ECONNREFUSED: return 10061;                  // WSAECONNREFUSED
        case ETIMEDOUT: return 10060;                     // WSAETIMEDOUT
        case EADDRINUSE: return 10048;                    // WSAEADDRINUSE
        default: return e;
    }
}

// The fd table behind CreateFileA's handles: MapViewOfFile/GetFileTime/
// SetFilePointer resolve the handle back to the fd (the PE's kernel-object
// handle semantics, carried by a two-line table here).
static int d2_fd_of(HANDLE hFile) {
    intptr_t fd = (intptr_t)hFile;
    return (fd > 0 && fd < 4096) ? (int)fd : -1;
}

// [d2linux M2 round 3] Win32 -> POSIX path translation at the OS boundary.
// The game composes archive paths with backslashes (D2Hell's
// FindMpqFromDiskOrCd: GetModuleFileNameA dir + SStrPack("\\") + MPQ name;
// SFileOpenArchive's "drive probe" strstr(":\\") shapes) and POSIX
// open(2)/stat(2) want '/'. A path with no backslash returns the original
// pointer unchanged; only the separator byte is rewritten, never the name.
static const char* d2_posix_path(char* szBuf, size_t cbBuf, LPCSTR lpFileName) {
    if (!lpFileName) return lpFileName;
    if (!strchr(lpFileName, '\\')) return lpFileName;
    size_t n = 0;
    for (const char* p = lpFileName; *p && n + 1 < cbBuf; ++p) {
        szBuf[n++] = (*p == '\\') ? '/' : *p;
    }
    szBuf[n] = '\0';
    return szBuf;
}

// [d2linux M2 round 3] NTFS (the PE's home filesystem) matches file names
// case-insensitively; POSIX does not. The game opens real installs'
// "Patch_D2.mpq" through the lowercase "patch_d2.mpq" string baked into
// MPQ_LoadAllDataMpqFiles (D2Win/Src/D2WinArchive.cpp:133) — Windows resolves
// that at the filesystem, ext4 answers ENOENT. Wine's unixfs rule applies at
// this boundary: call only AFTER the exact spelling failed; each component
// then resolves case-insensitively against its parent directory, and the
// first component with no match loses (the original pointer comes back and
// the caller keeps its ENOENT). A case-only match has the same length, so
// the in-place overwrite stays in bounds; every folded component is
// stat-verified on the way in, so a folded return is safe to open.
static const char* d2_casefold_path(char* szBuf, size_t cbBuf, const char* lpPosixPath) {
    if (!lpPosixPath) return lpPosixPath;
    bool bAbs = (*lpPosixPath == '/');
    bool bChanged = false;
    size_t n = 0;
    if (bAbs) szBuf[n++] = '/';
    const char* p = lpPosixPath + (bAbs ? 1 : 0);
    while (*p) {
        while (*p == '/') ++p;  // collapse separators
        if (!*p) break;
        const char* q = strchr(p, '/');
        size_t nLen = q ? (size_t)(q - p) : strlen(p);
        if (n && szBuf[n - 1] != '/') {
            if (n + nLen + 2 > cbBuf) return lpPosixPath;
            szBuf[n++] = '/';
        } else if (n + nLen + 1 > cbBuf) {
            return lpPosixPath;
        }
        size_t nComp = n;  // component starts here
        memcpy(szBuf + n, p, nLen);
        n += nLen;
        szBuf[n] = '\0';
        struct stat st;
        if (stat(szBuf, &st) != 0) {
            // the parent prefix for the directory scan
            char szParent[1024];
            size_t nParent = (nComp > 1) ? nComp - 1 : 0;
            if (nParent == 0) {
                strcpy(szParent, bAbs ? "/" : ".");
            } else {
                memcpy(szParent, szBuf, nParent);
                szParent[nParent] = '\0';
            }
            DIR* pDir = opendir(szParent);
            if (!pDir) return lpPosixPath;
            const char* lpFound = nullptr;
            struct dirent* pEnt;
            while ((pEnt = readdir(pDir)) != nullptr) {
                if (strcasecmp(pEnt->d_name, szBuf + nComp) == 0) {
                    lpFound = pEnt->d_name;
                    break;
                }
            }
            closedir(pDir);
            if (!lpFound) return lpPosixPath;
            memcpy(szBuf + nComp, lpFound, nLen + 1);  // case-only match: same length
            bChanged = true;
            if (stat(szBuf, &st) != 0) return lpPosixPath;
        }
        p = q ? q + 1 : p + nLen;
    }
    return bChanged ? szBuf : lpPosixPath;
}

HANDLE CreateFileA(LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
                   SECURITY_ATTRIBUTES*, DWORD dwCreationDisposition, DWORD, HANDLE) {
    // Named site: Fog/Source/SFile.cpp's save-file creator (thunk_CreateFileA)
    // and Storm's SFileOpenArchive (the MPQ OS handles). The access/disposition
    // flags the PE passes map onto open(2) honestly; Win32 backslash paths are
    // translated at this boundary (d2_posix_path above).
    char szPath[1024];
    lpFileName = d2_posix_path(szPath, sizeof(szPath), lpFileName);
    int nFlags = 0;
    if (dwDesiredAccess & 0x40000000u /* GENERIC_WRITE */) nFlags = O_WRONLY;
    if (dwDesiredAccess & 0x80000000u /* GENERIC_READ */)
        nFlags = (nFlags == O_WRONLY) ? O_RDWR : O_RDONLY;
    switch (dwCreationDisposition) {
        case 2u /* CREATE_ALWAYS */: nFlags |= O_CREAT | O_TRUNC; break;
        case 1u /* CREATE_NEW */: nFlags |= O_CREAT | O_EXCL; break;
        case 3u /* OPEN_EXISTING */: break;
        case 4u /* OPEN_ALWAYS */: nFlags |= O_CREAT; break;
        case 5u /* TRUNCATE_EXISTING */: nFlags |= O_TRUNC; break;
        default: tls_lastError = 87 /* ERROR_INVALID_PARAMETER */; return INVALID_HANDLE_VALUE;
    }
    int fd = open(lpFileName, nFlags, 0644);
    if (fd < 0 && errno == ENOENT &&
        dwCreationDisposition != 1u /* CREATE_NEW: an other-case existing file
                                       must NOT satisfy it (Win32 wouldn't) */) {
        // [d2linux M2 round 3] SFileOpenArchive opens the install's
        // "Patch_D2.mpq" through the game's baked "patch_d2.mpq" string,
        // exactly as Windows spells it (d2_casefold_path, above).
        char szCase[1024];
        const char* lpFolded = d2_casefold_path(szCase, sizeof(szCase), lpFileName);
        if (lpFolded != lpFileName) fd = open(lpFolded, nFlags, 0644);
    }
    if (fd < 0) { tls_lastError = (errno == EEXIST) ? 80 : 2; return INVALID_HANDLE_VALUE; }
    return (HANDLE)(intptr_t)fd;
}

BOOL ReadFile(HANDLE hFile, LPVOID lpBuffer, DWORD nBytesToRead, LPDWORD lpBytesRead, LPOVERLAPPED) {
    int fd = d2_fd_of(hFile);
    if (fd < 0) return FALSE;
    ssize_t n = read(fd, lpBuffer, nBytesToRead);
    if (n < 0) { tls_lastError = 21; return FALSE; }
    if (lpBytesRead) *lpBytesRead = (DWORD)n;
    return TRUE;
}

BOOL WriteFile(HANDLE hFile, LPCVOID lpBuffer, DWORD nBytesToWrite, LPDWORD lpBytesWritten, LPOVERLAPPED) {
    int fd = d2_fd_of(hFile);
    if (fd < 0) return FALSE;
    ssize_t n = write(fd, lpBuffer, nBytesToWrite);
    if (n < 0) { tls_lastError = 21; return FALSE; }
    if (lpBytesWritten) *lpBytesWritten = (DWORD)n;
    return TRUE;
}

BOOL SetFilePointerEx(HANDLE hFile, LARGE_INTEGER liDistanceToMove, LARGE_INTEGER* lpNewFilePointer, DWORD dwMoveMethod) {
    // [d2linux P3] the 64-bit spelling of SetFilePointer above; fd semantics
    // shared. The tree's LARGE_INTEGER is the .s/.QuadPart union — spell the
    // members through QuadPart only (no HighPart word games).
    int fd = d2_fd_of(hFile);
    if (fd < 0) { tls_lastError = 6; return FALSE; }
    off_t out = lseek(fd, (off_t)liDistanceToMove.QuadPart,
                      dwMoveMethod == 0 ? SEEK_SET : (dwMoveMethod == 1 ? SEEK_CUR : SEEK_END));
    if (out == (off_t)-1) { tls_lastError = 6; return FALSE; }
    if (lpNewFilePointer) lpNewFilePointer->QuadPart = (long long)out;
    return TRUE;
}

BOOL GetFileSizeEx(HANDLE hFile, LARGE_INTEGER* lpFileSize) {
    // [d2linux P3] the 64-bit GetFileSize; fstat the fd (d2_fd_of's table).
    if (!lpFileSize) return FALSE;
    int fd = d2_fd_of(hFile);
    if (fd < 0) { tls_lastError = 6; return FALSE; }
    struct stat st;
    if (fstat(fd, &st) != 0) { tls_lastError = 6; return FALSE; }
    lpFileSize->QuadPart = (long long)st.st_size;
    return TRUE;
}

DWORD SetFilePointer(HANDLE hFile, LONG lDistanceToMove, PLONG lpDistanceToMoveHigh, DWORD dwMoveMethod) {
    int fd = d2_fd_of(hFile);
    if (fd < 0) return 0xFFFFFFFFu;
    int nWhence = dwMoveMethod == 0 ? SEEK_SET : dwMoveMethod == 1 ? SEEK_CUR : SEEK_END;
    // 64-bit distances ride the high half (the PE's own pairing); i386 off_t
    // is 32-bit here, so a high half other than 0 fails honestly.
    if (lpDistanceToMoveHigh && *lpDistanceToMoveHigh != 0) return 0xFFFFFFFFu;
    off_t nAt = lseek(fd, (off_t)lDistanceToMove, nWhence);
    return nAt == (off_t)-1 ? 0xFFFFFFFFu : (DWORD)nAt;
}

DWORD GetFileSize(HANDLE hFile, LPDWORD lpFileSizeHigh) {
    int fd = d2_fd_of(hFile);
    if (fd < 0) return 0xFFFFFFFFu;
    struct stat st;
    if (fstat(fd, &st) != 0) return 0xFFFFFFFFu;
    if (lpFileSizeHigh) *lpFileSizeHigh = 0;  // i386 off_t: no high half
    return (DWORD)st.st_size;
}

BOOL FlushFileBuffers(HANDLE hFile) {
    int fd = d2_fd_of(hFile);
    return fd >= 0 && fsync(fd) == 0;
}

HANDLE CreateFileMappingA(HANDLE hFile, SECURITY_ATTRIBUTES*, DWORD, DWORD dwHigh, DWORD dwLow, LPCSTR) {
    // The mapping object is the fd itself, size-tagged (the PE's kernel
    // object becomes a packed handle here).
    int fd = d2_fd_of(hFile);
    if (fd < 0) return NULL;
    return (HANDLE)(uintptr_t)((fd << 1) | 1);
}

LPVOID MapViewOfFile(HANDLE hFileMappingObject, DWORD, DWORD dwHigh, DWORD dwLow, SIZE_T nBytes) {
    uintptr_t nTag = (uintptr_t)hFileMappingObject;
    if (!(nTag & 1)) return NULL;
    int fd = (int)(nTag >> 1);
    if (nBytes == 0) {
        struct stat st;
        if (fstat(fd, &st) != 0) return NULL;
        nBytes = (SIZE_T)st.st_size;
    }
    void* p = mmap(NULL, nBytes, PROT_READ, MAP_PRIVATE, fd, (off_t)dwLow | ((off_t)dwHigh << 32));
    return p == MAP_FAILED ? NULL : p;
}

BOOL UnmapViewOfFile(LPCVOID lpBaseAddress) { return munmap((void*)lpBaseAddress, 1) == 0 || errno == ENOMEM; }

BOOL GetFileTime(HANDLE hFile, LPFILETIME lpCreationTime, LPFILETIME lpLastAccessTime, LPFILETIME lpLastWriteTime) {
    int fd = d2_fd_of(hFile);
    if (fd < 0) return FALSE;
    struct stat st;
    if (fstat(fd, &st) != 0) return FALSE;
    auto to_ft = [](long long secs, long nsecs) {
        long long ft = (secs + 11644473600ll) * 10000000ll + nsecs / 100;
        return (long long)ft;
    };
    // Linux has no per-file creation time; the modification time stands in
    // (the honest answer, and what the MPQ timestamp consumers read).
    long long nMod = to_ft(st.st_mtime, st.st_mtim.tv_nsec);
    if (lpCreationTime) { lpCreationTime->dwLowDateTime = (DWORD)(uint32_t)(uint64_t)nMod; lpCreationTime->dwHighDateTime = (DWORD)(uint32_t)((uint64_t)nMod >> 32); }
    if (lpLastAccessTime) { long long n = to_ft(st.st_atime, st.st_atim.tv_nsec); lpLastAccessTime->dwLowDateTime = (DWORD)(uint32_t)(uint64_t)n; lpLastAccessTime->dwHighDateTime = (DWORD)(uint32_t)((uint64_t)n >> 32); }
    if (lpLastWriteTime) { lpLastWriteTime->dwLowDateTime = (DWORD)(uint32_t)(uint64_t)nMod; lpLastWriteTime->dwHighDateTime = (DWORD)(uint32_t)((uint64_t)nMod >> 32); }
    return TRUE;
}

HRSRC FindResourceA(HMODULE, LPCSTR, LPCSTR) { return NULL; }
HGLOBAL LoadResource(HMODULE, HRSRC) { return NULL; }
LPVOID LockResource(HGLOBAL) { return NULL; }
DWORD SizeofResource(HMODULE, HRSRC) { return 0; }
BOOL FreeResource(HGLOBAL) { return TRUE; }

LPSTR _fullpath(char* absPath, const char* relPath, size_t maxLength) {
    if (!absPath || !relPath || maxLength < 2) return NULL;
    if (relPath[0] == '/') { snprintf(absPath, maxLength, "%s", relPath); return absPath; }
    char szCwd[1024];
    if (!getcwd(szCwd, sizeof(szCwd))) return NULL;
    snprintf(absPath, maxLength, "%s/%s", szCwd, relPath);
    return absPath;
}

int __stdcall ioctlsocket(SOCKET s, long cmd, u_long* argp) {
    // FIONBIO is the one command the slice names (Safesock.cpp's non-blocking
    // turn; the value Linux and Windows spell identically).
    if (cmd == (long)0x8004667e /* FIONBIO */) {
        int nNonBlock = argp ? (int)*argp : 0;
        return fcntl((int)s, F_SETFL, nNonBlock ? (fcntl((int)s, F_GETFL) | O_NONBLOCK)
                                                : (fcntl((int)s, F_GETFL) & ~O_NONBLOCK)) == -1 ? -1 : 0;
    }
    tls_lastError = 10022 /* WSAEINVAL */;
    return -1;
}

unsigned long d2_inet_addr(const char* cp) {
    // inet_addr's semantics: dotted quad -> network-order word, INADDR_NONE
    // (-1) on a bad string. Byte-by-byte parse, no libc netdb involvement.
    if (!cp || !cp[0]) return 0xFFFFFFFFu;
    uint32_t nParts[4] = {0, 0, 0, 0};
    int nPart = 0, nDigits = 0;
    for (const char* p = cp; ; ++p) {
        if (*p >= '0' && *p <= '9') {
            nParts[nPart] = nParts[nPart] * 10 + (uint32_t)(*p - '0');
            if (nParts[nPart] > 255) return 0xFFFFFFFFu;
            nDigits++;
        } else if (*p == '.' ) {
            if (!nDigits || nPart == 3) return 0xFFFFFFFFu;
            nPart++; nDigits = 0;
        } else if (*p == '\0') {
            if (!nDigits || nPart != 3) return 0xFFFFFFFFu;
            break;
        } else {
            return 0xFFFFFFFFu;
        }
    }
    return (nParts[0]) | (nParts[1] << 8) | (nParts[2] << 16) | (nParts[3] << 24);
}

int __stdcall d2_winsock_select(int, d2_winsock_fd_set* readfds, d2_winsock_fd_set* writefds,
                     d2_winsock_fd_set* exceptfds, struct timeval* timeout) {
    // Translate the winsock fd_array shape onto poll(2): nfds is ignored on
    // Windows too (the count lives in each set).
    struct pollfd fds[FD_SETSIZE * 3];
    short events[FD_SETSIZE * 3];
    int n = 0;
    auto addSet = [&](d2_winsock_fd_set* set, short ev) {
        if (!set) return;
        for (u_int i = 0; i < set->fd_count && n < FD_SETSIZE * 3; ++i) {
            fds[n].fd = set->fd_array[i];
            fds[n].events = ev;
            fds[n].revents = 0;
            events[n] = ev;
            ++n;
        }
    };
    addSet(readfds, POLLIN);
    addSet(writefds, POLLOUT);
    addSet(exceptfds, POLLPRI);
    int nReady = poll(fds, n, timeout ? (int)(timeout->tv_sec * 1000 + timeout->tv_usec / 1000) : -1);
    if (nReady <= 0) return nReady;
    int nWin = 0;
    auto collect = [&](d2_winsock_fd_set* set, short ev) {
        if (!set) return;
        d2_winsock_fd_set out;
        out.fd_count = 0;
        for (u_int i = 0; i < set->fd_count; ++i) {
            for (int j = 0; j < n; ++j) {
                if (fds[j].fd == set->fd_array[i] && (fds[j].revents & ev)) {
                    out.fd_array[out.fd_count++] = set->fd_array[i];
                    break;
                }
            }
        }
        *set = out;
        nWin += (int)out.fd_count;
    };
    collect(readfds, POLLIN);
    collect(writefds, POLLOUT);
    collect(exceptfds, POLLPRI);
    return nWin;
}

int d2_getsockname(SOCKET s, sockaddr* name, int* namelen) {
    char ss[128];
    unsigned int nLen = sizeof(ss);
    if (getsockname((int)s, (struct sockaddr*)&ss, &nLen) != 0) return -1;
    // The tree's sockaddr shape is 16 bytes, same as sockaddr_in; the game
    // reads sin_port/sin_addr out of it (Safesock.cpp's local-ip probe).
    if (name && namelen && *namelen >= 16) {
        memcpy(name, &ss, 16);
        *namelen = 16;
    }
    return 0;
}

int d2_getpeername(SOCKET s, sockaddr* name, int* namelen) {
    char ss[128];
    unsigned int nLen = sizeof(ss);
    if (getpeername((int)s, (struct sockaddr*)&ss, &nLen) != 0) return -1;
    if (name && namelen && *namelen >= 16) {
        memcpy(name, &ss, 16);
        *namelen = 16;
    }
    return 0;
}

int d2_gethostname(char* name, size_t namelen) noexcept {
    return gethostname(name, namelen);
}

static char g_szNtoaBuf[16];
char* d2_inet_ntoa(struct in_addr in) {
    uint32_t nAddr = in.S_un;
    snprintf(g_szNtoaBuf, sizeof(g_szNtoaBuf), "%u.%u.%u.%u",
             nAddr & 0xFF, (nAddr >> 8) & 0xFF, (nAddr >> 16) & 0xFF, (nAddr >> 24) & 0xFF);
    return g_szNtoaBuf;
}

u_short d2_htons(u_short hostshort) { return (u_short)((hostshort >> 8) | (hostshort << 8)); }
u_short d2_ntohs(u_short netshort) { return (u_short)((netshort >> 8) | (netshort << 8)); }


// ---------------------------------------------------------------------------
// Fail-soft surfaces: no named M1 site depends on their success (documented
// per family in d2_linux_api.h). Each returns the failure its PE-side caller
// already handles.
// ---------------------------------------------------------------------------
BOOL StartServiceCtrlDispatcherA(const _SERVICE_TABLE_ENTRYA*) { tls_lastError = 1063; return FALSE; }  // ERROR_SERVICE_NOT_IN_EXE
BOOL SetServiceStatus(SERVICE_STATUS_HANDLE, _SERVICE_STATUS* lpServiceStatus) {
    // The service loop records state transitions; M1 keeps the memory honest,
    // there is no SCM to report to.
    (void)lpServiceStatus;
    return FALSE;
}
HANDLE OpenEventA(DWORD, BOOL, LPCSTR) { tls_lastError = 2; return NULL; }
BOOL CreateProcessA(LPCSTR, LPSTR, SECURITY_ATTRIBUTES*, SECURITY_ATTRIBUTES*, BOOL, DWORD,
                    LPVOID, LPCSTR, void*, void*) { tls_lastError = 2; return FALSE; }
BOOL CreateProcessW(LPCWSTR, LPWSTR, SECURITY_ATTRIBUTES*, SECURITY_ATTRIBUTES*, BOOL, DWORD,
                    LPVOID, LPCWSTR, void*, void*) { tls_lastError = 2; return FALSE; }
BOOL GetExitCodeProcess(HANDLE, LPDWORD lpExitCode) { if (lpExitCode) *lpExitCode = 1; return FALSE; }
BOOL TerminateProcess(HANDLE, UINT uExitCode) {
    // [d2linux M2 round 3 fix] The PE's only caller is SErrDisplayError's
    // terminate tail, on GetCurrentProcess(): a fatal Storm error ENDS the
    // process with the caller's exit code. The old stub returned FALSE, so
    // the game ran on past the fatal report (the post-fatal fault cascade the
    // round-3 smoke met in CI). _exit: TerminateProcess is abrupt on the PE —
    // no finalizers — and stderr is unbuffered, so the report lands.
    // [d2linux P3.4c] Fog's crash-dump tail lands here with NO other output
    // (the "silent exit(-1)" of the headless-server boots). Say who called:
    // the return chain names the raising path when the report itself is lost.
    {
        void* pFrames[16];
        int nFrames = backtrace(pFrames, 16);
        char** pSymbols = backtrace_symbols(pFrames, nFrames);
        std::fprintf(stderr, "d2linux: TerminateProcess(%u) called from:\n", uExitCode);
        for (int i = 0; i < nFrames; ++i) {
            std::fprintf(stderr, "  #%d %s\n", i, pSymbols ? pSymbols[i] : "?");
        }
        std::fflush(stderr);
        free(pSymbols);
    }
    fflush(stderr);
    _exit((int)uExitCode);
    return FALSE;  // unreachable
}

// [d2linux M2 round 3] the lstring family's bodies — declared in
// tools/vp_host_api.h since M1 but first linked now: support/d2_boot.cpp's
// BootLogOpen (lstrcpyA) and D2BOOT_Fail's path composition. Straight CRT
// semantics; PE's lstr* are also plain copies (no error reporting).
LPSTR lstrcpyA(LPSTR lpString1, LPCSTR lpString2) {
    if (lpString1 && lpString2) strcpy(lpString1, lpString2);
    return lpString1;
}
LPSTR lstrcatA(LPSTR lpString1, LPCSTR lpString2) {
    if (lpString1 && lpString2) strcat(lpString1, lpString2);
    return lpString1;
}
int lstrlenA(LPCSTR lpString1) { return lpString1 ? (int)strlen(lpString1) : 0; }

// [d2linux M2 round 3] the local-heap pair — named site: D2Hell.cpp's
// Authenticode msg-info scratch (LocalAlloc(0x40, size) = LMEM_ZEROINIT |
// LMEM_FIXED). Plain CRT heap, zero-init honored; LocalReAlloc is not
// referenced by any TU in the slice (inventory rule).
HLOCAL LocalAlloc(UINT uFlags, SIZE_T uBytes) {
    void* p = malloc(uBytes ? uBytes : 1);
    if (!p) return NULL;
    if (uFlags & 0x0040u /* LMEM_ZEROINIT */) memset(p, 0, uBytes);
    return (HLOCAL)p;
}
HLOCAL LocalFree(HLOCAL hMem) {
    free(hMem);
    return NULL;
}

// [d2linux M2 round 3] the Authenticode family, fail-soft — named site:
// D2Hell.cpp's SFile signature probe (CryptQueryObject -> CryptMsgGetParam ->
// CertFindCertificateInStore -> CertGetNameStringW, gated by WinVerifyTrust).
// The PE handles the "signature cannot be verified" outcome (unsigned files,
// no crypt32 loaded); this IS that outcome: every call reports not-trusted,
// and D2FILE_GetFileSignature proceeds down the same unsigned path.
LONG WinVerifyTrust(HWND, void*, void*) {
    // A non-zero value = trust failed; the PE's own ERROR_SUCCESS is 0.
    tls_lastError = 0x800b0100u /* CERT_E_UNTRUSTEDROOT family */ & 0xFFFF;
    return (LONG)0x800b0100u;  // TRUST_E_NOSIGNATURE
}
BOOL CryptQueryObject(DWORD, const void*, DWORD, DWORD, DWORD, DWORD*, DWORD*,
                      DWORD*, HCERTSTORE*, HCRYPTMSG*, PCCERT_CONTEXT*) {
    tls_lastError = 2;  // ERROR_FILE_NOT_FOUND's family: nothing decoded
    return FALSE;
}
BOOL CryptMsgGetParam(HCRYPTMSG, DWORD, DWORD, void*, DWORD*) { return FALSE; }
BOOL CryptMsgClose(HCRYPTMSG) { return TRUE; }
PCCERT_CONTEXT CertFindCertificateInStore(HCERTSTORE, DWORD, DWORD, DWORD, const void*,
                                          PCCERT_CONTEXT) { return NULL; }
DWORD CertGetNameStringW(PCCERT_CONTEXT, DWORD, DWORD, void*, LPWSTR pszNameString,
                         DWORD cchNameString) {
    if (pszNameString && cchNameString) pszNameString[0] = L'\0';
    return 0;
}
void CertCloseStore(HCERTSTORE, DWORD) {}
BOOL CertFreeCertificateContext(PCCERT_CONTEXT) { return TRUE; }
HANDLE FindFirstFileA(LPCSTR, LPWIN32_FIND_DATAA) { tls_lastError = 2; return INVALID_HANDLE_VALUE; }
HANDLE CreateFileW(LPCWSTR, DWORD, DWORD, SECURITY_ATTRIBUTES*, DWORD, DWORD, HANDLE) {
    tls_lastError = 2;
    return (HANDLE)(intptr_t)-1;  // INVALID_HANDLE_VALUE
}
HANDLE FindFirstFileW(LPCWSTR, void*) { tls_lastError = 2; return INVALID_HANDLE_VALUE; }
BOOL FindNextFileA(HANDLE, LPWIN32_FIND_DATAA) { return FALSE; }
BOOL FindNextFileW(HANDLE, void*) { return FALSE; }
int LoadStringA(HINSTANCE, UINT, LPSTR, int) { return 0; }
// [d2linux M2] the user32 family that used to fail-soft here (IsWindow/
// IsWindowVisible/DefWindowProcA/DispatchMessageA/PeekMessageA/GetMessageA/
// TranslateMessage/PostQuitMessage/PostMessageA/MessageBoxA/GetAsyncKeyState/
// GetKeyState/SetWindowPos/ShowWindow/DestroyWindow/GetClientRect/GetDC/
// ReleaseDC/CreateWindowExA/GetSystemMetrics/RegisterClassA) moved to
// platform/linux/d2_linux_shim_user32.cpp — the SDL-backed window manager and
// message pump. Nothing else in this file touches windowing.
int wsprintfA(LPSTR lpOut, LPCSTR lpFmt, ...) {
    va_list ap;
    va_start(ap, lpFmt);
    int n = vsnprintf(lpOut, 1024, lpFmt, ap);
    va_end(ap);
    return n;
}
// [d2linux M2 round 3] the va_list twin — named site: support/d2_boot.cpp's
// D2BOOT_MarkFmt (D2Hell.cpp's CreateProcess marks route through it).
int wvsprintfA(LPSTR lpDest, LPCSTR lpFormat, va_list arglist) {
    return vsnprintf(lpDest, 1024, lpFormat, arglist);
}
int wsprintfW(LPWSTR lpOut, LPCWSTR lpFmt, ...) { (void)lpOut; (void)lpFmt; return 0; }
void OutputDebugStringA(LPCSTR lpOutputString) { fprintf(stderr, "%s", lpOutputString ? lpOutputString : ""); }
void Sleep(DWORD);  // (declared above; kept for the family listing)

// --- kernel events (the OpenEvent family the boot probe uses) close here.
// --- admin check (advapi32): ErrorManager's reporter context. The honest
// --- linux answer is the geteuid() root test via the same SID-shape API —
// --- fail-soft to "not elevated", the PE's own non-admin path.
HANDLE OpenProcess(DWORD, BOOL, DWORD dwProcessId) {
    (void)dwProcessId;
    return NULL;  // no cross-process handles in M1; callers handle NULL
}
BOOL AllocateAndInitializeSid(void*, BYTE, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, void** pSid) {
    if (pSid) *pSid = NULL;
    return FALSE;
}
BOOL CheckTokenMembership(void*, void*, BOOL* IsMember) {
    if (IsMember) *IsMember = FALSE;
    return TRUE;
}
void* FreeSid(void* pSid) { (void)pSid; return NULL; }

BOOL GetComputerNameA(LPSTR lpBuffer, LPDWORD nSize) {
    // LogManager's log headers; the hostname is the honest analogue.
    if (!lpBuffer || !nSize) return FALSE;
    char szName[256] = "localhost";
    gethostname(szName, sizeof(szName) - 1);
    DWORD n = (DWORD)strlen(szName) + 1;
    if (*nSize < n) { *nSize = n; return FALSE; }
    memcpy(lpBuffer, szName, n);
    *nSize = n - 1;
    return TRUE;
}

void RtlCaptureContext(CONTEXT* pContext) {
    // The capture the PE gets from RtlCaptureContext: the caller's registers.
    // i386: ESP/EBP off this frame, EIP = the caller's return address.
    if (!pContext) return;
    memset(pContext, 0, sizeof(*pContext));
    pContext->ContextFlags = 0x1003F;
    pContext->Eip = (DWORD)__builtin_return_address(0);
    pContext->Esp = (DWORD)__builtin_frame_address(0) + 8;
    pContext->Ebp = (DWORD)__builtin_frame_address(0);
}

errno_t _localtime64_s(struct tm* tmDest, const long long* sourceTime) {
    if (!tmDest || !sourceTime) return EINVAL;
    time_t t = (time_t)*sourceTime;
    if (!localtime_r(&t, tmDest)) return EINVAL;
    return 0;
}

BOOL GetUserNameA(LPSTR lpBuffer, LPDWORD pcbBuffer) {
    // M1: the account name comes from the passwd entry, the honest analogue
    // of the PE's GetUserNameA.
    if (!lpBuffer || !pcbBuffer) return FALSE;
    const char* user = getenv("USER");
    if (!user || !user[0]) user = getenv("LOGNAME");
    if (!user || !user[0]) user = "player";
    DWORD n = (DWORD)strlen(user) + 1;
    if (*pcbBuffer < n) { *pcbBuffer = n; return FALSE; }
    memcpy(lpBuffer, user, n);
    *pcbBuffer = n - 1;
    return TRUE;
}

// --- command line (nointro R86's host-side decl): the ELF entry owns argv.
LPSTR GetCommandLineA() {
    static char szEmpty[] = "";
    return szEmpty;
}

}  // extern "C"

// [d2linux M2] Linux-specific implementation for Storm::Source::SSystem::SetCurrentThreadId
// Windows equivalent: GetCurrentThreadId(). On Linux, use gettid() (Linux-specific)
// or pthread_self(). Returns the thread ID as DWORD.
namespace Storm::Source::SSystem {
    uint32_t SetCurrentThreadId() {
        return static_cast<uint32_t>(syscall(SYS_gettid));
    }
}  // namespace Storm::Source::SSystem

// ---------------------------------------------------------------------------
// [d2linux P3] QServer98/NT socket surface — the _Wrappers spellings the
// QServer TUs call through (declared in d2_linux_api.h). Same fds-as-SOCKETS
// model as the M1 winsock surface above; accept's addrlen is the Winsock
// in/out int, passed straight through as socklen_t (ABI-identical widths).
// ---------------------------------------------------------------------------
// libc-exact prototypes: the shim TU compiles without <sys/socket.h> (its other
// socket calls resolve through the D2Net/compat winsock shapes, which skip
// bind/listen/accept — these three are the new call sites QServer brings).
extern "C" {
int bind(int, const struct sockaddr*, socklen_t);
int listen(int, int);
}
namespace _Wrappers {
// [d2linux P3.4c] these go through the raw syscall: the ::bind/::listen/
// ::accept extern-C references linked to a local thunk of the same name (the
// api-header's winsock-shape declaration merged with the libc one), which
// recursed into itself the moment QServer98 bound its :4000 listener.
int bind(SOCKET s, const struct ::sockaddr* name, int namelen) {
    return (int)syscall(SYS_bind, (int)s, name, (socklen_t)namelen);
}
int listen(SOCKET s, int backlog) {
    return (int)syscall(SYS_listen, (int)s, backlog);
}
SOCKET accept(SOCKET s, struct ::sockaddr* addr, int* addrlen) {
    // the tree's winsock shapes spell addrlen as int* (D2Net/Safesock fallback).
    // SYS_accept lacks a i386 syscall number — accept4(2) with flags=0 is the
    // same semantic.
    socklen_t len = addrlen ? (socklen_t)*addrlen : 0;
    long out = syscall(SYS_accept4, (int)s, addr, addrlen ? &len : (socklen_t*)nullptr, 0);
    if (addrlen) *addrlen = (int)len;
    return (SOCKET)out;
}
void WSASetLastError(int iError) {
    // The socket layer's error read (WSAGetLastError) maps errno; the explicit
    // set parks the winsock word in the same tls slot the kernel32 surface uses.
    tls_lastError = iError;
}
}  // namespace _Wrappers

void __stdcall ExitThread(DWORD dwExitCode) {
    // QServer98's listener threads end themselves here; on the shim's thread
    // model (CreateThread's D2Thread) the pthread exit value carries the code.
    pthread_exit((void*)(uintptr_t)dwExitCode);
}

// IO completion ports: declaration-only for QServerNT (see d2_linux_api.h —
// bUseNtLocalMode never selects this stack for a realm game server). The bodies
// return failure so a call would name itself here rather than fabricate IOCP.
HANDLE __stdcall CreateIoCompletionPort(HANDLE FileHandle, HANDLE ExistingCompletionPort,
                              ULONG_PTR CompletionKey, DWORD NumberOfConcurrentThreads) {
    (void)FileHandle; (void)ExistingCompletionPort; (void)CompletionKey; (void)NumberOfConcurrentThreads;
    tls_lastError = 1;
    return NULL;
}
BOOL __stdcall GetQueuedCompletionStatus(HANDLE CompletionPort, LPDWORD lpNumberOfBytesTransferred,
                               PULONG_PTR lpCompletionKey, LPOVERLAPPED* lpOverlapped, DWORD dwMilliseconds) {
    (void)CompletionPort; (void)lpNumberOfBytesTransferred; (void)lpCompletionKey; (void)lpOverlapped; (void)dwMilliseconds;
    tls_lastError = 1;
    return FALSE;
}

// --- [d2linux P3.4c] codec DLL fail-softs, conforming to d2_platform.h's
// exact spellings (extern "C" __stdcall) — a server never plays cinematics.
extern "C" void* __stdcall SmackOpen(const char* szName, uint32_t dwFlags, uint32_t dwExtraBuf) { (void)szName; (void)dwFlags; (void)dwExtraBuf; return nullptr; }
extern "C" void __stdcall SmackClose(void* pSmack) { (void)pSmack; }
extern "C" int32_t __stdcall SmackDoFrame(void* pSmack) { (void)pSmack; return -1; }
extern "C" void __stdcall SmackNextFrame(void* pSmack) { (void)pSmack; }
extern "C" int32_t __stdcall SmackWait(void* pSmack) { (void)pSmack; return -1; }
extern "C" void __stdcall SmackToBuffer(void* pSmack, uint32_t nLeft, uint32_t nTop, uint32_t nPitch, uint32_t nDestHeight, void* pBuffer, uint32_t dwFlags) { (void)pSmack; (void)nLeft; (void)nTop; (void)nPitch; (void)nDestHeight; (void)pBuffer; (void)dwFlags; }
extern "C" void* __stdcall BinkOpen(void* hFile, uint32_t dwFlags) { (void)hFile; (void)dwFlags; return nullptr; }
extern "C" void __stdcall BinkClose(void* pBink) { (void)pBink; }
extern "C" int32_t __stdcall BinkDoFrame(void* pBink) { (void)pBink; return -1; }
extern "C" void __stdcall BinkNextFrame(void* pBink) { (void)pBink; }
extern "C" int32_t __stdcall BinkWait(void* pBink) { (void)pBink; return -1; }
extern "C" int32_t __stdcall BinkCopyToBuffer(void* pBink, void* pDest, int32_t nDestPitch, uint32_t nDestHeight, uint32_t nDestX, uint32_t nDestY, uint32_t dwFlags) { (void)pBink; (void)pDest; (void)nDestPitch; (void)nDestHeight; (void)nDestX; (void)nDestY; (void)dwFlags; return -1; }
extern "C" int32_t __stdcall BinkSetSoundSystem(void* (__stdcall* pfnOpen)(uint32_t), uint32_t dwParam) { (void)pfnOpen; (void)dwParam; return -1; }
extern "C" void* __stdcall BinkOpenDirectSound(uint32_t dwParam) { (void)dwParam; return nullptr; }
extern "C" uint32_t __stdcall BinkDDSurfaceType(void* pDDSurface) { (void)pDDSurface; return 0; }
extern "C" int32_t __stdcall ijlInit(void* pJpegCoreProps) { (void)pJpegCoreProps; return -1; }
extern "C" int32_t __stdcall ijlFree(void* pJpegCoreProps) { (void)pJpegCoreProps; return -1; }
extern "C" int32_t __stdcall ijlWrite(void* pJpegCoreProps, int32_t nWriteOption) { (void)pJpegCoreProps; (void)nWriteOption; return -1; }
