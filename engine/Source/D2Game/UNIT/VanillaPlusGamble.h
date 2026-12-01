// vanilla-plus gamble refresh — see VanillaPlusGamble.cpp for the full notes.
//
// Three entry points, all called from thin VP-marked sites:
//   NoteRefresh  — PlayerMsg::SCMD_0x38_NpcMenuSelect, when the params dword
//     is the refresh magic. TRUE means "handled, skip the retail dispatch".
//   TakeRefresh  — SUNITNPC::SUNITNPC_ValidateNpcInteraction, before the
//     already-interacted early-out. TRUE means "re-roll instead".
//   Refresh      — the re-roll itself, with the NPC's game data in hand.
#pragma once

struct D2UnitStrc;
struct SGAMEDATA;
struct D2GameNpcStrc;

namespace d2vp {

// The params dword that marks a gamble-menu select as a REFRESH rather than an
// open. From D2VP-QoL R241 (commit 36ae22e), `D2VP_GAMBLE_REFRESH_PARAM`.
// The menuId is deliberately NOT matched: a live capture shows 4 for one
// character and 5 for another.
constexpr uint32_t VPGAMBLE_REFRESH_PARAM = 0x5246;

BOOL VPGAMBLE_NoteRefresh(D2UnitStrc* pUnit);

BOOL VPGAMBLE_TakeRefresh(D2UnitStrc* pUnit);

void VPGAMBLE_Refresh(::SGAMEDATA* pGame, D2UnitStrc* pNpc, D2UnitStrc* pPlayer,
                      D2GameNpcStrc* nNpcGameData);

}  // namespace d2vp
