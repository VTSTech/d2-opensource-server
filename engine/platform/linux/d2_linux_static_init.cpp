// platform/linux/d2_linux_static_init.cpp — [d2linux M2 round 3 fix] the
// linux twin of support/d2_static_init.cpp: the game's own C++ static
// initializers, in the PE binary's _initterm table order (66 entries at
// 006cc618; docs/data/cpp-static-init-order.tsv).
//
// Why a twin and not the PE file itself: support/d2_static_init.cpp is a PE
// TU (windows.h, the MSVC .CRT$XCU section) and its table names every module
// — including ones the i386 slice does not link yet (D2Client, D2Game,
// Bnclient, D2Launch, D2gfx, D2Win, D2Net, D2CMP, D2Common, SCMD). This twin
// runs the table's entries whose TUs ARE in the slice, preserving the
// table's relative order, and grows rung by rung with the slice (next: the
// D2Win archive/forms rung, then globals.cpp + the D2Client boot chain).
//
// Why it matters: without the pass, Storm's global list heads are zeroed
// BSS. The lists use Blizzard's complement-offset link encoding — the empty
// state is pNext = ~(&head + 4) (StaticInit_gSFileOpenFileList), not 0 — so
// the first SFILE_AllocFileRecord took the direct-pointer branch of
// SFILE_InsertFileRecordIntoList2 with nLinkOffset 0 and wrote through
// pointer 0: the 0xC0000005 the M2 round-3 smoke met in CI at
// SFILE_InsertFileRecordIntoList2+0xf3.
//
// Ordering contract (the PE file's own header note): run AFTER the
// fault-report layer installs, so a fault inside an initializer still
// reports. The fault installer carries init_priority(150) in
// d2_linux_crash.cpp; this constructor is priority 200. Both run before any
// unprioritized constructor.
//
// PE safety: this file compiles only in the linux build (build.cmake).
//
// [d2linux M2 round 3 fix] native-build gate: every StaticInit_* this pass
// calls is DEFINED in a game TU, and the game TUs build i386-only (charter
// R1). build.cmake defines D2LINUX_HAS_GAME_SLICE exactly when they are in
// the link — the same gate d2_linux_main.cpp's MPQ probes use. In native
// builds (tools/check-build-linux.sh's no-multilib default) this TU must
// compile EMPTY: unguarded, its 18 calls dangle at link and take the whole
// native build down ("undefined reference to
// Fog::Src::LogManager::StaticInit_gLogMessageQueueCS()" et al — the CI
// round's local-repo failure). The skeleton smoke needs none of this: its
// lists stay untouched BSS and the MPQ self-tests are SKIPPED there.
#if defined(D2LINUX_HAS_GAME_SLICE)

#include "LogManager.h"
#include "SComp.h"
#include "SEVT.h"
#include "SErr.h"
#include "SFile.h"
#include "SSystem.h"
#include "Storm/WindowHandle.h"
#include "D2Hell/D2Hell.h"
// [d2linux P3.4c] the boot-chain TUs' StaticInit declarations (their module
// headers; the D2_MODULE_LIBRARIES gate is undefined in this build, so the
// per-module #error guards pass)
#include "Bnclient/Bnet.h"
#include "Bnclient/BnSend.h"
#include "Bnclient/BnDownload.h"
#include "Bnclient/Cache.h"
#include "D2Client/ClientModeInGame.h"
#include "D2Launch/CharSel.h"
#include "D2Win/Src/D2WinFont.h"
#include "D2Client/UI/Text.h"
#include "D2Client/UI/CmdTbl.h"
#include "D2Client/UI/Inv.h"
#include "D2Client/UI/npcmenu.h"
#include "D2Client/UI/ui.h"
#include "D2Client/UI/ShowItems.h"
#include "D2Client/UI/Trade.h"
#include "D2Client/UI/QuestLog.h"
#include "D2Client/UI/Chat.h"
#include "D2Client/UNIT/Monster.h"
#include "D2gfx/D2GFX.h"
#include "D2Multi/ChatDlg.h"
#include "D2Common/Drlg/Preset.h"
#include "D2Game/GAME/Server.h"
#include "D2Game/GAME/Task.h"
#include "D2Game/UNIT/SUnit.h"
#include "D2Game/Objects/Objects.h"
#include "D2CMP/SRC/CelCmp.h"

extern "C" __attribute__((constructor(200))) void D2RunCppStaticInitializers() {
    // [00]..[15] — the Fog/Storm family, table order 006ca700..006ca920.
    Fog::Src::LogManager::StaticInit_gLogMessageQueueCS();        // [00] 006ca700
    Fog::Src::LogManager::StaticInit_gLogFileCS();                // [01] 006ca720
    Fog::Src::LogManager::LOGMGR_InitMessageQueue();              // [02] 006ca740
    Storm::Source::SFile::StaticInit_gMpqArchiveList();           // [03] 006ca7b0
    Storm::Source::SFile::StaticInit_gSFileAsyncReqQueue();       // [04] 006ca7d0
    Storm::Source::SFile::StaticInit_CriticalSection_00779068();  // [05] 006ca7f0
    Storm::Source::SFile::StaticInit_gSFileOpenFileList();        // [06] 006ca810
    Storm::Source::SFile::StaticInit_gSFileAudioStreamList();     // [07] 006ca830
    Storm::Source::SFile::StaticInit_gSFileStreamRecordList();    // [08] 006ca850
    Storm::Source::SFile::StaticInit_CriticalSection_00779080();  // [09] 006ca870
    Storm::Source::SSystem::StaticInit_6ca890();                  // [10] 006ca890
    Storm::Source::SErr::StaticInit_gStormErrorCallbackList();    // [11] 006ca8a0
    Storm::Source::SComp::StaticInit_CriticalSection_00779214();  // [12] 006ca8c0
    Storm::WindowHandle::StaticInit_gWndTrackingList();           // [13] 006ca8e0
    Storm::Source::SEVT::StaticInit_gSevtBreakCmdList();          // [14] 006ca900
    Storm::Source::SEVT::StaticInit_CriticalSection_0077930c();   // [15] 006ca920
    // [d2linux P3.4c] the boot-chain TUs joined the slice — their StaticInit
    // entries run here too (the PE's _initterm runs the whole table).
    Bnclient::Bnet::StaticInit_6cae80();
    Bnclient::BnSend::StaticInit_gpBNetNewsCache();
    Bnclient::BnDownload::StaticInit_CriticalSection_00881f64();
    Bnclient::Cache::StaticInit_CriticalSection_00881894();
    D2Client::ClientModeInGame::StaticInit_gpszCmdLineCaptionStr();
    D2Client::ClientModeInGame::StaticInit_gpszDiabloIICaptionCopy();
    D2Launch::CharSel::StaticInit_pBetaRealmNames();
    D2Win::Src::D2WinFont::StaticInit_DisplayedTooltip();
    D2Win::Src::D2WinFont::StaticInit_gwFontHeightDefault();
    D2Win::Src::D2WinFont::StaticInit_gnFontTableCharWidthCache();
    D2Client::UI::Text::StaticInit_gnTextBoxExclusionX();
    D2Client::UI::CmdTbl::StaticInit_6caab0();
    D2Client::UI::CmdTbl::StaticInit_gwKeyNameBuffer();
    D2Client::UI::Inv::StaticInit_gpInvRecipeScrollImage();
    D2Client::UI::npcmenu::StaticInit_gNpcMenuConfirmDialogStrings();
    D2Client::UI::ui::StaticInit_6caa10();
    D2Client::UI::ui::StaticInit_WindowSizeX();
    D2Client::UI::ui::StaticInit_WindowSizeY();
    D2Client::UI::ui::StaticInit_gnMonsterHealthBarValue();
    D2Client::UI::ui::StaticInit_gU16ImmunityStringBuffer1();
    D2Client::UI::ui::StaticInit_gU16ImmunityStringBuffer2();
    D2Client::UI::ui::StaticInit_gnUICtrlConfigScrollPosition();
    D2Client::UI::ShowItems::StaticInit_6cade0();
    D2Client::UI::ShowItems::StaticInit_gaGroundItemLabels();
    D2Client::UI::Trade::StaticInit_gwszTradePartnerName();
    D2Client::UI::QuestLog::StaticInit_gQuestLog();
    D2Client::UI::QuestLog::StaticInit_gaQuestLogPanelRects();
    D2Client::UI::Chat::StaticInit_gwszChatInputText();
    D2Client::UI::Chat::StaticInit_gaChatHistoryBuffer();
    D2Client::UI::Chat::StaticInit_gwcImeCompositionBuffer();
    D2Client::UI::Chat::StaticInit_gwcIMECompositionString();
    D2Client::UNIT::Monster::StaticInit_gnMonsterUniqueNameBuffer();
    D2gfx::D2GFX::StaticInit_gpszWindowTitle();
    D2gfx::D2GFX::StaticInit_szWindowClassName();
    D2gfx::D2GFX::StaticInit_gpszWindowClassName();
    D2Multi::ChatDlg::StaticInit_6ca960();
    D2Multi::ChatDlg::StaticInit_gbChatLobbyInitialize();
    D2Common::Drlg::Preset::StaticInit_CriticalSection_0096d610();
    D2Game::GAME::Server::StaticInit_Frames_TimeBetweenFrames();
    D2Game::GAME::Task::StaticInit_CriticalSection_0088caa8();
    D2Game::GAME::Task::StaticInit_aTaskQueueCriticalSections();
    D2Game::UNIT::SUnit::StaticInit_gnSeedCounter();
    D2Game::Objects::StaticInit_gaObjectSpawnOffsetTables();
    D2CMP::SRC::CelCmp::StaticInit_gCelCmpCacheHandler();


    // [16]..[49] — D2Launch / D2Client / D2gfx / D2Win entries: their TUs
    // join the slice at later rungs; the twin grows with the slice.

    // [50] 006cae5f — the D2Hell fault-handler list (the 12-byte head at
    // 0072fa14, server v892 naming); D2Hell.cpp is in the slice.
    D2Hell::StaticInit_gFaultHandlerList();

    // [51]..[64] — Bnclient / D2Net / D2Game / D2CMP / D2Common / SCMD
    // entries: later rungs.

    // [65] 006ca6f0 — the main-thread id cache (SSystem).
    Storm::Source::SSystem::SetCurrentThreadId();
}

#endif  // D2LINUX_HAS_GAME_SLICE
