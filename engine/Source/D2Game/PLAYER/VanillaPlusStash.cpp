// vanilla-plus shared stash: server-side container (track N, round 1).
//
// Fork-owned TU (picked up by CMake's GLOB_RECURSE). Do not move this code
// into upstream files; upstream files only ever call the three entry points
// declared in VanillaPlusStash.h from thin VP-marked sites
// (PlayerTrade::ClickButton, PlayerSave::SaveGameAllGameTypes).
//
// ---------------------------------------------------------------------------
// How the shared page works (round 1 - one page, retail-shaped; two shared
// pages since R75, TEN since R82 - the toggle's param word carries the
// ABSOLUTE desired page 0 personal / 1..10 shared-N, and the shared sets
// live as per-page 'JM' blocks swapped into page 4 one at a time):
//
// While a shared page is ACTIVE, the player's INVPAGE_STASH (page 4)
// inventory holds that page's shared set - real item units materialized from
// the .sss file by the retail save-stream loader - and the personal set waits
// in a memory snapshot. Every retail stash flow works on it unchanged:
// grid draw, C->S 0x19 pick, C->S 0x18 place, swap 0x1F, gold buttons.
// The fork adds no packets, no item fields, no container code.
//
// Switching pages (client tab/arrows -> C->S 0x4F button 0x7D):
//   1. serialize the current page-4 set with the retail per-item encoder
//      (D2Common::ITEMS::Items::SerializeItem) into a 'JM' block - the
//      exact bytes the .d2s item block uses;
//   2. dematerialize those units (ITEM_RemoveItemFromCurrentLocation,
//      which also pushes the client 0x9D remove packets);
//   3. materialize the other set (PlayerSave::PLRSAVE_DispatchItemLoadByFormat,
//      format 0x60 - the same call the trade-cancel restore uses);
//   4. push the client 0x9C put-in-container packets for the new set;
//   5. swap the goldbank borrow (see below); on shared->personal also
//      write the .sss file.
//
// Shared gold borrows the retail UNITSTAT_goldbank stat while the shared
// page is active: the retail stash-gold deposit (0x4F/0x14) and withdraw
// (0x4F/0x13) buttons and the stash gold display keep working verbatim,
// but move shared gold. The toggle swaps goldbank between the personal
// snapshot and the shared pool; the save flush absorbs whatever the retail
// buttons moved back into the .sss.
//
// .d2s safety (owner constraint 2, invariant I1): the shared set never
// survives into a character save. VPSHARED_FlushBeforeSave runs at the top
// of PlayerSave::SaveGameAllGameTypes - the single dispatcher every save
// path (SP file, LAN buffer, BNet) goes through - and parks the shared
// page (write .sss, restore the personal set and the personal goldbank)
// BEFORE MakeSaveFile serializes. When the page is inactive the flush is a
// zero-op: no file IO, no marks, vanilla byte-for-byte.
//
// .sss format (<save dir>\_d2vp_shared.sss, own file, owner constraint 1):
//   v2 (written since R75 - "add a 2nd page and buttons/arrows to navigate";
//   widened to ten pages by R82 - "increase the shared stash pages to 10" -
//   the exact extension the header reserved room for: SAME magic + version,
//   only the page count and the pair table grow):
//     0   4   magic 'V','P','S','2'
//     4   2   version (u16, 2)
//     6   2   pageCount (u16, 10 since R82; pre-R82 files carry 2 and read
//             back with pages 3..10 empty - the next save rewrites ten)
//     8   4   shared gold (u32 - ONE pool across all pages)
//     12  8*N page records, N = pageCount: blockSize page-i (u32) at
//             12+8*i, checksum page-i (u32, additive byte-sum) at 16+8*i
//             (header is 12 + 8*N bytes: 28 at two pages, 92 at ten)
//     ..      page-1 item block: 'JM' + u16 count + retail item records
//     ..  ..  page-2..N item blocks, same shape, each right behind the last
//   v1 (pre-R75 field files, read back for compat): magic 'V','P','S','1',
//     version 1, pageCount 1, gold + one size/checksum pair + one block -
//     loaded as shared PAGE 1, pages 2..10 start empty; the next save
//     writes v2.
//   A v2 file carrying MORE pages than this build holds (a wider build
//   wrote it) is rejected whole - it needs a newer binary; the file on disk
//   is never touched by the failed read.
// Write is atomic (temp file + MoveFileExA replace) with a one-generation
// .bak kept behind it. Every failure degrades to a d2boot mark, never
// halts; a failed/degraded read never touches the file on disk.
//
// Scope guard: [features] shared_stash=1 in d2vp.ini AND
// pGame->nGameType == SGAMETYPE_SINGLEPLAYER. Other game types never
// engage: the intercept is false, the flush is a zero-op.
// ---------------------------------------------------------------------------

#include "Source/D2Game/PLAYER/VanillaPlusStash.h"

#include "Source/D2Client/D2ClientStrc.h"
#include "Source/D2Client/GAME/Game/SGAMEDATA.h"
#include "Source/D2Client/GAME/SCmd.h"
#include "Source/D2Client/UI/VanillaPlusCore.h"
#include "Source/Fog/Source/SFile.h"
#include <sys/stat.h>   // mkdir

// [P3.9] the realm server's char->account join table (defined in
// platform/linux/d2_linux_realm.cpp) — the stash needs it to key its file.
extern "C" const char* D2LINUX_JoinAccountLookup(const char* szChar); // SafeCreateDirectoryTree
#include "Source/D2Client/UI/VanillaPlusCore.h" // ALTTOGGLE_BuildIniPath (shared ini path helper)
#include "Source/D2Common/D2InventoryStrc.h"
#include "Source/D2Common/D2StatListExStrc.h"
#include "Source/D2Common/D2UnitStrc.h"
#include "Source/D2Common/INVENTORY/Inventory.h"
#include "Source/D2Common/ITEMS/Items.h"
#include "Source/D2Common/Stats/StatsEx.h"
#include "Source/D2Common/Unit.h"
#include "Source/D2Game/GAME/SCmd.h"
#include "Source/D2Game/ITEMS/ItemMode.h"
#include "Source/D2Game/PLAYER/PlayerSave.h"
#include "Source/D2Game/PLAYER/PlayerSave2.h"
#include "Source/D2Game/UNIT/Party.h"
#include "Source/D2Game/UNIT/SUnit.h"
#include "Source/D2Game/UNIT/sunitproxy.h" // [issue #42] SUNITPROXY_PurgeQueuedUnit
#include "Source/D2Game/GAME/Server.data.h"
#include "Source/D2Game/GAME/Clients.h"
#include "Source/Fog/D2PoolManagerStrc.h"
#include "Source/Fog/Memory.h"
#include "Source/Fog/Source/SFile.h"
#include "Source/globals/globals.h"
#include "Redivivus/d2_boot.h" // [d2boot]

#include <windows.h>
#include <string.h>
#include <stdio.h>

// Pool allocators - same #ifndef fallback shape as PlayerTrade.cpp (the
// macros live with their consumers, not in a common header).
// [P3.9] the shared stash's blocks are allocated with the null pool, which
// routes them through the process-wide TRACKED heap (the same allocator the
// engine's overflow blocks use). The pool blocks live in the GAME's Fog pool,
// whose address space is recycled when a second game is created — a free that
// then lands on a stale pool pointer aborts the process. The tracked heap is
// never recycled, so a stash block always frees correctly.
#ifndef D2_ALLOC_POOL_AT
#define D2_ALLOC_POOL_AT(pPool, size, szFile, nLine) Fog::Memory::AllocServerMemory((nullptr), (size), (szFile), (nLine), 0)
#endif

#ifndef D2_FREE_POOL_AT
#define D2_FREE_POOL_AT(pPool, p, szFile, nLine) Fog::Memory::FreeServerMemory((nullptr), (p), (szFile), (nLine), 0)
#endif

// ---------------------------------------------------------------------------
// Tunables

// Per-page serialization cap. The retail stash grid cannot hold more than
// 64 items even in pathological layouts (v1 page = the retail stash grid);
// a load claiming more is treated as a corrupt count (clamped, marked).
constexpr int VPSTASH_PAGE_ITEM_CAP = 64;
// 'JM' block buffer cap. The retail trade copy uses 0x2000; 0x4000 gives
// 64 worst-case item records generous headroom.
constexpr uint32_t VPSTASH_BLOCK_CAP = 0x4000;
// .sss header sizes (see format sketch above): v1 = one page (20 bytes);
// v2 = 12 bytes of common fields + one size/checksum pair per page.
constexpr uint32_t VPSTASH_HEADER_SIZE_V1 = 20;
// Shared pages this build writes (R82: ten - the owner's "If that works
// we'll do 10 pages. Then 100." roadmap; pre-R82 builds wrote two).
constexpr uint16_t VPSTASH_PAGE_COUNT = 10;
constexpr uint32_t VPSTASH_HEADER_SIZE_V2 = 12 + 8 * VPSTASH_PAGE_COUNT;
constexpr uint16_t VPSTASH_FILE_VERSION = 2;      // the shape this build writes
constexpr uint16_t VPSTASH_FILE_VERSION_V1 = 1;   // pre-R75 field files (read back)
constexpr uint16_t VPSTASH_PAGE_COUNT_V1 = 1;
// The shared pages (internal indices 0..9 = the UI's "page 1".."page 10" in
// marks and UI - the personal page is the retail page-4 set itself, not
// stored here).
constexpr int VPSTASH_PAGES = 10;

// ---------------------------------------------------------------------------
// Per-game state. v1 is single-player: one game per process. Ownership is
// pinned to the SGAMEDATA pointer - the first touch from a different game
// resets the state (the old game's memory pool is gone by then; the stale
// pointers are dropped, never dereferenced).

struct VPStashState {
    ::SGAMEDATA * pOwnerGame;   // owning game (ownership pin / lazy reset)
    char szAccount[64];         // [P3.9] whose shared stash is loaded ("" = none)
    char szCharType[8];         // [P3.9] "ladder"/"hardcore"/"std" — one stash per type
    int gbSharedActive;         // 1 while page 4 holds a shared page's set
    int gnActiveSharedPage;     // 0..VPSTASH_PAGES-1 - which shared page is materialized (while gbSharedActive)
    int gbSharedLoaded;         // 1 once the .sss was read this game (success or degrade)
    uint32_t dwSharedGold;      // shared gold pool - ONE pool across all pages (.sss header)
    uint32_t dwPersonalGoldSnapshot; // goldbank value at toggle-to-shared
    uint8_t * pPersonalBlock;   // 'JM' block of the personal set while a shared page is active
    uint32_t nPersonalSize;
    uint8_t * apSharedBlock[VPSTASH_PAGES]; // 'JM' block per shared page (loaded / last serialized)
    uint32_t anSharedSize[VPSTASH_PAGES];
};

// Plain BSS static (zero-init by definition): no guard macro needed - the
// state holds no code pointers and the ownership pin keeps stale pools from
// ever being dereferenced.
static VPStashState s_VpStash = {};

// [vanilla-plus shared-stash] ini gate, server side. Same file, same key,
// same 2 s hot-read cadence as the client gate (the SP server runs in the
// same process, so the exe dir is identical). Missing/garbage = 0 = inert.
static int s_nVpStashGateCache = 0;
static DWORD s_dwVpStashGateTick = 0;

static BOOL VPSHARED_FeatureActive() {
    DWORD dwNow = GetTickCount();
    if (!s_dwVpStashGateTick || dwNow - s_dwVpStashGateTick >= 2000) {
        char szIniPath[260];
        s_dwVpStashGateTick = dwNow;
        if (ALTTOGGLE_BuildIniPath(szIniPath)) {
            // Missing file/section/key or a non-numeric value = 0 = inert.
            s_nVpStashGateCache = GetPrivateProfileIntA("features", "shared_stash", 0, szIniPath) ? 1 : 0;
        } else {
            s_nVpStashGateCache = 0;
        }
    }
    return s_nVpStashGateCache;
}

// Drop the state if it belongs to a previous game (its memory pool was
// freed at teardown; the pointers are stale and must never be touched).
static void VPSHARED_EnsureOwner(::SGAMEDATA * pGame) {
    if (s_VpStash.pOwnerGame == pGame) {
        return;
    }
    s_VpStash = {};
    s_VpStash.pOwnerGame = pGame;
}

// [P3.9] resolve the account + character type from the GAME's client list,
// not from a unit pointer: the save flush and the first toggle can both run
// before any unit is linked, and the per-type key must be right before the
// first write. The realm join table maps char -> account.
static void VPSHARED_ResolveKeyFromGame(::SGAMEDATA * pGame) {
    if (!pGame) return;
    for (D2ClientStrc * pClient = pGame->pClient; pClient; pClient = pClient->pNext) {
        if (!pClient->szCharName[0]) continue;
        if (!s_VpStash.szAccount[0]) {
            const char * szAcct = D2LINUX_JoinAccountLookup(pClient->szCharName);
            if (szAcct) snprintf(s_VpStash.szAccount, sizeof(s_VpStash.szAccount), "%s", szAcct);
        }
        if (!s_VpStash.szCharType[0]) {
            uint16_t wStatus = pClient->nCharacterStatus;
            bool bLadder = (wStatus & 0x40) != 0;
            bool bHardcore = (wStatus & 0x04) != 0;
            if (bHardcore) snprintf(s_VpStash.szCharType, sizeof(s_VpStash.szCharType), bLadder ? "hclad" : "hc");
            else snprintf(s_VpStash.szCharType, sizeof(s_VpStash.szCharType), bLadder ? "stdlad" : "std");
        }
        return;  // first real character in the game is the one playing
    }
}

static BOOL VPSHARED_IsSinglePlayerGame(::SGAMEDATA * pGame) {
    // [P3.9] realm games are hosted by THIS server with BattleNetServerService
    // installed and report a BNet host type (nGameType 0), so the retail
    // single-player test refused every realm game and the toggle was dead.
    // A realm game is our server's own authority for the shared page exactly
    // as an offline game is, so accept it too.
    if (pGame && pGame->nGameType == SGAMETYPE_SINGLEPLAYER) {
        return TRUE;
    }
    return pGame && IsBattleNetServer != 0;
}

// ---------------------------------------------------------------------------
// File layer

static void VPSHARED_BuildFilePath(char * szOut, size_t nSize) {
    char szSaveDir[1024];
    szOut[0] = '\0';
    Fog::Source::SFile::GetAndCreateSavePath(szSaveDir, 0x400);
    /* [issue #42] the portable-save gate silently fell through twice; log the
     * resolved directory once so the next run names the real cause instead of
     * another guess. */
    {
        static int s_nDumped = 0;
        if (!s_nDumped) {
            s_nDumped = 1;
            D2BOOT_MarkFmt("stash path: saveDir='%s'", szSaveDir); // [d2boot]
        }
    }
    // [P3.9] two fixes, both found on the realm server:
    // 1. The registry save path comes back Windows-shaped (backslashes), but
    //    the .sss goes through CreateFileA -> libc open, which cannot resolve
    //    them — the write failed with ENOENT every time and the stash never
    //    persisted. Normalise to '/', which Windows also accepts.
    // 2. Nothing on the realm server creates the directory (realm character
    //    saves go through fpSaveDatabaseCharacter -> redis, never to disk), so
    //    create it the way SFile does for its own path.
    for (char * q = szSaveDir; *q; ++q) {
        if (*q == '\\') *q = '/';
    }
    // mkdir -p over the '/'-separated path. SafeCreateDirectoryTree cannot do
    // it: it only splits on '\\' (so a normalised path creates nothing) and
    // stops before the final component (no trailing separator). The write was
    // failing ENOENT for exactly this reason and the stash never persisted.
    for (char * q = szSaveDir + 1; *q; ++q) {
        if (*q != '/') continue;
        char saved = *q;
        *q = '\0';
        mkdir(szSaveDir, 0755);   // EEXIST is fine
        *q = saved;
    }
    mkdir(szSaveDir, 0755);
    // [P3.9] per-account on the realm: one file per account, so two accounts
    // hosting on this server never see each other's stash. SP keeps the
    // un-suffixed name (its account is the single local one and the old file
    // stays valid).
    if (s_VpStash.szAccount[0]) {
        // account names are [a-z0-9] realm-side; keep the file name safe
        char szSafe[64];
        char * d = szSafe;
        for (const char * q = s_VpStash.szAccount; *q && d < szSafe + sizeof(szSafe) - 1; ++q) {
            *d++ = (*q == '\\' || *q == '/' || *q == ':' || *q == ' ') ? '_' : *q;
        }
        *d = '\0';
        sprintf(szOut, "%s_d2vp_shared_%s_%s.sss", szSaveDir, szSafe,
                s_VpStash.szCharType[0] ? s_VpStash.szCharType : "std");
        return;
    }
    sprintf(szOut, "%s_d2vp_shared.sss", szSaveDir);
}


// Additive byte-sum, the .d2s checksum convention.
static uint32_t VPSHADOW_BlockChecksum(const uint8_t * pBytes, uint32_t nSize) {
    uint32_t dwSum = 0;
    for (uint32_t i = 0; i < nSize; ++i) {
        dwSum += pBytes[i];
    }
    return dwSum;
}

// Read + validate one 'JM' page block out of an open file at dwFileOffset.
// dwBlockSize / dwChecksum come from the file header. On success the page's
// block/size are stored (a < 4-byte record is a legitimately empty page and
// stores null/0); on any failure the page starts empty and a mark says why -
// the file on disk is never touched by a misread. Returns 1 when the page
// ended stored-or-empty-by-design, 0 on real corruption (the caller uses a
// page-1 failure to chase the .bak generation, v1 behavior).
static int VPSHARED_IngestPageBlock(HANDLE hFile, int nPage, uint32_t dwBlockSize,
                                    uint32_t dwChecksum, uint32_t dwFileOffset, uint32_t dwFileSize) {
    if (s_VpStash.apSharedBlock[nPage]) {
        D2_FREE_POOL_AT(s_VpStash.pOwnerGame->pMemoryPool, s_VpStash.apSharedBlock[nPage],
                        ".\\PLAYER\\VanillaPlusStash.cpp", 0x101);
        s_VpStash.apSharedBlock[nPage] = nullptr;
    }
    s_VpStash.anSharedSize[nPage] = 0;

    if (dwFileOffset > dwFileSize || dwBlockSize > dwFileSize - dwFileOffset || dwBlockSize > VPSTASH_BLOCK_CAP) {
        D2BOOT_Mark("shared stash: bad header (size) - starting empty"); // [d2boot]
        return 0;
    }
    if (dwBlockSize < 4) {
        // Below the 'JM'+count minimum: an empty page record - nothing to load.
        return 1;
    }

    uint8_t * pBlock = (uint8_t *)D2_ALLOC_POOL_AT(s_VpStash.pOwnerGame->pMemoryPool, VPSTASH_BLOCK_CAP,
                                                   ".\\PLAYER\\VanillaPlusStash.cpp", 0x101);
    if (!pBlock) {
        D2BOOT_Mark("shared stash: read failed - starting empty"); // [d2boot]
        return 0;
    }

    LARGE_INTEGER liAt;
    liAt.QuadPart = (int64_t)dwFileOffset;
    DWORD dwGot = 0; // DWORD, not uint32_t: ReadFile's out-param is LPDWORD (win32 'long'), mingw32 rejects unsigned int*
    if (!SetFilePointerEx(hFile, liAt, nullptr, FILE_BEGIN) ||
        !ReadFile(hFile, pBlock, dwBlockSize, &dwGot, nullptr) || dwGot != dwBlockSize) {
        D2_FREE_POOL_AT(s_VpStash.pOwnerGame->pMemoryPool, pBlock, ".\\PLAYER\\VanillaPlusStash.cpp", 0x121);
        D2BOOT_Mark("shared stash: read failed - starting empty"); // [d2boot]
        return 0;
    }
    if (VPSHADOW_BlockChecksum(pBlock, dwBlockSize) != dwChecksum) {
        D2_FREE_POOL_AT(s_VpStash.pOwnerGame->pMemoryPool, pBlock, ".\\PLAYER\\VanillaPlusStash.cpp", 0x10b);
        D2BOOT_Mark("shared stash: checksum fail - file - starting empty"); // [d2boot]
        return 0;
    }
    if (pBlock[0] != 'J' || pBlock[1] != 'M') {
        D2_FREE_POOL_AT(s_VpStash.pOwnerGame->pMemoryPool, pBlock, ".\\PLAYER\\VanillaPlusStash.cpp", 0x10f);
        D2BOOT_Mark("shared stash: bad item block header - starting empty"); // [d2boot]
        return 0;
    }

    uint16_t nCount = (uint16_t)(pBlock[2] | (pBlock[3] << 8));
    if (nCount > VPSTASH_PAGE_ITEM_CAP) {
        // Clamp in memory only - the on-disk file stays verbatim.
        D2BOOT_MarkFmt("shared stash: item count %d out of range - clamped", (int)nCount); // [d2boot]
        pBlock[2] = (uint8_t)VPSTASH_PAGE_ITEM_CAP;
        pBlock[3] = 0;
    }
    s_VpStash.apSharedBlock[nPage] = pBlock;
    s_VpStash.anSharedSize[nPage] = dwBlockSize;
    return 1;
}

// Items-on-page helper for the load marks (0 when the page is empty).
static int VPSHARED_PageItemCount(int nPage) {
    if (nPage < 0 || nPage >= VPSTASH_PAGES || !s_VpStash.apSharedBlock[nPage] || s_VpStash.anSharedSize[nPage] < 4) {
        return 0;
    }
    return (int)(uint16_t)(s_VpStash.apSharedBlock[nPage][2] | (s_VpStash.apSharedBlock[nPage][3] << 8));
}

// Validate + ingest one file (path given). Returns 1 with the shared
// blocks/gold filled - a v2 file fills the pages it carries (a pre-R82 file:
// pages 1-2; pages 3..10 stay empty), a v1 file fills page 1 - or 0 to start
// empty (file left untouched on disk; the caller then retries the .bak
// generation).
static int VPSHARED_TryReadFile(const char * szPath) {
    HANDLE hFile = CreateFileA(szPath, GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        D2BOOT_Mark("shared stash: no file - starting empty"); // [d2boot]
        return 0;
    }

    uint8_t aHeader[VPSTASH_HEADER_SIZE_V2];
    DWORD dwRead = 0;
    int nOk = 0;
    // Every shape shares the first 20 bytes; a v2 file carries one more
    // size/checksum pair per page beyond the first, read after the shape
    // check below.
    if (ReadFile(hFile, aHeader, VPSTASH_HEADER_SIZE_V1, &dwRead, nullptr) && dwRead == VPSTASH_HEADER_SIZE_V1) {
        const uint8_t aMagicV1[4] = { 'V', 'P', 'S', '1' };
        const uint8_t aMagicV2[4] = { 'V', 'P', 'S', '2' };
        uint16_t nVersion = (uint16_t)(aHeader[4] | (aHeader[5] << 8));
        uint16_t nPages = (uint16_t)(aHeader[6] | (aHeader[7] << 8));
        uint32_t dwGold = *(uint32_t *)&aHeader[8];
        // v2 kept its magic + version across the R82 ten-page widening: the
        // page count is accepted at any width this build can hold (1..10),
        // so pre-R82 files (2 pages) load and the pages they don't carry
        // start empty (BSS zero). A file written by a WIDER build
        // (pageCount > 10) is rejected whole - it needs a newer binary.
        int nIsV1 = memcmp(aHeader, aMagicV1, 4) == 0 && nVersion == VPSTASH_FILE_VERSION_V1 && nPages == VPSTASH_PAGE_COUNT_V1;
        int nIsV2 = memcmp(aHeader, aMagicV2, 4) == 0 && nVersion == VPSTASH_FILE_VERSION
                    && nPages >= 1 && nPages <= VPSTASH_PAGE_COUNT;
        uint32_t dwHeaderSize = 12 + 8 * (uint32_t)nPages; // v1's 1 page -> the 20-byte header
        LARGE_INTEGER liSize;
        uint32_t dwFileSize = (GetFileSizeEx(hFile, &liSize) && liSize.QuadPart >= 0 && liSize.QuadPart <= 0xffffffffll)
                                  ? (uint32_t)liSize.QuadPart : 0xffffffffu;
        if (!nIsV1 && !nIsV2) {
            D2BOOT_Mark("shared stash: bad header (magic/version) - starting empty"); // [d2boot]
        } else if (nIsV2 && !(ReadFile(hFile, aHeader + VPSTASH_HEADER_SIZE_V1,
                                       dwHeaderSize - VPSTASH_HEADER_SIZE_V1, &dwRead, nullptr) &&
                             dwRead == dwHeaderSize - VPSTASH_HEADER_SIZE_V1)) {
            D2BOOT_Mark("shared stash: header read failed - starting empty"); // [d2boot]
        } else {
            s_VpStash.dwSharedGold = dwGold;
            // One ingest pass serves every shape: page i's size/checksum
            // record lives at header[12+8i]/[16+8i] and its block right
            // behind the previous page's. v1 is literally the 1-page shape
            // (page 0 at offset 20); a v2 file's pages chain from its own
            // header size.
            uint32_t dwSize0 = *(uint32_t *)&aHeader[12];
            if (dwHeaderSize > dwFileSize || dwSize0 > dwFileSize - dwHeaderSize) {
                // Validate page-1's extent HERE so a later page's offset
                // below cannot run past the file (IngestPageBlock re-checks
                // every page against the same bounds).
                D2BOOT_Mark("shared stash: bad header (size) - starting empty"); // [d2boot]
            } else {
                int nPage0Ok = 1;
                uint32_t dwOff = dwHeaderSize;
                for (int i = 0; i < (int)nPages; ++i) {
                    int nOkI = VPSHARED_IngestPageBlock(hFile, i, *(uint32_t *)&aHeader[12 + 8 * i],
                                                        *(uint32_t *)&aHeader[16 + 8 * i], dwOff, dwFileSize);
                    if (i == 0) {
                        // Page 1's verdict drives the .bak chase (v1
                        // behavior); a corrupt later page degrades to an
                        // empty page only.
                        nPage0Ok = nOkI;
                    }
                    dwOff += *(uint32_t *)&aHeader[12 + 8 * i];
                }
                nOk = nPage0Ok;
            }
            int nTotalItems = 0;
            for (int i = 0; i < (int)nPages; ++i) {
                nTotalItems += VPSHARED_PageItemCount(i);
            }
            if (nIsV1) {
                D2BOOT_MarkFmt("shared stash: loaded %d items (gold %d) (v1 file)",
                               nTotalItems, (int)dwGold); // [d2boot]
            } else {
                if (nPages < VPSTASH_PAGE_COUNT) {
                    D2BOOT_MarkFmt("shared stash: v2 file has %d pages - pages %d..%d start empty (pre-R82 file)",
                                   (int)nPages, (int)nPages + 1, (int)VPSTASH_PAGE_COUNT); // [d2boot]
                }
                D2BOOT_MarkFmt("shared stash: loaded %d items in %d pages (gold %d)",
                               nTotalItems, (int)nPages, (int)dwGold); // [d2boot]
            }
        }
    } else {
        D2BOOT_Mark("shared stash: header read failed - starting empty"); // [d2boot]
    }

    CloseHandle(hFile);
    return nOk;
}

// [P3.9] the account a player belongs to, via the client record. Empty when
// the client cannot be resolved (SP-without-realm logs in with none).
static void VPSHARED_AccountOf(D2UnitStrc * pUnit, char * szOut, size_t nSize) {
    szOut[0] = '\0';
    D2ClientStrc * pClient = pUnit ? D2Game::UNIT::SUnit::SUNIT_GetClient(
        pUnit, ".\\PLAYER\\VanillaPlusStash.cpp", 0x1) : nullptr;
    if (pClient) {
        D2Game::GAME::Clients::GetAccountName(pClient, szOut);
        if (szOut[0]) return;
    }
    // [P3.9] the realm path: the client's account field is often still empty
    // when the stash is first keyed (the save flush runs before the toggle),
    // so fall back to the realm server's own char->account join table.
    if (pClient && pClient->szCharName[0]) {
        const char* szAcct = D2LINUX_JoinAccountLookup(pClient->szCharName);
        if (szAcct) {
            snprintf(szOut, nSize, "%s", szAcct);
        }
    }
}

// [P3.9] the character-type tag the stash is keyed by: ladder, hardcore and
// standard characters each get their OWN shared stash (a ladder char's stash
// must not be visible to a non-ladder one, and hardcore is a separate world).
static void VPSHARED_CharTypeOf(D2UnitStrc * pUnit, char * szOut, size_t nSize) {
    szOut[0] = '\0';
    D2ClientStrc * pClient = pUnit ? D2Game::UNIT::SUnit::SUNIT_GetClient(
        pUnit, ".\\PLAYER\\VanillaPlusStash.cpp", 0x1) : nullptr;
    if (!pClient) return;
    // [P3.9] FOUR paths, expansion only: ladder and hardcore are independent
    // axes, so std / std-ladder / hc / hc-ladder each get their own stash.
    uint16_t wStatus = pClient->nCharacterStatus;
    bool bLadder = (wStatus & 0x40) != 0;
    bool bHardcore = (wStatus & 0x04) != 0;
    if (bHardcore) snprintf(szOut, nSize, bLadder ? "hclad" : "hc");
    else snprintf(szOut, nSize, bLadder ? "stdlad" : "std");
}
// Lazy read of the shared file. One attempt per game: a degraded read keeps
// its verdict for the session (the on-disk file is never touched by a
// misread, so nothing is destroyed and the owner can inspect it).
static void VPSHARED_EnsureLoaded() {
    if (s_VpStash.gbSharedLoaded) {
        return;
    }
    s_VpStash.gbSharedLoaded = 1;
    // [P3.9] the per-account file name needs the account BEFORE the path is
    // built. The toggle path sets it from the unit's client, but a save-flush
    // (which also loads) runs before any toggle — without this the stash read
    // and wrote the un-suffixed file and the per-account one was never seen.
    if (!s_VpStash.szAccount[0]) {
        VPSHARED_AccountOf(nullptr, s_VpStash.szAccount, sizeof(s_VpStash.szAccount));
    }
    if (!s_VpStash.szCharType[0]) {
        VPSHARED_CharTypeOf(nullptr, s_VpStash.szCharType, sizeof(s_VpStash.szCharType));
    }
    VPSHARED_ResolveKeyFromGame(s_VpStash.pOwnerGame);

    char szPath[1100];
    VPSHARED_BuildFilePath(szPath, sizeof(szPath));
    if (VPSHARED_TryReadFile(szPath)) {
        return;
    }
    // Primary failed (or missing): retry once with the .bak generation.
    char szBak[1100];
    sprintf(szBak, "%s.bak", szPath);
    VPSHARED_TryReadFile(szBak);
}

// Atomic write: full temp file, one-generation .bak of the old file, then
// MoveFileExA replace. Any failure leaves the old file + .bak untouched and
// keeps the session memory copy (mark says which).
static void VPSHARED_WriteFileLocked() {
    char szPath[1100];
    VPSHARED_BuildFilePath(szPath, sizeof(szPath));

    uint32_t aSizes[VPSTASH_PAGES];
    uint32_t dwTotal = VPSTASH_HEADER_SIZE_V2;
    for (int i = 0; i < VPSTASH_PAGES; ++i) {
        aSizes[i] = s_VpStash.anSharedSize[i];
        dwTotal += aSizes[i];
    }

    uint8_t * pOut = (uint8_t *)D2_ALLOC_POOL_AT(s_VpStash.pOwnerGame->pMemoryPool, dwTotal,
                                                 ".\\PLAYER\\VanillaPlusStash.cpp", 0x13b);
    if (!pOut) {
        D2BOOT_Mark("shared stash: write failed (alloc) - keeping memory copy"); // [d2boot]
        return;
    }

    pOut[0] = 'V'; pOut[1] = 'P'; pOut[2] = 'S'; pOut[3] = '2';
    pOut[4] = (uint8_t)(VPSTASH_FILE_VERSION & 0xff);
    pOut[5] = (uint8_t)(VPSTASH_FILE_VERSION >> 8);
    pOut[6] = (uint8_t)(VPSTASH_PAGE_COUNT & 0xff);
    pOut[7] = (uint8_t)(VPSTASH_PAGE_COUNT >> 8);
    *(uint32_t *)&pOut[8] = s_VpStash.dwSharedGold;
    uint32_t dwAt = VPSTASH_HEADER_SIZE_V2;
    for (int i = 0; i < VPSTASH_PAGES; ++i) {
        *(uint32_t *)&pOut[12 + 8 * i] = aSizes[i];
        *(uint32_t *)&pOut[16 + 8 * i] = aSizes[i] ? VPSHADOW_BlockChecksum(s_VpStash.apSharedBlock[i], aSizes[i]) : 0;
        if (aSizes[i]) {
            memcpy(pOut + dwAt, s_VpStash.apSharedBlock[i], aSizes[i]);
        }
        dwAt += aSizes[i];
    }

    char szTmp[1100];
    char szBak[1100];
    sprintf(szTmp, "%s.tmp", szPath);
    sprintf(szBak, "%s.bak", szPath);

    HANDLE hFile = CreateFileA(szTmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        D2BOOT_MarkFmt("shared stash: write failed (%d) tmp=\"%s\" - keeping memory copy",
                       (int)GetLastError(), szTmp); // [d2boot]
        D2_FREE_POOL_AT(s_VpStash.pOwnerGame->pMemoryPool, pOut, ".\\PLAYER\\VanillaPlusStash.cpp", 0x155);
        return;
    }

    DWORD dwWritten = 0;
    int nFailed = (!WriteFile(hFile, pOut, dwTotal, &dwWritten, nullptr) || dwWritten != dwTotal);
    FlushFileBuffers(hFile);
    CloseHandle(hFile);
    D2_FREE_POOL_AT(s_VpStash.pOwnerGame->pMemoryPool, pOut, ".\\PLAYER\\VanillaPlusStash.cpp", 0x161);
    if (nFailed) {
        D2BOOT_MarkFmt("shared stash: write failed (%d) - keeping memory copy", (int)GetLastError()); // [d2boot]
        return;
    }

    // One-generation .bak of the previous file (best effort - a missing
    // previous file is the normal first-save case).
    CopyFileA(szPath, szBak, FALSE);
    if (!MoveFileExA(szTmp, szPath, MOVEFILE_REPLACE_EXISTING)) {
        D2BOOT_MarkFmt("shared stash: write failed (rename %d) - keeping memory copy", (int)GetLastError()); // [d2boot]
        return;
    }

    D2BOOT_MarkFmt("shared stash: saved (%d bytes, gold %d)", (int)dwTotal, (int)s_VpStash.dwSharedGold); // [d2boot]
}

// ---------------------------------------------------------------------------
// Page-4 serialization / dematerialization / materialization

// Serialize the player's current INVPAGE_STASH set into a fresh pool buffer
// using the retail per-item encoder (the .d2s item-block bytes). Returns 1
// with (*ppOut, *pnSize) set (null/0 for an empty page), 0 on failure.
static int VPSHARED_SerializePage4(::SGAMEDATA * pGame, D2UnitStrc * pUnit, uint8_t ** ppOut, uint32_t * pnSize) {
    *ppOut = nullptr;
    *pnSize = 0;
    if (!pUnit || !pUnit->pInventory) {
        return 1;
    }

    uint8_t * pBlock = (uint8_t *)D2_ALLOC_POOL_AT(pGame->pMemoryPool, VPSTASH_BLOCK_CAP,
                                                   ".\\PLAYER\\VanillaPlusStash.cpp", 0x17c);
    if (!pBlock) {
        D2BOOT_Mark("shared stash: page serialize failed (alloc)"); // [d2boot]
        return 0;
    }

    pBlock[0] = 'J';
    pBlock[1] = 'M';
    uint16_t nCount = 0;
    uint8_t * pCursor = pBlock + 4;
    uint8_t * pEnd = pBlock + VPSTASH_BLOCK_CAP;

    for (D2UnitStrc * pNode = D2Common::INVENTORY::Inventory::INVENTORY_GetFirstItem(pUnit->pInventory); pNode;
         pNode = D2Common::INVENTORY::Inventory::INVENTORY_GetNextItem(pNode)) {
        D2UnitStrc * pCarried = D2Common::INVENTORY::Inventory::GetCarriedItem(pNode);
        if (!pCarried || pCarried->eUnitType != UNIT_ITEM) {
            continue;
        }
        if (D2Common::ITEMS::Items::ITEM_GetContainingInventoryPage(pCarried) != INVPAGE_STASH) {
            continue;
        }
        if (nCount >= VPSTASH_PAGE_ITEM_CAP) {
            D2BOOT_Mark("shared stash: page item cap reached - clamped"); // [d2boot]
            break;
        }
        // Retail per-item encoder, same call shape as the .d2s writer
        // (SAVE_SerializeInventoryItems): own statlist marker, all items.
        int nWritten = D2Common::ITEMS::Items::SerializeItem(pCarried, pCursor, (size_t)(pEnd - pCursor),
                                                             (D2StatListExStrc *)0x1, 1, 0);
        if (nWritten < 0) {
            D2BOOT_Mark("shared stash: page serialize failed (encoder)"); // [d2boot]
            D2_FREE_POOL_AT(pGame->pMemoryPool, pBlock, ".\\PLAYER\\VanillaPlusStash.cpp", 0x19c);
            return 0;
        }
        pCursor += nWritten;
        ++nCount;
    }

    pBlock[2] = (uint8_t)(nCount & 0xff);
    pBlock[3] = (uint8_t)(nCount >> 8);
    *ppOut = pBlock;
    *pnSize = (uint32_t)(pCursor - pBlock);
    return 1;
}

// Snapshot the page-4 item units into a fixed array (max VPSTASH_PAGE_ITEM_CAP).
static int VPSHARED_CollectPage4(D2UnitStrc * pUnit, D2UnitStrc ** apItems, int nMax) {
    int nItems = 0;
    if (!pUnit || !pUnit->pInventory) {
        return 0;
    }
    for (D2UnitStrc * pNode = D2Common::INVENTORY::Inventory::INVENTORY_GetFirstItem(pUnit->pInventory); pNode;
         pNode = D2Common::INVENTORY::Inventory::INVENTORY_GetNextItem(pNode)) {
        D2UnitStrc * pCarried = D2Common::INVENTORY::Inventory::GetCarriedItem(pNode);
        if (!pCarried || pCarried->eUnitType != UNIT_ITEM) {
            continue;
        }
        if (D2Common::ITEMS::Items::ITEM_GetContainingInventoryPage(pCarried) != INVPAGE_STASH) {
            continue;
        }
        if (nItems >= nMax) {
            break;
        }
        apItems[nItems++] = pCarried;
    }
    return nItems;
}

// Dematerialize: detach + free every page-4 unit. The removal helper also
// sends the client 0x9D remove packets, so the grid empties on screen.
static void VPSHARED_DematerializePage4(::SGAMEDATA * pGame, D2UnitStrc * pUnit) {
    D2UnitStrc * apItems[VPSTASH_PAGE_ITEM_CAP];
    int nItems = VPSHARED_CollectPage4(pUnit, apItems, VPSTASH_PAGE_ITEM_CAP);
    for (int i = 0; i < nItems; ++i) {
        // [issue #42] The free below hands the unit's memory back, but an NPC
        // proxy queue entry can still hold a RAW pointer to it (queued by a
        // purchase/gamble in the same tick). SUNITPROXY_ProcessNpcItemQueue
        // would then read pUnit->nUnitGUID off freed memory - a use-after-free
        // whose client-side fallout was the corrupt 0x9C item echo that
        // DEP-faulted HandleItemSwapInContainer (crash 20261204-221029).
        // Purge first: the entry is unlinked and returned to the game pool.
        D2Game::UNIT::sunitproxy::SUNITPROXY_PurgeQueuedUnit(pGame, apItems[i]);
        // Frees the unit (ITEM_DeleteItemAndFreeUnit) and notifies the client.
        D2Game::ITEMS::ItemMode::ITEM_RemoveItemFromCurrentLocation(pGame, pUnit, apItems[i]);
    }
}

// Materialize a 'JM' block into the (now empty) page 4 and push the client
// 0x9C put-in-container packets for everything that landed.
static void VPSHARED_MaterializePage4(::SGAMEDATA * pGame, D2UnitStrc * pUnit, uint8_t * pBlock, uint32_t nSize) {
    if (!pBlock || nSize < 4) {
        return;
    }

    short int * pAfter = nullptr;
    // Format 0x60 (the 1.10+ .d2s item-list version), no page handler - the
    // same restore call the trade-cancel backup uses. Placement comes from
    // each record's own location bits (stash + x/y), retail decode.
    int nResult = D2Game::PLAYER::PlayerSave::PLRSAVE_DispatchItemLoadByFormat(pGame, pUnit, pBlock, 0x60, (int32_t)nSize, 0, &pAfter);
    if (nResult) {
        D2BOOT_MarkFmt("shared stash: load error %d - partial page", nResult); // [d2boot]
        return;
    }

    D2ClientStrc * pClient = D2Game::UNIT::SUnit::SUNIT_GetClient(pUnit, ".\\PLAYER\\VanillaPlusStash.cpp", 0x1d5);
    if (!pClient) {
        return; // No client to resync (should not happen in SP) - state is still correct.
    }

    D2UnitStrc * apItems[VPSTASH_PAGE_ITEM_CAP];
    int nItems = VPSHARED_CollectPage4(pUnit, apItems, VPSTASH_PAGE_ITEM_CAP);
    // The standard full-flag complement every retail put-in-container send
    // [issue #42] Materialization is the only place a shared page's items and
    // their grid positions are (re)created. If a cell stays bound to an item
    // after it has moved, either the block carries a duplicate GUID (two units
    // claiming one cell) or a stale x/y. Log the exact set so the next field
    // run pins which: "guid=... page=N x=.. y=..".
    for (int i = 0; i < nItems; ++i) {
        D2UnitStrc * pIt = apItems[i];
        D2BOOT_MarkFmt("shared stash: mat %d/%d guid=%u page=%d x=%d y=%d",
                       i + 1, nItems, (unsigned)pIt->nUnitGUID,
                       (int)D2Common::ITEMS::Items::ITEM_GetContainingInventoryPage(pIt),
                       D2Common::Units::GetXPosFromDynamicPathUnit(pIt),
                       D2Common::Units::GetYPosFromDynamicPathUnit(pIt)); // [d2boot]
    }
    // uses (Player.cpp / UNIT/Item.cpp).
    for (int i = 0; i < nItems; ++i) {
        D2Game::GAME::SCmd::Send0x9CItemPutInContainer(pClient, pUnit, apItems[i],
            ~(ITEMFLAG_TAGGED | ITEMFLAG_DROW | ITEMFLAG_CURSED | ITEMFLAG_STAFFMODS | ITEMFLAG_MAGICAL |
              ITEMFLAG_RUNEWORD | ITEMFLAG_CRUDE | ITEMFLAG_PLAYERNAME | ITEMFLAG_SAVED | ITEMFLAG_ETHEREAL |
              ITEMFLAG_COMPACT | ITEMFLAG_100000 | ITEMFLAG_SERVER | ITEMFLAG_RESTRICT | ITEMFLAG_BEGINNER |
              ITEMFLAG_BODYPART | ITEMFLAG_HARDCORE | ITEMFLAG_DISABLED | ITEMFLAG_NEW | ITEMFLAG_MONSTER |
              ITEMFLAG_SOCKETED | ITEMFLAG_SORTED | ITEMFLAG_RESTORED | ITEMFLAG_BROKEN | ITEMFLAG_TAKEN |
              ITEMFLAG_ADDED | ITEMFLAG_REMOVED | ITEMFLAG_IDENTIFIED | ITEMFLAG_IGNORE | ITEMFLAG_CURSOR |
              ITEMFLAG_BOUGHT | ITEMFLAG_RELOAD));
    }
}

// ---------------------------------------------------------------------------
// Page activation (the whole feature)

// Activate shared page nPage (internal index 0..VPSTASH_PAGES-1 = the UI's
// "page 1".."page 10"; the client sends the 1-based number in the 0x4F param
// word). Three cases:
//   personal -> page nPage : snapshot the personal set, materialize page
//                            nPage, borrow the goldbank (v1 toggle shape);
//   page A   -> page B     : serialize page 4 into page A's block, page B's
//                            block materializes - the goldbank borrow simply
//                            continues (ONE pool across all pages) and the
//                            .sss is written on the next restore-to-personal
//                            (or save flush), as in v1;
//   page nPage again       : idempotent no-op (the client may repeat).
static void VPSHARED_ActivatePage(::SGAMEDATA * pGame, D2UnitStrc * pUnit, int nPage) {
    if (nPage < 0 || nPage >= VPSTASH_PAGES) {
        return;
    }
    if (s_VpStash.gbSharedActive && s_VpStash.gnActiveSharedPage == nPage) {
        return; // Idempotent: the client may repeat the request.
    }

    if (!s_VpStash.gbSharedActive) {
        VPSHARED_EnsureLoaded();

        // 1. Snapshot the personal set FIRST - it is the only copy while a
        //    shared page is active (it is NOT in the .d2s until the next save).
        uint8_t * pPersonal = nullptr;
        uint32_t nPersonal = 0;
        if (!VPSHARED_SerializePage4(pGame, pUnit, &pPersonal, &nPersonal)) {
            return; // Degrade: keep the personal page live and untouched.
        }

        // 2. Park the personal set, then materialize the requested page.
        VPSHARED_DematerializePage4(pGame, pUnit);
        if (s_VpStash.pPersonalBlock) {
            D2_FREE_POOL_AT(pGame->pMemoryPool, s_VpStash.pPersonalBlock, ".\\PLAYER\\VanillaPlusStash.cpp", 0x1fe);
        }
        s_VpStash.pPersonalBlock = pPersonal;
        s_VpStash.nPersonalSize = nPersonal;
        VPSHARED_MaterializePage4(pGame, pUnit, s_VpStash.apSharedBlock[nPage], s_VpStash.anSharedSize[nPage]);

        // 3. Goldbank borrow: park the personal bank, show the shared pool.
        uint32_t dwBank = D2Common::Stats::StatsEx::STATSEX_GetCurrentStat(pUnit, UNITSTAT_goldbank, 0);
        s_VpStash.dwPersonalGoldSnapshot = dwBank;
        int32_t nDelta = (int32_t)s_VpStash.dwSharedGold - (int32_t)dwBank;
        if (nDelta) {
            D2Game::UNIT::Party::ChangeGoldForPlayer(pUnit, UNITSTAT_goldbank, nDelta);
        }

        s_VpStash.gbSharedActive = 1;
        s_VpStash.gnActiveSharedPage = nPage;
        D2BOOT_MarkFmt("shared stash: shared page %d active (%d items, gold %d)",
                       nPage + 1, VPSHARED_PageItemCount(nPage),
                       (int)s_VpStash.dwSharedGold); // [d2boot]
        return;
    }

    // Shared page A -> shared page B.
    int nFrom = s_VpStash.gnActiveSharedPage;

    // 1. Serialize the current page-4 set into page A's block - swap it in
    //    only on success so a failed serialize can never poison the page.
    uint8_t * pBlock = nullptr;
    uint32_t nSize = 0;
    if (!VPSHARED_SerializePage4(pGame, pUnit, &pBlock, &nSize)) {
        return; // Degrade: keep the current shared page live and untouched.
    }

    // 2. Park page A, materialize page B.
    VPSHARED_DematerializePage4(pGame, pUnit);
    if (s_VpStash.apSharedBlock[nFrom]) {
        D2_FREE_POOL_AT(pGame->pMemoryPool, s_VpStash.apSharedBlock[nFrom], ".\\PLAYER\\VanillaPlusStash.cpp", 0x21d);
    }
    s_VpStash.apSharedBlock[nFrom] = pBlock;
    s_VpStash.anSharedSize[nFrom] = nSize;
    VPSHARED_MaterializePage4(pGame, pUnit, s_VpStash.apSharedBlock[nPage], s_VpStash.anSharedSize[nPage]);

    s_VpStash.gnActiveSharedPage = nPage;
    D2BOOT_MarkFmt("shared stash: switched to page %d (%d items)",
                   nPage + 1, VPSHARED_PageItemCount(nPage)); // [d2boot]
}

static void VPSHARED_ToggleToPersonal(::SGAMEDATA * pGame, D2UnitStrc * pUnit) {
    if (!s_VpStash.gbSharedActive) {
        return;
    }
    int nFrom = s_VpStash.gnActiveSharedPage;

    // 1. Serialize the active shared set AS IT STANDS NOW (session changes
    //    included) into a scratch block; swap it in only on success so a
    //    failed write can never poison the in-memory shared copy.
    uint8_t * pShared = nullptr;
    uint32_t nShared = 0;
    if (!VPSHARED_SerializePage4(pGame, pUnit, &pShared, &nShared)) {
        return; // Degrade: keep the shared page live and untouched.
    }

    // 2. Park the shared set, restore the personal set.
    VPSHARED_DematerializePage4(pGame, pUnit);
    if (s_VpStash.apSharedBlock[nFrom]) {
        D2_FREE_POOL_AT(pGame->pMemoryPool, s_VpStash.apSharedBlock[nFrom], ".\\PLAYER\\VanillaPlusStash.cpp", 0x21d);
    }
    s_VpStash.apSharedBlock[nFrom] = pShared;
    s_VpStash.anSharedSize[nFrom] = nShared;
    VPSHARED_MaterializePage4(pGame, pUnit, s_VpStash.pPersonalBlock, s_VpStash.nPersonalSize);

    // 3. Un-borrow the goldbank: absorb what the retail gold buttons moved.
    uint32_t dwBank = D2Common::Stats::StatsEx::STATSEX_GetCurrentStat(pUnit, UNITSTAT_goldbank, 0);
    s_VpStash.dwSharedGold = dwBank;
    int32_t nDelta = (int32_t)s_VpStash.dwPersonalGoldSnapshot - (int32_t)dwBank;
    if (nDelta) {
        D2Game::UNIT::Party::ChangeGoldForPlayer(pUnit, UNITSTAT_goldbank, nDelta);
    }

    s_VpStash.gbSharedActive = 0;
    VPSHARED_WriteFileLocked();
    D2BOOT_MarkFmt("shared stash: personal page restored (%d items)",
                   (int)(s_VpStash.pPersonalBlock && s_VpStash.nPersonalSize >= 4 ? (uint16_t)(s_VpStash.pPersonalBlock[2] | (s_VpStash.pPersonalBlock[3] << 8)) : 0)); // [d2boot]
}

// ---------------------------------------------------------------------------
// Entry points (see VanillaPlusStash.h)

BOOL __stdcall VPSHARED_ShouldInterceptClickButton(::SGAMEDATA * pGame, D2UnitStrc * pUnit, int16_t nButtonId) {
    if (nButtonId != (int16_t)VPSHARED_BUTTON_TOGGLE) {
        return FALSE;
    }
    if (!pUnit || !pGame) {
        return FALSE;
    }
    if (!VPSHARED_FeatureActive()) {
        return FALSE;
    }
    if (!VPSHARED_IsSinglePlayerGame(pGame)) {
        return FALSE;
    }
    // (Game-type gate here AND in OnClickButton: the flush also refuses
    // non-SP games, so a toggle can never create state the flush would
    // not park.)
    return TRUE;
}

void __stdcall VPSHARED_OnClickButton(::SGAMEDATA * pGame, D2UnitStrc * pUnit, int16_t nButtonId, uint32_t dwParam) {
    if (!pGame || !pUnit || nButtonId != (int16_t)VPSHARED_BUTTON_TOGGLE) {
        return;
    }
    if (!VPSHARED_IsSinglePlayerGame(pGame)) {
        D2BOOT_Mark("shared stash: toggle refused (not single-player)"); // [d2boot]
        return;
    }
    VPSHARED_EnsureOwner(pGame);

    // [P3.9] per-account: the state holds ONE account's shared stash. If a
    // different account asks (two accounts in one realm game, or a game
    // where the previous account left), park the old account's page — which
    // writes its .sss and restores its personal set — and re-key to the new
    // one. The next load reads the new account's file.
    char szAccount[64];
    VPSHARED_AccountOf(pUnit, szAccount, sizeof(szAccount));
    char szType[8];
    VPSHARED_CharTypeOf(pUnit, szType, sizeof(szType));
    // Re-key when EITHER the account or the character type changed: ladder,
    // non-ladder and hardcore each have their own stash, so a type change must
    // park the old type's page and load the new type's file.
    bool bReKey = false;
    if (szAccount[0] && s_VpStash.szAccount[0] &&
        strcmp(szAccount, s_VpStash.szAccount) != 0) bReKey = true;
    if (szType[0] && s_VpStash.szCharType[0] &&
        strcmp(szType, s_VpStash.szCharType) != 0) bReKey = true;
    if (bReKey) {
        if (s_VpStash.gbSharedActive) {
            D2BOOT_MarkFmt("shared stash: re-key %s/%s -> %s/%s (parking active page)",
                           s_VpStash.szAccount, s_VpStash.szCharType, szAccount, szType); // [d2boot]
            VPSHARED_ToggleToPersonal(pGame, pUnit);
        }
        s_VpStash.gbSharedLoaded = 0;  // force the new key's file read
    }
    if (szAccount[0] && !s_VpStash.szAccount[0]) {
        snprintf(s_VpStash.szAccount, sizeof(s_VpStash.szAccount), "%s", szAccount);
        D2BOOT_MarkFmt("shared stash: account %s", szAccount); // [d2boot]
    }
    if (szType[0] && !s_VpStash.szCharType[0]) {
        snprintf(s_VpStash.szCharType, sizeof(s_VpStash.szCharType), "%s", szType);
        D2BOOT_MarkFmt("shared stash: char type %s", szType); // [d2boot]
    }

    // dwParam = the ABSOLUTE desired page: 0 personal, 1..10 shared pages
    // 1..10 (ten since R82 - the param word is wide enough for the planned
    // 100 too). Anything above the page count is ignored with a mark (never
    // a halt).
    if (dwParam == 0) {
        VPSHARED_ToggleToPersonal(pGame, pUnit);
    } else if (dwParam <= (uint32_t)VPSTASH_PAGES) {
        VPSHARED_ActivatePage(pGame, pUnit, (int)dwParam - 1);
    } else {
        D2BOOT_MarkFmt("shared stash: page %d out of range - ignored", (int)dwParam); // [d2boot]
    }
}

void __stdcall VPSHARED_FlushBeforeSave(::SGAMEDATA * pGame, D2UnitStrc * pUnit) {
    // Zero-op unless state exists for this exact game AND the page is
    // active. The ini gate is deliberately NOT consulted here: once the
    // shared page is live, the personal set exists only in memory, so the
    // park must happen even if the owner flipped the key off mid-session.
    if (!pGame || !pUnit || s_VpStash.pOwnerGame != pGame || !s_VpStash.gbSharedActive) {
        return;
    }
    if (!VPSHARED_IsSinglePlayerGame(pGame)) {
        return; // Cannot happen (toggle refuses non-SP); belt and suspenders.
    }

    // [P3.9] the flush is the FIRST write of a session (the toggle may never
    // have run), so the per-type key must be resolved here — otherwise the
    // save lands in the untyped file and every type reads the same stash.
    if (!s_VpStash.szCharType[0]) {
        VPSHARED_CharTypeOf(pUnit, s_VpStash.szCharType, sizeof(s_VpStash.szCharType));
    }
    if (!s_VpStash.szAccount[0]) {
        VPSHARED_AccountOf(pUnit, s_VpStash.szAccount, sizeof(s_VpStash.szAccount));
    }
    D2BOOT_Mark("shared stash: flush before save"); // [d2boot]
    VPSHARED_ToggleToPersonal(pGame, pUnit);
}
