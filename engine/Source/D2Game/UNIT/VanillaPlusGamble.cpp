// vanilla-plus gamble refresh: re-roll a gambling NPC's stock on demand.
//
// Fork-owned TU (picked up by CMake's GLOB_RECURSE). Do not move this code
// into upstream files; upstream files only ever call the three entry points
// declared in VanillaPlusGamble.h from thin VP-marked sites
// (PlayerMsg::SCMD_0x38_NpcMenuSelect and
// SUNITNPC::SUNITNPC_ValidateNpcInteraction).
//
// ---------------------------------------------------------------------------
// The wire contract (D2VP-QoL R241, commit 36ae22e). The client's gamble
// window gains a THIRD BUTTON in the blank slot 2, drawn from frame 0x12 with
// nActionType 1. Clicking it sends the EXISTING C->S 0x38 NPC Menu Select
// (13 bytes: [op:1][npcGUID:u32][menuId:u32][params:4B]) with the magic params
// dword D2VP_GAMBLE_REFRESH_PARAM = 0x5246. No new packet, no new opcode: an
// older server sees a gamble-menu select carrying a params value it does not
// know and simply re-rolls as it always would.
//
// The menuId is NOT part of the contract — a live capture shows 4 for one
// character and 5 for another, so only the params dword is matched.
//
// Why two hooks. The 0x38 handler has the player and the NPC guid but NOT the
// NPC's game data (GetGameNpcByUnit fails there — the retail menu path resolves
// it later, inside SUNITNPC_UseMenu). SUNITNPC_ValidateNpcInteraction is the
// first place that already holds `D2GameNpcStrc*`, so the request is noted on
// the 0x38 and taken there:
//   1. SCMD_0x38_NpcMenuSelect sees params 0x5246 -> VPGAMBLE_NoteRefresh.
//   2. SUNITNPC_ValidateNpcInteraction, which the retail menu dispatch reaches
//      immediately after, calls VPGAMBLE_TakeRefresh; if set, the screen is
//      torn down and rolled again instead of being kept.
//
// The teardown is the engine's own SUNITPROXY_RemovePlayerProxyInventory, which
// frees the items and the inventory from the game's memory pool — the same path
// player death and game teardown use — so a re-roll leaks nothing. The window
// stays open: only the item stream is re-sent.
//
// Scope guard: [features] gamble_refresh=1 in d2vp.ini. Missing/garbage = 0 =
// inert, and nothing is noted or taken. The vendor class check stays with the
// engine (SUNITNPC_ProcessGamble's 0x101/0x9a/0xb2/0x1ff/0xfd) — this only
// re-rolls a screen that already exists, never who may gamble.
// ---------------------------------------------------------------------------

#include "Source/D2Game/UNIT/VanillaPlusGamble.h"

#include "Source/D2Client/D2ClientStrc.h"
#include "Source/D2Client/GAME/Game/SGAMEDATA.h"
#include "Source/D2Client/UI/VanillaPlusCore.h" // ALTTOGGLE_BuildIniPath (shared ini path helper)
#include "Source/D2Common/D2UnitStrc.h"
#include "Source/D2Game/UNIT/SUNITNPC.h"
#include "Source/D2Game/UNIT/SUnit.h"
#include "Source/D2Game/UNIT/sunitproxy.h"
#include "Source/D2Common/INVENTORY/Inventory.h"
#include "Source/D2Game/ITEMS/ItemMode.h"
#include "Source/D2Common/ITEMS/Items.h"
#include "Source/D2Game/GAME/SCmd.h"
#include "Redivivus/d2_boot.h"

namespace d2vp {

// [vanilla-plus gamble-refresh] ini gate. Same file, same 2 s hot-read cadence
// as the other server-side feature gates (the SP server runs in the same
// process, so the exe dir is identical). Missing/garbage = 0 = inert.
static int s_nVpGambleGateCache = 0;
static DWORD s_dwVpGambleGateTick = 0;

static BOOL VPGAMBLE_FeatureActive() {
    DWORD dwNow = GetTickCount();
    if (!s_dwVpGambleGateTick || dwNow - s_dwVpGambleGateTick >= 2000) {
        char szIniPath[260];
        s_dwVpGambleGateTick = dwNow;
        if (ALTTOGGLE_BuildIniPath(szIniPath)) {
            // Missing file/section/key or a non-numeric value = 0 = inert.
            s_nVpGambleGateCache = GetPrivateProfileIntA("features", "gamble_refresh", 0, szIniPath) ? 1 : 0;
        } else {
            s_nVpGambleGateCache = 0;
        }
    }
    return s_nVpGambleGateCache;
}

// Players who asked for a refresh and have not been served yet, keyed by unit
// GUID. Tiny and bounded: a click that never reaches ValidateNpcInteraction
// (the player walked away) is simply overwritten by the next one.
constexpr size_t kMaxPending = 8;
struct PendingRefresh {
    uint32_t nPlayerGUID;
    uint32_t nSeq;
};
static PendingRefresh g_pending[kMaxPending];
static size_t g_nPending = 0;
static uint32_t g_nSeq = 0;

// Called from SCMD_0x38_NpcMenuSelect. TRUE when the request was the refresh
// (the caller must not run the retail menu dispatch for it).
BOOL VPGAMBLE_NoteRefresh(D2UnitStrc* pUnit) {
    if (!VPGAMBLE_FeatureActive()) return FALSE;
    if (!pUnit) return FALSE;
    uint32_t guid = pUnit->nUnitGUID;
    for (size_t i = 0; i < g_nPending; ++i) {
        if (g_pending[i].nPlayerGUID == guid) {
            g_pending[i].nSeq = ++g_nSeq;
            return TRUE;
        }
    }
    if (g_nPending < kMaxPending) {
        g_pending[g_nPending].nPlayerGUID = guid;
        g_pending[g_nPending].nSeq = ++g_nSeq;
        ++g_nPending;
    }
    return TRUE;
}

// Called from SUNITNPC_ValidateNpcInteraction. TRUE when this player has a
// refresh waiting; clears it either way.
BOOL VPGAMBLE_TakeRefresh(D2UnitStrc* pUnit) {
    if (!pUnit || !g_nPending) return FALSE;
    uint32_t guid = pUnit->nUnitGUID;
    for (size_t i = 0; i < g_nPending; ++i) {
        if (g_pending[i].nPlayerGUID == guid) {
            g_pending[i] = g_pending[--g_nPending];
            return TRUE;
        }
    }
    return FALSE;
}

// Called with the NPC's game data already resolved. Tears the old screen down
// and rolls a fresh one.
void VPGAMBLE_Refresh(::SGAMEDATA* pGame, D2UnitStrc* pNpc, D2UnitStrc* pPlayer,
                      D2GameNpcStrc* nNpcGameData) {
    // Take the OLD items off the client first. The proxy free below only
    // releases the server-side units — it sends nothing — so without this the
    // window keeps showing the previous stock and the new roll is ADDED to it.
    // ITEM_RemoveItemFromCurrentLocation is the engine's own removal and pushes
    // the 0x9D remove packets as it goes.
    // Walk the NPC's own proxy list rather than calling
    // SUNITPROXY_GetPlayerProxyInventory: that helper resolves the NPC from the
    // PLAYER's class id (a decomp quirk) and so returns null here. The list is
    // right there in the game data the validate stage handed us.
    // Re-roll INTO the existing container. The client's open window holds that
    // inventory, so reusing it keeps the removes and puts consistent; a fresh
    // allocation leaves the window on the old one and the stock is appended.
    //
    // This mirrors D2VP-QoL R241's SUNITNPC_GambleRefresh exactly: the items
    // are QUEUED through the inventory's update list and flushed with
    // SUNITPROXY_SendProxyItemsToClient, not sent as raw 0x9D. The update-list
    // path is what the client's gamble panel listens on — a direct 0x9D is
    // parsed but does not touch the open window.
    D2NpcProxyInventoryStrc* pReuse = nullptr;
    for (D2NpcProxyInventoryStrc* pEntry = nNpcGameData->pProxyInventories;
         pEntry; pEntry = pEntry->pNext) {
        if (pEntry->nPlayerGUID != (int)pPlayer->nUnitGUID) continue;
        pReuse = pEntry;
        break;
    }
    D2ClientStrc* pClient = D2Game::UNIT::SUnit::SUNIT_GetClient(
        pPlayer, "UNIT/VanillaPlusGamble.cpp", 0x1);
    int nOldItems = 0;
    if (pReuse && pReuse->pInventory && pClient) {
        D2UnitStrc* pItem = D2Common::INVENTORY::Inventory::INVENTORY_GetFirstItem(pReuse->pInventory);
        while (pItem) {
            D2UnitStrc* pCarried = D2Common::INVENTORY::Inventory::GetCarriedItem(pItem);
            D2UnitStrc* pNext = D2Common::INVENTORY::Inventory::INVENTORY_GetNextItem(pItem);
            if (pCarried) {
                // UNITFLAGEX_ITEMINIT is Pre0x9DAnd0x9CPacket's '9' (remove from
                // shop); ITEMCMD_DELETE is what SUNITNPC_RefreshNpcItem uses to
                // retire a gamble item.
                pCarried->eUnitFlagsEx |= UNITFLAGEX_ITEMINIT;
                D2Common::INVENTORY::Inventory::UpsertToUpdateList(pReuse->pInventory, pCarried);
                D2Common::ITEMS::Items::ITEM_EditItemData_eD2ItemCmd(pCarried, ITEMCMD_DELETE, 1);
            }
            ++nOldItems;
            pItem = pNext;
        }
        // Flush the removals. NOTE (from the R241 source): the parameter names
        // in sunitproxy.h are shifted by one — the retail caller passes
        // (pGame, pNpc, pPlayer, pClient), and SendUpdatedItemsToClient compares
        // the interacted NPC against its pUnit argument, so passing the player
        // there makes every packet bail out silently.
        D2Game::UNIT::sunitproxy::SUNITPROXY_SendProxyItemsToClient(pGame, pNpc, pPlayer, pClient);
        D2Game::UNIT::sunitproxy::SUNITPROXY_RemovePlayerProxyInventory(pGame, pNpc, pPlayer);
        pReuse = nullptr;
    }
    D2BOOT_MarkFmt("gamble: refresh npc=0x%04x player=%u old=%d",
                   (unsigned)pNpc->nClassId, (unsigned)pPlayer->nUnitGUID, nOldItems); // [d2boot]

    // Re-roll. ValidateNpcInteraction finds the player no longer on the proxy
    // list (just freed) and generates a fresh screen.
    D2Game::UNIT::SUNITNPC::SUNITNPC_ValidateNpcInteraction(pGame, pNpc, pPlayer, nNpcGameData);

    // GAMBLE_GenerateGambleInventory places with bSendUpdate = 0, so the new
    // items are only queued as ordinary unit updates — enough when the panel is
    // opened, not when re-rolling under an open one. Queue them the way the
    // removals were queued (UNITFLAGEX_ISVENDORITEM is the '8' add-to-shop
    // trigger), then flush and drain so a later sweep cannot re-send them.
    D2InventoryStrc* pNewInv = nullptr;
    for (D2NpcProxyInventoryStrc* pEntry = nNpcGameData->pProxyInventories;
         pEntry; pEntry = pEntry->pNext) {
        if (pEntry->nPlayerGUID != (int)pPlayer->nUnitGUID) continue;
        pNewInv = pEntry->pInventory;
        break;
    }
    if (pNewInv && pClient) {
        D2UnitStrc* pNewItem = D2Common::INVENTORY::Inventory::INVENTORY_GetFirstItem(pNewInv);
        while (pNewItem) {
            D2UnitStrc* pCarried = D2Common::INVENTORY::Inventory::GetCarriedItem(pNewItem);
            D2UnitStrc* pNext = D2Common::INVENTORY::Inventory::INVENTORY_GetNextItem(pNewItem);
            if (pCarried) {
                pCarried->eUnitFlagsEx |= UNITFLAGEX_ISVENDORITEM;
                D2Common::INVENTORY::Inventory::UpsertToUpdateList(pNewInv, pCarried);
            }
            pNewItem = pNext;
        }
        D2Game::UNIT::sunitproxy::SUNITPROXY_SendProxyItemsToClient(pGame, pNpc, pPlayer, pClient);
        D2Common::INVENTORY::Inventory::FreeUpdatesFromInventory(pNewInv);
    }
}

}  // namespace d2vp