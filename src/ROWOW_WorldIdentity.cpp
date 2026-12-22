//  Author: Nathan Handley (nathanhandley@protonmail.com)
//  Copyright (c) 2026 Nathan Handley
//
//  This program is free software; you can redistribute it and/or modify it
//  under the terms of the GNU Affero General Public License as published by the
//  Free Software Foundation; either version 3 of the License, or (at your
//  option) any later version.
//
//  This program is distributed in the hope that it will be useful, but WITHOUT
//  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
//  FITNESS FOR A PARTICULAR PURPOSE.See the GNU Affero General Public License for
//  more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <http://www.gnu.org/licenses/>.


#include "Chat.h"
#include "CommandScript.h"
#include "Corpse.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "Map.h"
#include "MapWorlds.h"
#include "MWAbilityLink.h"
#include "MWClasses.h"
#include "MWIdentityLook.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "WhoListCacheMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "ROWOW.h"

#include <algorithm>
#include <vector>

using namespace std;

// Identity per world (Nathan 2026-11-09).  A character has three forms it can show, its identities: Warcraft (its own body), EverQuest (its EverQuest
// look: GetEverQuestIdentityLookSpellID) and Ragnarok (its Ragnarok Online character's job sprite, head and headgear).  Which one shows is picked for
// each world: Azeroth (every map that is neither of the others), Norrath (mod-everquest's maps) and Midgard (the RO maps), each starting as the world's
// own.  The choices are the character's (mod_rowow_world_identity; no row is the world's own) and are set by ".identity <world> <identity>", which
// the unit frame's menu and Options > Interface > Display send.
//
// Only the body shown changes: in Midgard the character is in the RO form whatever it looks like (RO stats, skills and bars), and out of it the
// Ragnarok identity is a look alone.  What may be shown where is told by GetWorldIdentityLock (the Midgard achievements gate nothing since 18.24c,
// D622, D747).
//
// A look is kept on the character as a client hidden aura (the core's Aura::SetClientHidden): no buff icon for anyone, nothing to click off, and
// never saved.  RefreshWorldIdentityLook puts on what is wanted and takes off what it put on before, on every arrival and change, and once a second
// for whatever took an aura off meanwhile (a death, a resurrection, a profile swap, a dispel).  A look put on by hand (a guise spell, an RO illusion out
// of the form) is a visible aura, which this leaves alone: it shows over the identity while it lasts, as before.
//
// A character arrives wearing its look (Nathan 2026-11-10): at a login (the look isn't saved, so the character loads in its own body) and on every
// change of map, the look for the world arrived in is made right before the character is put on the map, so what its own client and every other
// are first sent is the character as it will stay (ROWOW_IdentityPlayerScript::OnPlayerSendInitialPacketsBeforeAddToMap).  A look that is already
// right is never taken off and put on again: every refresh only changes what differs.
//
// In a battleground or an arena every character shows its Warcraft identity, whatever it picked (the pick is kept and shows again on leaving), and no
// identity can be changed in combat (GetWorldIdentityChangeLock)
//
// City of Heroes (Nathan 2026-11-16, play test item 8; COHWOW): with mod-cityofheroes there is a fourth world, Primal Earth (City of Heroes' maps,
// the core's map world 2), and a fourth identity, City of Heroes: the character's hero in its costume.  As Midgard and the RO form, Primal Earth
// always has the character in the CoH form (its powers, endurance, the City of Heroes spell book and windows).  Out of it the City of Heroes
// identity is a look alone (the hero's body and costume, no powers), once the character has made its hero.  mod-cityofheroes shows that look as
// the character's native display rather than an aura (no spell is needed for it), so it never shows up among the transforms below
// (ROWOW_WorldIdentityCityOfHeroes.cpp).  Without mod-cityofheroes the client is told only the first three worlds and identities, as before
//
// The identity override (MW-DEV chunk 18.32; research 18 R4.6, D747, D748).  Any identity the character has may show in any world: the City of
// Heroes identity in Midgard too (lock M is retired), and any identity in Primal Earth.  There the CoH form's body stays the hero (its native
// display) and an RO sprite or the EverQuest guise shows over it as a transform, so a viewer that can't show the transform sees the hero; only the
// Warcraft identity needs the race body, which mod-cityofheroes makes on mod-rowow's call (SetCityOfHeroesFormBody, the CoH half of 18.32).
// Until mod-cityofheroes has that call, lock O keeps Warcraft from Primal Earth.  Locks C, E, H, B and F stay.  Only the look changes: the form,
// the class rule, stats and abilities never do.
// Each character also has a mode (mod_rowow_world_identity_mode; no row is Always): Always, or only out of combat.  In combat, only out of combat
// shows the world's own identity (ComputeShownWorldIdentity), held a moment after the fight (ROWOW_WORLD_IDENTITY_FIGHT_WINDOW_IN_MS), then the
// pick again.  This flip is no pick change: the pick is never touched, lock F doesn't stop it, and the client is still told the picks.  Combat is
// Warcraft's, or an RO fight in the RO form (IsInWorldIdentityCombat), which lock F uses for every character.  What shows now is published by
// GetShownWorldIdentity, a no-create read for any reader on the player's map (18.32b, 66g, 29-L4)
//
// Hide other worlds' identities (MW-DEV4 chunk 18.32b; research 18 R4.6, D749-D752, D37): a viewer's own setting (mod_rowow_world_identity_hide;
// no row is off; .identity hideothers, ROWOWIDENT's sixth field).  With it on, another player showing an identity from outside the map's world is
// drawn for that viewer alone in the world's own look (GetHiddenIdentityLook; the patch is ROWOW_ContentUnitScript's, per viewer, in the values
// update): a hero in Azeroth or Norrath as its plain race body, no gear for now (ROWOW_HIDE_OTHERS_RACE_BODY_SHOWS_GEAR); an EverQuest look over
// a hero in Primal Earth as the hero.  Midgard is left out (PLAN-1832b Q2).  The subject's own client and everyone else see it as before

namespace
{
    char const* const WorldNames[ROWOW_WORLD_COUNT] = { "Azeroth", "Norrath", "Midgard", "Primal Earth" };
    char const* const WorldIdentityNames[ROWOW_WORLD_IDENTITY_COUNT] = { "Warcraft", "EverQuest", "Ragnarok", "City of Heroes" };
    // MW-DEV chunk 18.32 fix batch (1832-REVIEW N2): the state's CustomData key, made once (DataMap takes a std::string; this one is longer than the
    // short-string buffer, so a literal allocated at every lookup)
    std::string const WorldIdentityStateKey = "ROWOWWorldIdentity";

    bool IsNameMatch(std::string const& text, char const* name)
    {
        // The whole name or its start, any case ("mid", "RAGNAROK")
        if (text.empty() == true || text.size() > strlen(name))
            return false;
        for (size_t i = 0; i < text.size(); i++)
            if (std::tolower(static_cast<unsigned char>(text[i])) != std::tolower(static_cast<unsigned char>(name[i])))
                return false;
        return true;
    }
}

uint8 ROWOWMod::GetWorldOwnIdentity(uint8 world) const
{
    // The world's own identity: what a character shows there until it picks another, and (MW-DEV chunk 18.32, D748) what it shows in combat in
    // mode 1.  Stateless (was the file's GetWorldDefaultIdentity; a member since 18.32 for 18.32b's viewers)
    switch (world)
    {
        case ROWOW_WORLD_NORRATH: return ROWOW_WORLD_IDENTITY_EVERQUEST;
        case ROWOW_WORLD_MIDGARD: return ROWOW_WORLD_IDENTITY_RAGNAROK;
        case ROWOW_WORLD_PRIMAL_EARTH: return ROWOW_WORLD_IDENTITY_CITY_OF_HEROES;
        default: return ROWOW_WORLD_IDENTITY_WARCRAFT;
    }
}

uint8 ROWOWMod::GetWorldOfMap(uint32 mapID) const
{
    // The core's map worlds say which game a map is (each module registers its own: SHARED.md section 8).  A map of a world with no identities
    // (Meridian 59's, ...) is in none of the three: no identity look is put on there, so that game's own display stands
    switch (MapWorlds::GetWorldOfMap(mapID))
    {
        case MAP_WORLD_AZEROTH: return ROWOW_WORLD_AZEROTH;
        case ROWOW_MAP_WORLD: return ROWOW_WORLD_MIDGARD;
        case ROWOW_COH_MAP_WORLD: return HasCityOfHeroes() == true ? ROWOW_WORLD_PRIMAL_EARTH : ROWOW_WORLD_NONE;
        case ROWOW_NORRATH_MAP_WORLD: return IsNorrathMap(mapID) == true ? ROWOW_WORLD_NORRATH : ROWOW_WORLD_AZEROTH;
        default: return ROWOW_WORLD_NONE;
    }
}

ROWOWWorldIdentityState* ROWOWMod::GetWorldIdentityState(Player* player)
{
    // Its own data on the player, not the RO identity's: that one is the identity in use's, and is made anew when the identity in use changes (MW-DEV
    // chunk R3: the active Ragnarok class's link, or the empty identity)
    ROWOWWorldIdentityState* state = player->CustomData.GetDefault<ROWOWWorldIdentityState>(WorldIdentityStateKey);
    if (state->IsLoaded == true)
        return state;
    state->IsLoaded = true;
    for (uint8 world = 0; world < ROWOW_WORLD_COUNT; world++)
        state->Chosen[world] = GetWorldOwnIdentity(world);
    if (QueryResult result = CharacterDatabase.Query("SELECT `world`, `identity` FROM `mod_rowow_world_identity` WHERE `guid` = {}", player->GetGUID().GetCounter()))
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 world = fields[0].Get<uint8>();
            uint8 worldIdentity = fields[1].Get<uint8>();
            if (world < ROWOW_WORLD_COUNT && worldIdentity < ROWOW_WORLD_IDENTITY_COUNT)
                state->Chosen[world] = worldIdentity;
        } while (result->NextRow());
    }
    // MW-DEV chunk 18.32 (D748): the override's mode, the character's own like the picks (keyed by its GUID, never by the RO identity in use, so
    // R3's swap to another identity or to the empty one keeps it).  Its own query after the picks' (1832-DESIGN-CHECK S5).  A value no mode has is
    // an error line, and Always.  Fix batch (1832-REVIEW M1): a query naming a missing table aborts the server (ER_NO_SUCH_TABLE), so with no mode
    // table (its SQL file not applied) the query is skipped and the mode is Always; the start logged one error line for it
    if (IsWorldIdentityModeTableReady() == true)
    {
        if (QueryResult result = CharacterDatabase.Query("SELECT `mode` FROM `mod_rowow_world_identity_mode` WHERE `guid` = {}", player->GetGUID().GetCounter()))
        {
            uint8 mode = result->Fetch()[0].Get<uint8>();
            if (mode < ROWOW_WORLD_IDENTITY_MODE_COUNT)
                state->Mode = mode;
            else
                LOG_ERROR("module.ROWOW", "ROWOWMod::GetWorldIdentityState: character {} has identity mode {}, which isn't a mode (mod_rowow_world_identity_mode), so it is Always",
                    player->GetGUID().GetCounter(), uint32(mode));
        }
    }
    // MW-DEV4 chunk 18.32b (D749): the viewer setting, the character's own as the mode (keyed by its GUID), its own query after the mode's.  With no
    // table (its SQL file not applied) it is off and never queried (a missing table aborts the server); the start logged one error line for it
    if (IsWorldIdentityHideTableReady() == true)
        if (QueryResult result = CharacterDatabase.Query("SELECT `hide` FROM `mod_rowow_world_identity_hide` WHERE `guid` = {}", player->GetGUID().GetCounter()))
            state->HideOthers = result->Fetch()[0].Get<uint8>() != 0;
    return state;
}

char ROWOWMod::GetWorldIdentityLock(Player* player, uint8 world, uint8 worldIdentity)
{
    // Why the identity can't be shown in the world now, ROWOW_WORLD_IDENTITY_LOCK_NONE when it can:
    // - the EverQuest identity needs an EverQuest look (none on a server without mod-everquest, or for a race it has no look for)
    // - the Ragnarok identity is shown only in Midgard (MW-DEV chunk G3, Nathan's descope 2026-12-15: lock R out of it; it was lock C, a made
    //   character, before).  In Midgard it is never locked: arriving there with no character makes one, as it always did
    // - any other identity is free in Midgard (18.24c, D747: Midgard Pathfinder and Wayfarer no longer gate either; their letters P and W are retired)
    // - the City of Heroes identity needs a hero, in any world but Primal Earth, where the CoH form always shows it
    // Warcraft and EverQuest are free in Azeroth and Norrath.
    // MW-DEV chunk 18.32 (research 18 R4.6, D747): any identity the character has may show in any world.  The City of Heroes identity shows in Midgard
    // too (lock M is retired: the RO form never writes the native display, so the hero's look out of the CoH form stands under it), and any identity
    // in Primal Earth: an RO sprite or the EverQuest guise is a transform, which shows over the CoH form's hero.  The Warcraft identity there needs
    // the CoH form's body to be the race's, which only mod-cityofheroes can make (its form body call, the CoH half of 18.32): until it has it, lock O
    // keeps Warcraft from Primal Earth.  Each world's own identity in its own world is never locked: Ragnarok in Midgard and City of Heroes in Primal
    // Earth are the forms' own looks (mode 1's flip falls back on them)
    if ((world == ROWOW_WORLD_MIDGARD && worldIdentity == ROWOW_WORLD_IDENTITY_RAGNAROK)
        || (world == ROWOW_WORLD_PRIMAL_EARTH && worldIdentity == ROWOW_WORLD_IDENTITY_CITY_OF_HEROES))
        return ROWOW_WORLD_IDENTITY_LOCK_NONE;
    if (world == ROWOW_WORLD_PRIMAL_EARTH && worldIdentity == ROWOW_WORLD_IDENTITY_WARCRAFT && HasCityOfHeroesFormBodyCall() == false)
        return ROWOW_WORLD_IDENTITY_LOCK_PRIMAL_EARTH;
    if (worldIdentity == ROWOW_WORLD_IDENTITY_CITY_OF_HEROES)
    {
        if (HasCityOfHeroesHero(player) == false)
            return ROWOW_WORLD_IDENTITY_LOCK_NO_COH_HERO;
        return ROWOW_WORLD_IDENTITY_LOCK_NONE;
    }
    if (worldIdentity == ROWOW_WORLD_IDENTITY_EVERQUEST && GetEverQuestIdentityLookSpellID(player) == 0)
        return ROWOW_WORLD_IDENTITY_LOCK_NO_EVERQUEST;
    if (worldIdentity == ROWOW_WORLD_IDENTITY_RAGNAROK)
    {
        if (world == ROWOW_WORLD_MIDGARD)
            return ROWOW_WORLD_IDENTITY_LOCK_NONE;
        // MW-DEV chunk G3 (Nathan's descope, 2026-12-15): the Ragnarok look stays in Midgard, made or not ('C' is no longer given out of it)
        return ROWOW_WORLD_IDENTITY_LOCK_MIDGARD_ONLY;
    }
    return ROWOW_WORLD_IDENTITY_LOCK_NONE;
}

bool ROWOWMod::IsWorldIdentityHeldBack(Player const* player) const
{
    // Battlegrounds and arenas: the character's own body, which the other side knows how to read
    Map const* map = player != nullptr ? player->FindMap() : nullptr;
    return map != nullptr && map->IsBattlegroundOrArena() == true;
}

char ROWOWMod::GetWorldIdentityChangeLock(Player* player, uint8 world, uint8 worldIdentity)
{
    return GetWorldIdentityChangeLock(player, world, worldIdentity, IsInWorldIdentityCombat(player));
}

char ROWOWMod::GetWorldIdentityChangeLock(Player* player, uint8 world, uint8 worldIdentity, bool isInCombat)
{
    // Why the identity can't be picked for the world now: what the client shows beside it, and what .identity refuses with.  No change in combat, none
    // for the world of a battleground or arena while in it, and otherwise what keeps it from being shown at all.
    // MW-DEV chunk 18.32 (1832-PLAN Q1, 1832-DESIGN-CHECK M1): combat is IsInWorldIdentityCombat, so an RO fight counts too (it never puts the
    // character in Warcraft's combat).  This is for every character in the RO form, whatever its mode: for the window after an RO hit, or while it
    // attacks a living victim, every letter is F and a pick is refused.  isInCombat: asked once by the caller (SendWorldIdentityToClient's sixteen)
    if (isInCombat == true)
        return ROWOW_WORLD_IDENTITY_LOCK_COMBAT;
    if (IsWorldIdentityHeldBack(player) == true && world == GetWorldOfMap(player->GetMapId()))
        return ROWOW_WORLD_IDENTITY_LOCK_BATTLEGROUND;
    return GetWorldIdentityLock(player, world, worldIdentity);
}

char const* ROWOWMod::GetWorldIdentityLockText(char lock) const
{
    switch (lock)
    {
        case ROWOW_WORLD_IDENTITY_LOCK_COMBAT: return "You can't change your identity while you are in combat.";
        case ROWOW_WORLD_IDENTITY_LOCK_BATTLEGROUND: return "Your Warcraft identity is shown in battlegrounds and arenas. Your choice is kept and shows again when you leave.";
        case ROWOW_WORLD_IDENTITY_LOCK_NO_RO_CHARACTER: return "You have no Ragnarok Online character yet. Make one on the Ragnarok page of the character window.";
        case ROWOW_WORLD_IDENTITY_LOCK_NO_EVERQUEST: return "Your character has no EverQuest identity.";
        case ROWOW_WORLD_IDENTITY_LOCK_NO_COH_HERO: return "You have no City of Heroes hero yet. Make one on your first trip to Primal Earth (the Primal Earth spell).";
        case ROWOW_WORLD_IDENTITY_LOCK_PRIMAL_EARTH: return "Your Warcraft identity can't be shown in Primal Earth yet."; // MW-DEV chunk 18.32: Warcraft only (D747)
        case ROWOW_WORLD_IDENTITY_LOCK_MIDGARD_ONLY: return "Your Ragnarok Online identity is shown only in Midgard."; // MW-DEV chunk G3
        default: return "";
    }
}

uint8 ROWOWMod::GetWorldIdentity(Player* player, uint8 world)
{
    // The one picked while it may be shown, else the world's own, else Warcraft (a pick stays kept while it's locked, and shows again once it isn't).
    // MW-DEV chunk 18.32 (1832-PLAN Q2): this is the pick as the client is told it (ROWOWIDENT's shown digits), never the combat flip: the look
    // shown now is ComputeShownWorldIdentity's
    if (world >= ROWOW_WORLD_COUNT)
        return ROWOW_WORLD_IDENTITY_WARCRAFT;
    if (IsWorldIdentityHeldBack(player) == true && world == GetWorldOfMap(player->GetMapId()))
        return ROWOW_WORLD_IDENTITY_WARCRAFT; // In a battleground or arena, whatever was picked (which is kept)
    uint8 chosen = GetWorldIdentityState(player)->Chosen[world];
    if (GetWorldIdentityLock(player, world, chosen) == ROWOW_WORLD_IDENTITY_LOCK_NONE)
        return chosen;
    uint8 defaultIdentity = GetWorldOwnIdentity(world);
    if (GetWorldIdentityLock(player, world, defaultIdentity) == ROWOW_WORLD_IDENTITY_LOCK_NONE)
        return defaultIdentity;
    return ROWOW_WORLD_IDENTITY_WARCRAFT;
}

bool ROWOWMod::SetWorldIdentity(Player* player, uint8 world, uint8 worldIdentity, std::string& errorOut)
{
    uint8 worldCount = HasCityOfHeroes() == true ? ROWOW_WORLD_COUNT : ROWOW_WORLD_COUNT_WITHOUT_COH;
    uint8 worldIdentityCount = HasCityOfHeroes() == true ? ROWOW_WORLD_IDENTITY_COUNT : ROWOW_WORLD_IDENTITY_COUNT_WITHOUT_COH;
    if (IsEnabled == false || world >= worldCount || worldIdentity >= worldIdentityCount)
    {
        // (MW-DEV chunk 18.32: the mode's form too)
        errorOut = HasCityOfHeroes() == true ? "Use .identity <azeroth/norrath/midgard/primal> <warcraft/everquest/ragnarok/city>, or .identity mode <always/combat>." :
            "Use .identity <azeroth/norrath/midgard> <warcraft/everquest/ragnarok>, or .identity mode <always/combat>.";
        return false;
    }
    char lock = GetWorldIdentityChangeLock(player, world, worldIdentity);
    if (lock != ROWOW_WORLD_IDENTITY_LOCK_NONE)
    {
        errorOut = GetWorldIdentityLockText(lock);
        return false;
    }
    ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
    if (state->Chosen[world] != worldIdentity)
    {
        // Written at once, on its own: it is the character's whatever its next save does
        state->Chosen[world] = worldIdentity;
        if (worldIdentity == GetWorldOwnIdentity(world))
            CharacterDatabase.Execute("DELETE FROM `mod_rowow_world_identity` WHERE `guid` = {} AND `world` = {}", player->GetGUID().GetCounter(), world);
        else
            CharacterDatabase.Execute("REPLACE INTO `mod_rowow_world_identity` (`guid`, `world`, `identity`) VALUES ({}, {}, {})", player->GetGUID().GetCounter(), world, worldIdentity);
    }
    RefreshWorldIdentityLook(player);
    SendWorldIdentityToClient(player, true);
    return true;
}

uint8 ROWOWMod::GetWorldIdentityMode(Player* player)
{
    return GetWorldIdentityState(player)->Mode;
}

char const* ROWOWMod::GetWorldIdentityModeText(uint8 mode) const
{
    // MW-DEV chunk 18.32: what ".identity mode" tells (the console and a client without the mode's control read it)
    return mode == ROWOW_WORLD_IDENTITY_MODE_OUT_OF_COMBAT ? "Your picked identities show only out of combat. In combat each world shows its own identity." :
        "Your picked identities show in combat too.";
}

bool ROWOWMod::SetWorldIdentityMode(Player* player, uint8 mode, std::string& errorOut)
{
    // MW-DEV chunk 18.32 (D748, 1832-PLAN W10, Q3): ".identity mode always|combat".  Refused in combat as a pick is (lock F's text): it would change the
    // look in combat.  Written at once and on its own, as a pick is: mode 1 a row, Always no row
    if (IsEnabled == false || mode >= ROWOW_WORLD_IDENTITY_MODE_COUNT)
    {
        errorOut = "Use .identity mode <always/combat>.";
        return false;
    }
    // MW-DEV chunk 18.32 fix batch (1832-REVIEW M1): no mode table, no write (a query naming a missing table aborts the server)
    if (IsWorldIdentityModeTableReady() == false)
    {
        errorOut = "The identity mode can't be changed on this realm yet.";
        return false;
    }
    if (IsInWorldIdentityCombat(player) == true)
    {
        errorOut = GetWorldIdentityLockText(ROWOW_WORLD_IDENTITY_LOCK_COMBAT);
        return false;
    }
    ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
    if (state->Mode != mode)
    {
        state->Mode = mode;
        // The flip's memory is mode 1's alone (UpdateWorldIdentity skips it in mode 0): started afresh, so nothing stale from before is held
        // (1832-DESIGN-CHECK N1).  The log line too (DEBUG since the fix batch): a new mode 1 logs its first look again
        state->LastFightMS = 0;
        state->WasCombatLookShown = false;
        state->HasLoggedLook = false;
        if (mode == ROWOW_WORLD_IDENTITY_MODE_ALWAYS)
            CharacterDatabase.Execute("DELETE FROM `mod_rowow_world_identity_mode` WHERE `guid` = {}", player->GetGUID().GetCounter());
        else
            CharacterDatabase.Execute("REPLACE INTO `mod_rowow_world_identity_mode` (`guid`, `mode`) VALUES ({}, {})", player->GetGUID().GetCounter(), uint32(mode));
    }
    RefreshWorldIdentityLook(player);
    SendWorldIdentityToClient(player, true);
    return true;
}

char const* ROWOWMod::GetWorldIdentityHideOthersText(bool isHiding) const
{
    // MW-DEV4 chunk 18.32b: what ".identity hideothers" tells
    return isHiding == true ? "Other players' identities from other worlds are hidden: you see them in this world's own look." :
        "You see other players' identities from other worlds.";
}

bool ROWOWMod::SetWorldIdentityHideOthers(Player* player, bool isHiding, std::string& errorOut)
{
    // MW-DEV4 chunk 18.32b (D749, PLAN-1832b W1, W5): ".identity hideothers on|off".  The viewer's own setting: it changes nothing of the character's
    // look, so combat doesn't lock it.  Written at once and on its own, as the mode: on a row, off no row.  The world thread, the maps idle (a chat
    // command: CMSG_MESSAGECHAT is PROCESS_THREADUNSAFE), so every player it sees is touched safely
    if (IsEnabled == false || player == nullptr)
    {
        errorOut = "Use .identity hideothers <on/off>.";
        return false;
    }
    if (IsWorldIdentityHideTableReady() == false)
    {
        errorOut = "Hiding other worlds' identities can't be changed on this realm yet.";
        return false;
    }
    ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
    if (state->HideOthers != isHiding)
    {
        state->HideOthers = isHiding;
        if (isHiding == true)
            CharacterDatabase.Execute("REPLACE INTO `mod_rowow_world_identity_hide` (`guid`, `hide`) VALUES ({}, 1)", player->GetGUID().GetCounter());
        else
            CharacterDatabase.Execute("DELETE FROM `mod_rowow_world_identity_hide` WHERE `guid` = {}", player->GetGUID().GetCounter());
        // W5: every player it sees sent its look fields again, so the patch (ROWOW_ContentUnitScript, OnPatchValuesUpdate) applies or comes off at once:
        // the body (display, native display, the mirror bit) and the 19 worn-item slots.  Marked for every viewer of each (the core has no per-viewer
        // mark); the others are sent what they already had
        if (player->IsInWorld() == true)
        {
            for (auto const& visibleObject : *player->GetObjectVisibilityContainer().GetVisibleWorldObjectsMap())
            {
                Player* subject = visibleObject.second != nullptr ? visibleObject.second->ToPlayer() : nullptr;
                if (subject == nullptr || subject == player)
                    continue;
                subject->ForceValuesUpdateAtIndex(UNIT_FIELD_DISPLAYID);
                subject->ForceValuesUpdateAtIndex(UNIT_FIELD_NATIVEDISPLAYID);
                subject->ForceValuesUpdateAtIndex(UNIT_FIELD_FLAGS_2);
                subject->MarkLookFieldsForViewers();
                // MW-DEV4 T1284 (PLAN-T1284 K5): a subject whose sprite look is kept: its look auras sent to this viewer (switched on; CanPacketSend now
                // lets them through, the setting being written above) or taken off its client (switched off), as ApplyContentChange does
                ROWOWWorldIdentityState const* subjectState = subject->CustomData.Get<ROWOWWorldIdentityState>(WorldIdentityStateKey);
                if (subjectState == nullptr || subjectState->KeptLookSpriteDisplayID == 0)
                    continue;
                if (isHiding == true)
                {
                    player->GetAurasForTarget(subject, true);
                    continue;
                }
                for (auto const& visibleAura : *subject->GetVisibleAuras())
                {
                    if (visibleAura.second == nullptr || IsRagnarokLookSpell(visibleAura.second->GetBase()->GetId()) == false)
                        continue;
                    WorldPacket data(SMSG_AURA_UPDATE, 8 + 1 + 4);
                    data << subject->GetPackGUID();
                    data << uint8(visibleAura.first);
                    data << uint32(0);
                    player->SendDirectMessage(&data);
                }
            }
        }
    }
    SendWorldIdentityToClient(player, true);
    return true;
}

ROWOWIllusion const* ROWOWMod::GetKeptLookIllusion(Player* player)
{
    // MW-DEV4 T1284 (PLAN-T1284 K1, K4): the RO form in Midgard showing another world's identity (RefreshWorldIdentityLook's last shown state), with no
    // look put on by hand over it (no transform but the identity's EverQuest look) and no shapeshift form drawn with its own model.  Memory only and
    // lock free: RefreshIllusionDisplay asks it every update (Lane Core's review M1, the core's "never every tick" for the map registry's lock), so the
    // cheap tests come first and the map's world is the shown state's: ShownWorld is GetWorldOfMap of the map, written by RefreshWorldIdentityLook at
    // every arrival on a map (a login, a change of map: isArriving) and every refresh after
    if (IsEnabled == false || player == nullptr || IsInROForm(player) == false)
        return nullptr;
    ROWOWWorldIdentityState const* state = player->CustomData.Get<ROWOWWorldIdentityState>(WorldIdentityStateKey);
    if (state == nullptr || state->ShownWorld != ROWOW_WORLD_MIDGARD || state->ShownIdentity == ROWOW_WORLD_IDENTITY_RAGNAROK)
        return nullptr;
    uint32 transformSpellID = player->getTransForm();
    if (transformSpellID != 0 && (state->LookEverQuestSpellID == 0 || transformSpellID != state->LookEverQuestSpellID))
        return nullptr;
    Unit::AuraEffectList const& shapeshiftAuras = player->GetAuraEffectsByType(SPELL_AURA_MOD_SHAPESHIFT);
    if (shapeshiftAuras.empty() == false && player->GetModelForForm(player->GetShapeshiftForm(), shapeshiftAuras.front()->GetId()) != 0)
        return nullptr;
    auto illusionIter = IllusionsBySpellID.find(GetWorldIdentityRagnarokLookSpellID(player));
    return illusionIter != IllusionsBySpellID.end() ? &illusionIter->second : nullptr;
}

void ROWOWMod::SetKeptLookSubject(Player* player, bool isSubject)
{
    uint64 rawGUID = player->GetGUID().GetRawValue();
    std::lock_guard<std::mutex> guard(KeptLookMutex);
    if (isSubject == true)
        KeptLookSubjects.insert(rawGUID);
    else
        KeptLookSubjects.erase(rawGUID);
    KeptLookSubjectCount.store(uint32(KeptLookSubjects.size()));
}

bool ROWOWMod::IsKeptLookSubject(uint64 rawGUID) const
{
    if (KeptLookSubjectCount.load() == 0)
        return false;
    std::lock_guard<std::mutex> guard(KeptLookMutex);
    return KeptLookSubjects.find(rawGUID) != KeptLookSubjects.end();
}

uint8 ROWOWMod::GetHiddenIdentityLook(Player const* viewer, Player const* subject) const
{
    // MW-DEV4 chunk 18.32b (D749, PLAN-1832b sections 1-3): what viewer, hiding other worlds' identities, draws for subject.  An identity is
    // outside-world when it isn't the map's world's own; of those, reachable today and hidden:
    // - Azeroth and Norrath (one world, Q62: EverQuest and Warcraft are both at home in either): the City of Heroes hero, drawn as the race body
    //   (Q1, D37: "Plain race body"; no gear for now, ROWOW_HIDE_OTHERS_RACE_BODY_SHOWS_GEAR)
    // - Primal Earth: the EverQuest look over the hero, drawn as the hero.  Warcraft there is out while lock O holds (Q3)
    // - Midgard (MW-DEV4 T1284): another world's identity in the RO form, drawn as the job sprite while its look is kept (KeptLookSpriteDisplayID:
    //   K1's test, written by the subject's RefreshIllusionDisplay).  Ragnarok never shows out of Midgard (rule G3)
    // The wearer's map thread building its update for viewer (on that map): no-create reads of both players' published state, no query
    if (IsEnabled == false || viewer == nullptr || subject == nullptr || viewer == subject)
        return ROWOW_HIDDEN_LOOK_NONE;
    ROWOWWorldIdentityState const* viewerState = viewer->CustomData.Get<ROWOWWorldIdentityState>(WorldIdentityStateKey);
    if (viewerState == nullptr || viewerState->HideOthers == false)
        return ROWOW_HIDDEN_LOOK_NONE;
    ROWOWWorldIdentityState const* subjectState = subject->CustomData.Get<ROWOWWorldIdentityState>(WorldIdentityStateKey);
    if (subjectState == nullptr)
        return ROWOW_HIDDEN_LOOK_NONE;
    uint8 world = subjectState->ShownWorld;
    uint8 shown = subjectState->ShownIdentity;
    if (world == ROWOW_WORLD_MIDGARD && shown != ROWOW_WORLD_IDENTITY_RAGNAROK && subjectState->KeptLookSpriteDisplayID != 0)
        return ROWOW_HIDDEN_LOOK_SPRITE;
    if ((world == ROWOW_WORLD_AZEROTH || world == ROWOW_WORLD_NORRATH) && shown == ROWOW_WORLD_IDENTITY_CITY_OF_HEROES)
        return ROWOW_HIDDEN_LOOK_RACE_BODY; // The display only while it is the hero (PatchHiddenIdentity); the body under anything is the race's
    // The hero only while the identity's EverQuest look is the transform showing: under a look put on by hand (a guise, a polymorph) the subject
    // is drawn as it is.  RefreshWorldIdentityLook sends the fields again when either changes
    if (world == ROWOW_WORLD_PRIMAL_EARTH && shown == ROWOW_WORLD_IDENTITY_EVERQUEST && subjectState->HasByHandLook == false
        && subjectState->LookEverQuestSpellID != 0 && subject->getTransForm() == subjectState->LookEverQuestSpellID)
        return ROWOW_HIDDEN_LOOK_HERO;
    return ROWOW_HIDDEN_LOOK_NONE;
}

bool ROWOWMod::IsWorldIdentityFighting(Player* player)
{
    // MW-DEV chunk 18.32 (1832-PLAN Q1, W8): fighting right now.  Warcraft's combat (the CoH form's fights are in it: the CoH lane's G3), or in the RO
    // form attacking a victim, the RO fight test of UpdateDruidForm (an RO melee by the character also puts it in Warcraft's combat, 21AC-PROOF; its homunculus's fights never do, core 8k C1c).  The victim must
    // be alive (1832-DESIGN-CHECK S3): the core's death handling stops every attacker of the dead (Unit::setDeathState, CombatStop,
    // RemoveAllAttackers), and this keeps a victim that lingers from counting
    if (player->IsInCombat() == true)
        return true;
    if (IsInROForm(player) == false)
        return false;
    Unit const* victim = player->GetVictim();
    return victim != nullptr && victim->IsAlive() == true;
}

bool ROWOWMod::IsInWorldIdentityCombat(Player* player)
{
    // MW-DEV chunk 18.32 (1832-PLAN Q1, W8): lock F's combat, for every character whatever its mode (1832-DESIGN-CHECK M1).  Fighting, or an RO hit
    // taken or dealt (by the character or its homunculus or mercenary) less than ROWOW_WORLD_IDENTITY_FIGHT_WINDOW_IN_MS ago (NoteWorldIdentityROFight)
    if (IsWorldIdentityFighting(player) == true)
        return true;
    ROWOWWorldIdentityState const* state = player->CustomData.Get<ROWOWWorldIdentityState>(WorldIdentityStateKey);
    if (state == nullptr || state->LastROHitMS == 0)
        return false;
    return uint64(GameTime::GetGameTimeMS().count()) < state->LastROHitMS + ROWOW_WORLD_IDENTITY_FIGHT_WINDOW_IN_MS;
}

bool ROWOWMod::IsWorldIdentityCombatLookShown(Player* player)
{
    // MW-DEV chunk 18.32 (D748, 1832-DESIGN-CHECK S1): mode 1's look of combat.  In lock F's combat, or less than ROWOW_WORLD_IDENTITY_FIGHT_WINDOW_IN_MS
    // since the character was last fighting (LastFightMS, which UpdateWorldIdentity keeps in mode 1): the hold, so a slow fighter or Warcraft's
    // combat dropping and coming back doesn't flap the look.  After an RO hit alone the look of combat ends with F's window, one window after the hit
    if (IsInWorldIdentityCombat(player) == true)
        return true;
    ROWOWWorldIdentityState const* state = player->CustomData.Get<ROWOWWorldIdentityState>(WorldIdentityStateKey);
    if (state == nullptr || state->LastFightMS == 0)
        return false;
    return uint64(GameTime::GetGameTimeMS().count()) < state->LastFightMS + ROWOW_WORLD_IDENTITY_FIGHT_WINDOW_IN_MS;
}

void ROWOWMod::NoteWorldIdentityROFight(Unit* unit)
{
    // MW-DEV chunk 18.32 (1832-PLAN W9, R1; 1832-DESIGN-CHECK S2): an RO hit by or on the unit (OnDamage, the map's thread).  Its player: itself, or the
    // master of a homunculus or mercenary (the module's own follower lookup), while on the unit's map, so only this map's thread is touched.  An RO
    // pet is passive and immune to all (PetSpawn), so it never hits nor is hit.  Most hits are creature on creature: the player and follower tests
    // come before any CustomData lookup.  Memory only: CustomData.Get (no create, no query)
    if (unit == nullptr)
        return;
    Player* player = nullptr;
    if (unit->IsPlayer() == true)
        player = unit->ToPlayer();
    else if (IsROFollower(unit) == true)
        player = GetFollowerMaster(unit);
    if (player == nullptr || player->GetMap() != unit->GetMap() || IsInROForm(player) == false)
        return;
    if (ROWOWWorldIdentityState* state = player->CustomData.Get<ROWOWWorldIdentityState>(WorldIdentityStateKey))
        state->LastROHitMS = uint64(GameTime::GetGameTimeMS().count());
}

uint8 ROWOWMod::ComputeShownWorldIdentity(Player* player, bool* isCombatLookApplied)
{
    // MW-DEV chunk 18.32 (D747, D748, 1832-PLAN W7): the identity to show now, the player's own thread.  Off the worlds: Warcraft (no look).  In a
    // battleground or arena: Warcraft (lock B wins over the flip).  Mode 1 in combat (with its hold): the world's own while it may be shown, else
    // Warcraft (as GetWorldIdentity falls back); the pick is kept and shows again after.  Otherwise the pick (GetWorldIdentity).  Fix batch
    // (1832-REVIEW S2): isCombatLookApplied says whether the flip was applied (the log line's "combat")
    if (isCombatLookApplied != nullptr)
        *isCombatLookApplied = false;
    uint8 world = GetWorldOfMap(player->GetMapId());
    if (world >= ROWOW_WORLD_COUNT)
        return ROWOW_WORLD_IDENTITY_WARCRAFT;
    // MW-DEV4 29-L O1 (D1219, D1222): an identity assumed for an Ability Link's trigger comes before the pick and before mode 1's flip (combat doesn't hold
    // it), and in an astral battleground too, by the same test the core's question gets (IsIdentityLookHeld)
    uint8 const assumedIdentity = GetWorldIdentityState(player)->AssumedIdentity;
    if (assumedIdentity < ROWOW_WORLD_IDENTITY_COUNT && IsAssumedIdentityHeldBack(player) == false)
        return assumedIdentity;
    if (IsWorldIdentityHeldBack(player) == true)
        return ROWOW_WORLD_IDENTITY_WARCRAFT;
    if (GetWorldIdentityState(player)->Mode == ROWOW_WORLD_IDENTITY_MODE_OUT_OF_COMBAT && IsWorldIdentityCombatLookShown(player) == true)
    {
        if (isCombatLookApplied != nullptr)
            *isCombatLookApplied = true;
        uint8 ownIdentity = GetWorldOwnIdentity(world);
        return GetWorldIdentityLock(player, world, ownIdentity) == ROWOW_WORLD_IDENTITY_LOCK_NONE ? ownIdentity : ROWOW_WORLD_IDENTITY_WARCRAFT;
    }
    return GetWorldIdentity(player, world);
}

uint8 ROWOWMod::GetShownWorldIdentity(Player const* player) const
{
    // MW-DEV chunk 18.32 (1832-DESIGN-CHECK S0): the published answer, what the last look refresh showed (RefreshWorldIdentityLook keeps it).  Any
    // thread that may read the player (its map's): it never creates the state, never queries, never runs a lock test
    ROWOWWorldIdentityState const* state = player != nullptr ? player->CustomData.Get<ROWOWWorldIdentityState>(WorldIdentityStateKey) : nullptr;
    return state != nullptr ? state->ShownIdentity : uint8(ROWOW_WORLD_IDENTITY_WARCRAFT);
}

uint8 ROWOWMod::GetShownWorldIdentityWorld(Player const* player) const
{
    ROWOWWorldIdentityState const* state = player != nullptr ? player->CustomData.Get<ROWOWWorldIdentityState>(WorldIdentityStateKey) : nullptr;
    return state != nullptr ? state->ShownWorld : uint8(ROWOW_WORLD_NONE);
}

void ROWOWMod::LogWorldIdentityLook(Player* player, uint8 world, uint8 worldIdentity, bool isCombatLook)
{
    // MW-DEV chunk 18.32 (1832-PLAN W12; 1832-DESIGN-CHECK S9, N2): mode 1 only, so a character with no mode row (every Live character before the
    // client's 18.32c) writes nothing new.  One line when the facts change: the proof's evidence for displays an aura doesn't show (the hero, the
    // race body).  Not an error kind.  Fix batch (1832-REVIEW S2): DEBUG, not INFO (a mode 1 fighter would write about two lines a fight on Live);
    // isCombatLook is the flip ComputeShownWorldIdentity applied (false when held back: lock B)
    ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
    if (state->Mode != ROWOW_WORLD_IDENTITY_MODE_OUT_OF_COMBAT)
        return;
    ROWOWWorldIdentityState::LoggedLookFacts facts;
    facts.World = world;
    facts.Shown = worldIdentity;
    facts.Pick = world < ROWOW_WORLD_COUNT ? state->Chosen[world] : uint8(ROWOW_WORLD_IDENTITY_WARCRAFT);
    facts.IsCombatLook = isCombatLook;
    facts.DisplayID = player->GetDisplayId();
    facts.NativeDisplayID = player->GetNativeDisplayId();
    facts.TransformSpellID = player->getTransForm();
    if (state->HasLoggedLook == true && state->LoggedLook == facts)
        return;
    state->HasLoggedLook = true;
    state->LoggedLook = facts;
    LOG_DEBUG("module.ROWOW", "world identity: {} ({}) shows {} in {} (pick {}, mode {}, combat {}, display {}, native {}, transform {})", player->GetName(),
        player->GetGUID().GetCounter(), WorldIdentityNames[facts.Shown < ROWOW_WORLD_IDENTITY_COUNT ? facts.Shown : 0],
        world < ROWOW_WORLD_COUNT ? WorldNames[world] : "no world", WorldIdentityNames[facts.Pick < ROWOW_WORLD_IDENTITY_COUNT ? facts.Pick : 0],
        uint32(state->Mode), isCombatLook == true ? "y" : "n", facts.DisplayID, facts.NativeDisplayID, facts.TransformSpellID);
}

uint32 ROWOWMod::GetWorldIdentityRagnarokLookSpellID(Player* player)
{
    // The Ragnarok identity's body: the job sprite shown (GetIdentityLookIllusionSpellID: the one picked, else the job of the identity in use), in the
    // form riding its Peco.  Out of Midgard with nothing picked and nothing shown by the identity in use: MW-DEV chunk R2 (D534, R2-PLAN C8) the deepest
    // made identity's (the summaries, by research 15e 3.3's key: IsIdentityDeeper; the identity in use skipped, R2-DESIGN-CHECK N1) whose job has a
    // sprite in the character's gender (before R2: the first save slot's that had one).
    // On a WoW mount (in the form: unreachable since 18.24c, kept for A8b's audit) a Peco rider shows its body on foot, which sits on the mount's back (the body on its Peco
    // has no place there); it still rides its Peco, and shows it again once off the mount (UpdateWorldIdentity).
    // Out of Midgard (Nathan 2026-11-10) the body is the one on foot, whatever the RO character's Peco option, but for one case: on a ground mount
    // a job sprite that has a Peco body, of a character that has learned Riding, is shown on its Peco, in the mount's place (IsPecoShownForMount;
    // RefreshWorldIdentityMount keeps the mount's own model from showing)
    // An outfit on (SC_WEDDING, SC_XMAS, SC_SUMMER) is shown in place of any job's body, the Peco's too (status_set_viewdata's OPTION_COSTUME look)
    uint32 outfitSpellID = GetOutfitIllusionSpellID(player);
    if (outfitSpellID != 0)
        return outfitSpellID;
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->IsInForm == true)
        return GetIdentityLookIllusionSpellID(player, PCIsRiding(player) == true && player->IsMounted() == false);
    uint32 spellID = GetIdentityLookIllusionSpellID(player, IsPecoShownForMount(player, GetIdentityLookJob(player)));
    if (spellID != 0)
        return spellID;
    bool isMale = ROWOWGetOwnGender(player) == GENDER_MALE;
    struct Candidate
    {
        ObjectGuid::LowType IdentityID = 0;
        ROWOWIdentityFacts const* Facts = nullptr;
        int32 Step = -1;
    };
    std::vector<Candidate> candidates;
    for (auto const& summaryPair : GetIdentitySummaries(player)->ByID)
    {
        if (summaryPair.first == identity->IdentityID || GetJob(summaryPair.second.Facts.JobID) == nullptr)
            continue;
        Candidate candidate;
        candidate.IdentityID = summaryPair.first;
        candidate.Facts = &summaryPair.second.Facts;
        uint16 memoClassID = 0;
        bool isMemoContradicted = false;
        GetIdentityClassLines(*candidate.Facts, candidate.Step, memoClassID, isMemoContradicted);
        candidates.push_back(candidate);
    }
    std::sort(candidates.begin(), candidates.end(), [](Candidate const& a, Candidate const& b)
    {
        return IsIdentityDeeper(a.IdentityID, *a.Facts, a.Step, b.IdentityID, *b.Facts, b.Step);
    });
    for (Candidate const& candidate : candidates)
    {
        ROWOWJob const* job = GetJob(candidate.Facts->JobID);
        auto illusionSpellIDIter = IllusionSpellIDsByJobKey.end();
        if (IsPecoShownForMount(player, job) == true)
            illusionSpellIDIter = IllusionSpellIDsByJobKey.find(GetIllusionJobKey(job->IllusionJobKey + "_riding", isMale));
        if (illusionSpellIDIter == IllusionSpellIDsByJobKey.end())
            illusionSpellIDIter = IllusionSpellIDsByJobKey.find(GetIllusionJobKey(job->IllusionJobKey, isMale));
        if (illusionSpellIDIter != IllusionSpellIDsByJobKey.end())
            return illusionSpellIDIter->second;
    }
    return 0;
}

uint32 ROWOWMod::GetComingFormLookSpellID(Player* player)
{
    // MW-DEV4 T1316 B3 (Nathan 2026-12-22: "I would expect the sprite immediately show on login").  A login by world identity (18.19) arrives in Midgard
    // with the saved world's class set; the core seats the Ragnarok class once the client has set its player up, and 3 seconds more (_UpdateBorderArrival),
    // and only then the form comes on.  Until then the character stood there in its race's body.  The core's own resolver (memory only) says which class
    // that will be, and its link and the summaries which job; the head is the character's shared one, on the identity in use whichever that is
    // (RefreshIllusionHead).  The answer is the same at the arrival and at each check after it.  The loads below were done by the login already
    if (player == nullptr || IsROMap(player->GetMapId()) == false || player->IsGameFormHeld() == true || IsLoginRefused(player) == true)
        return 0;
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->IsInForm == true || identity->IsLeavingForReset == true)
        return 0;
    uint16 classID = 0;
    if (player->HasPendingServicePicks() == true)
    {
        // A character service's picks land first, whatever the set, and the form waits for them (Player::_UpdateServicePickLanding): the Midgard one.  The
        // core keeps them to itself: one read by the primary key, at the arrival, only in the login that lands them
        ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
        if (state->IsServicePickRead == false)
        {
            state->IsServicePickRead = true;
            if (QueryResult result = CharacterDatabase.Query("SELECT `class_id` FROM `mw_character_service_pick` WHERE `guid` = {} AND `world` = {}",
                player->GetGUID().GetCounter(), uint32(MW_WORLD_MIDGARD)))
                state->ServicePickClassID = result->Fetch()[0].Get<uint16>();
        }
        classID = state->ServicePickClassID;
    }
    if (classID == 0)
    {
        uint32 const mapID = player->GetMapId();
        MWBorderResolution resolution;
        player->ResolveBorderSet(MapWorlds::GetWorldOfMap(mapID), MapWorlds::GetPlaneOfMap(mapID), mapID, resolution);
        if (resolution.primary.IsSet() == false || resolution.primary.world != MW_WORLD_MIDGARD)
            return 0;
        classID = resolution.primary.id;
    }

    // The job picked to be shown (as GetIdentityLookJob), else the class's identity's
    ROWOWJob const* job = nullptr;
    if (identity->SpriteJobID >= 0 && identity->JobHistoryJobIDs.find(uint16(identity->SpriteJobID)) != identity->JobHistoryJobIDs.end())
    {
        ROWOWJob const* spriteJob = GetJob(uint16(identity->SpriteJobID));
        if (HasJobIllusion(spriteJob, ROWOWGetOwnGender(player) == GENDER_MALE) == true)
            job = spriteJob;
    }
    if (job == nullptr)
        job = GetJob(GetComingIdentityJobID(player, *identity, classID));
    return GetIdentityLookIllusionSpellID(player, job, false);
}

uint16 ROWOWMod::GetComingIdentityJobID(Player* player, ROWOWIdentity const& identity, uint16 classID)
{
    // MW-DEV4 T1316 B3: the class's linked identity (one not made yet is made a Novice, InitNewIdentity); with no link, the made identity the class will
    // adopt (PickAdoptedClassIdentity's rule, without the roles and alignment, which a service's landing is still to change), else a new one
    ROWOWClassLinks const* links = GetClassLinks(player);
    ROWOWIdentitySummaries const* summaries = GetIdentitySummaries(player);
    auto linkIter = links->LinksByClassID.find(classID);
    if (linkIter != links->LinksByClassID.end())
    {
        ObjectGuid::LowType const linkID = linkIter->second.IdentityID;
        if (linkID == identity.IdentityID)
            return identity.Exists == true ? identity.JobID : uint16(ROWOW_JOB_NOVICE);
        auto summaryIter = summaries->ByID.find(linkID);
        return summaryIter != summaries->ByID.end() ? summaryIter->second.Facts.JobID : uint16(ROWOW_JOB_NOVICE);
    }
    ObjectGuid::LowType adoptedID = 0;
    ROWOWIdentityFacts adoptedFacts;
    int32 adoptedStep = -1;
    for (auto const& summaryPair : summaries->ByID)
    {
        ROWOWIdentityFacts const& facts = summaryPair.second.Facts;
        if (IsIdentityEligibleForClass(nullptr, *links, summaryPair.first, facts, classID) == false)
            continue;
        int32 step = -1;
        uint16 memoClassID = 0;
        bool isMemoContradicted = false;
        GetIdentityClassLines(facts, step, memoClassID, isMemoContradicted);
        if (adoptedID == 0 || IsIdentityDeeper(summaryPair.first, facts, step, adoptedID, adoptedFacts, adoptedStep) == true)
        {
            adoptedID = summaryPair.first;
            adoptedFacts = facts;
            adoptedStep = step;
        }
    }
    return adoptedID != 0 ? adoptedFacts.JobID : uint16(ROWOW_JOB_NOVICE);
}

uint32 ROWOWMod::GetOutfitOption(Player* player)
{
    // The outfits of pre-renewal's statuses (status.yml's Options: Wedding, Xmas, Summer).  In the RO world the statuses on the character; out of it
    // (RO's logout: LeaveStatusChanges) the ones the save slot in use keeps, which come back as they were, so its look is still in its outfit.  Still
    // arriving in the form, the kept ones, which RestoreStatusChanges is about to start again
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->IsInForm == true && identity->IsFormArrivalPending == false)
    {
        ROWOWStatusChange const* sc = GetStatusChange(static_cast<Unit const*>(player));
        return sc != nullptr ? (sc->Option & ROWOW_OPTION_COSTUME) : 0;
    }
    if (identity->Exists == false)
        return 0;
    uint32 option = 0;
    for (ROWOWSavedStatusChange const& saved : identity->SavedStatusChanges)
    {
        if (saved.Tick == 0)
            continue; // Ran out as it was kept
        if (ROWOWStatusChangeDB const* scdb = GetStatusChangeDB(saved.Type))
            option |= scdb->Look & ROWOW_OPTION_COSTUME;
    }
    return option;
}

std::string ROWOWMod::GetOutfitIllusionJobKey(Player* player)
{
    // RO's bodies for the outfits (JOB_WEDDING, JOB_XMAS, JOB_SUMMER), the converter's job keys; with more than one on, the first in RO's job order
    uint32 option = GetOutfitOption(player);
    if (option == 0)
        return std::string();
    bool isMale = ROWOWGetOwnGender(player) == GENDER_MALE;
    std::pair<uint32, char const*> const outfitJobKeys[] = { { ROWOW_OPTION_WEDDING, "wedding" }, { ROWOW_OPTION_XMAS, "xmas" }, { ROWOW_OPTION_SUMMER, "summer" } };
    for (auto const& outfitJobKey : outfitJobKeys)
        if ((option & outfitJobKey.first) != 0 && IllusionSpellIDsByJobKey.find(GetIllusionJobKey(outfitJobKey.second, isMale)) != IllusionSpellIDsByJobKey.end())
            return outfitJobKey.second;
    return std::string();
}

uint32 ROWOWMod::GetOutfitIllusionSpellID(Player* player)
{
    std::string jobKey = GetOutfitIllusionJobKey(player);
    if (jobKey.empty() == true)
        return 0;
    auto illusionSpellIDIter = IllusionSpellIDsByJobKey.find(GetIllusionJobKey(jobKey, ROWOWGetOwnGender(player) == GENDER_MALE));
    return illusionSpellIDIter != IllusionSpellIDsByJobKey.end() ? illusionSpellIDIter->second : 0;
}

void ROWOWMod::RequestWorldIdentityLookRefresh(Player* player)
{
    // status_change_start's and status_change_end's SendLook (clif_changelook LOOK_BASE): UpdateWorldIdentity makes the look right at the end of the
    // character's next update, in its own thread, where every look change is made
    if (player != nullptr)
        GetWorldIdentityState(player)->CheckTimer = ROWOW_WORLD_IDENTITY_CHECK_TIME_IN_MS;
}

bool ROWOWMod::HasLearnedPecoRiding(Player* player)
{
    // "Has learned Peco riding" (Nathan 2026-11-10, second ruling): any identity of the character has learned Riding (KN_RIDING, the one skill a Peco
    // is mounted by: PCSetRiding; it is on the Knight's and the Crusader's trees and their transcendent and baby jobs'), whatever job sprite is shown.
    // The identity in use is asked for the skill itself, so learning or losing it counts at once; another by what it had when it was last in use
    // (MW-DEV chunk R2: its summary's HasRiding, in a save slot or not: read with the identity, set at each put away, erased by a reset)
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->Exists == true && PCCheckSkill(*identity, ROWOW_SKILL_KN_RIDING) > 0)
        return true;
    for (auto const& summaryPair : GetIdentitySummaries(player)->ByID)
        if (summaryPair.first != identity->IdentityID && summaryPair.second.HasRiding == true)
            return true;
    return false;
}

uint32 ROWOWMod::GetMountAuraSpellID(Player const* player) const
{
    Unit::AuraEffectList const& mountAuras = player->GetAuraEffectsByType(SPELL_AURA_MOUNTED);
    return mountAuras.empty() == false ? mountAuras.front()->GetId() : 0;
}

bool ROWOWMod::IsPecoShownForMount(Player* player, ROWOWJob const* shownJob)
{
    // Out of Midgard, the Ragnarok identity on a WoW ground mount: a job sprite with a Peco body ("<job key>_riding": the Knight, Crusader, Lord
    // Knight and Paladin, in both genders; a baby job shows its normal job's sprite), of a character one of whose save slots has learned Riding
    // (HasLearnedPecoRiding), is shown riding its Peco, and the mount's own model isn't shown (RefreshWorldIdentityMount).  The character is on
    // its mount all the same: its speed, its aura, every rule of being mounted.
    // - Ground or flying is the mount's spell, not where the character is: a mount whose spell gives a flight speed is a flying mount on the
    //   ground too, and the sprite sits on its back as on any mount.  A mount that is either (the ones that scale with the riding skill) is cast
    //   as one of several spells, picked by where it is cast (spell_gen_mount): its aura is its ground form where flying isn't allowed and its
    //   flying form where it is, and that form decides
    // - Only a mount of the character's own: its aura is a spell the character knows, or lasts until cancelled (a scaling mount's forms aren't
    //   known themselves).  A mount lent for a time (a Brewfest ram, which its scripts tell by its display) is shown as it is
    // - A mount with seats (a passenger sits on the mount's model) and a taxi are shown as they are
    // - The character may have it off (Options > Interface > Ragnarok, .ro pecomount): the mount is then shown as it is, with the sprite on its back
    if (shownJob == nullptr || IsInROForm(player) == true || player->IsMounted() == false || player->IsInFlight() == true || player->GetVehicleKit() != nullptr)
        return false;
    if (GetIdentity(player)->IsPecoMountLookEnabled == false)
        return false;
    if (IllusionSpellIDsByJobKey.find(GetIllusionJobKey(shownJob->IllusionJobKey + "_riding", ROWOWGetOwnGender(player) == GENDER_MALE)) == IllusionSpellIDsByJobKey.end())
        return false;
    Unit::AuraEffectList const& mountAuras = player->GetAuraEffectsByType(SPELL_AURA_MOUNTED);
    if (mountAuras.empty() == true)
        return false;
    SpellInfo const* mountSpellInfo = mountAuras.front()->GetSpellInfo();
    if (mountSpellInfo->HasAura(SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED) == true || mountSpellInfo->HasAura(SPELL_AURA_MOD_INCREASE_FLIGHT_SPEED) == true
        || mountSpellInfo->HasAura(SPELL_AURA_FLY) == true)
        return false;
    if (player->HasSpell(mountSpellInfo->Id) == false && mountAuras.front()->GetBase()->IsPermanent() == false)
        return false;
    return HasLearnedPecoRiding(player);
}

void ROWOWMod::RefreshWorldIdentityMount(Player* player, bool isPecoShown)
{
    // The Peco in the mount's place (IsPecoShownForMount): the character's mount display is one that doesn't exist.  To the client a unit is
    // mounted while that field isn't 0 (its Dismount, the dismount before a cast, IsMounted and the macro conditions all read it), and it makes
    // the mount's model, seats the rider on it and has the rider play its Mount animation only when the display has a record
    // (CGUnit_C::CreateUnitMount returns before any of that with none).  So the Peco sprite stands, walks and runs as itself, at the mount's
    // speed, and the player's own client and every other see no mount.  The server reads the field only for a mounted character's collision
    // size (with no record it uses the character's own) and takes "mounted" from the unit flag, which stays.  The mount's own display is kept,
    // and put back when the Peco stops being shown on the same mount (the identity or the job sprite changed, a look was put on by hand).
    // Unit::Mount writes the field each time a mount is cast, and this runs at the end of that same player update (UpdateWorldIdentity), before
    // the field is sent to anyone
    ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
    uint32 mountDisplayID = player->GetUInt32Value(UNIT_FIELD_MOUNTDISPLAYID);
    if (player->IsMounted() == false || mountDisplayID == 0)
    {
        state->HiddenMountDisplayID = 0;
        return;
    }
    if (isPecoShown == true)
    {
        if (mountDisplayID == ROWOW_MOUNT_DISPLAY_ID_NONE)
            return;
        state->HiddenMountDisplayID = mountDisplayID;
        player->SetUInt32Value(UNIT_FIELD_MOUNTDISPLAYID, ROWOW_MOUNT_DISPLAY_ID_NONE);
        return;
    }
    if (mountDisplayID != ROWOW_MOUNT_DISPLAY_ID_NONE)
        return;
    uint32 shownMountDisplayID = state->HiddenMountDisplayID;
    state->HiddenMountDisplayID = 0;
    if (shownMountDisplayID == 0)
    {
        // Not kept (it always is): the display of the mount aura's creature, as the aura's own handler picks it
        Unit::AuraEffectList const& mountAuras = player->GetAuraEffectsByType(SPELL_AURA_MOUNTED);
        if (mountAuras.empty() == false)
            if (CreatureTemplate const* creatureTemplate = sObjectMgr->GetCreatureTemplate(mountAuras.front()->GetMiscValue()))
                shownMountDisplayID = ObjectMgr::ChooseDisplayId(creatureTemplate)->CreatureDisplayID;
    }
    if (shownMountDisplayID != 0)
        player->SetUInt32Value(UNIT_FIELD_MOUNTDISPLAYID, shownMountDisplayID);
}

bool ROWOWMod::IsWorldIdentityLookAura(Player const* player, uint32 spellID) const
{
    // An aura an identity put on (see the top of this file)
    if (player == nullptr)
        return false;
    Aura const* aura = player->GetAura(spellID);
    return aura != nullptr && aura->IsClientHidden() == true;
}

bool ROWOWMod::HasByHandLook(Player const* player) const
{
    // A transform that is no identity's (a visible one): it is the newer one, so it is what shows
    for (AuraEffect const* auraEffect : player->GetAuraEffectsByType(SPELL_AURA_TRANSFORM))
        if (auraEffect->GetBase()->IsClientHidden() == false)
            return true;
    return false;
}

void ROWOWMod::RefreshWorldIdentityLook(Player* player, bool isArriving /*= false*/)
{
    // Makes the character look as its identity for the world it is in.  The player's own thread, in the world, and not in the middle of a form
    // change (CompleteROFormChange ends one, and comes here).
    // isArriving: the character is on its way onto a map (a login, a change of map) and no client has been sent it yet: its map is the one it
    // arrives on and its form is already the one it will have there (EnterROForm and LeaveROForm have run, the rest of the form change follows once
    // it's in the world), so the look is made right now and the character is first seen wearing it
    if (IsEnabled == false || player == nullptr)
        return;
    if (isArriving == false && (player->IsInWorld() == false || player->IsBeingTeleported() == true))
        return;
    ROWOWIdentity* identity = GetIdentity(player);
    if (isArriving == false && (identity->IsFormArrivalPending == true || identity->IsFormDeparturePending == true))
        return;
    bool isInForm = identity->IsInForm;
    uint8 world = GetWorldOfMap(player->GetMapId());
    // MW-DEV chunk 18.32 (D748, 1832-PLAN W11): the identity shown now, the combat flip included (was the pick, GetWorldIdentity), kept for the
    // published reader (GetShownWorldIdentity, 1832-DESIGN-CHECK S0)
    bool isCombatLookApplied = false; // Fix batch (1832-REVIEW S2): the flip applied, for the log line below
    uint8 worldIdentity = ComputeShownWorldIdentity(player, &isCombatLookApplied);
    ROWOWWorldIdentityState* shownState = GetWorldIdentityState(player);
    // MW-DEV4 chunk 18.32b (PLAN-1832b W3): a hiding viewer's patch of the worn-item fields follows the identity shown (GetHiddenIdentityLook), which
    // the stored fields don't: on a change they are marked for every viewer, so each is sent them again, patched or not (OnPlayerGetViewerLookWorld's
    // contract, kept for mod-rowow's own patch)
    bool isShownChanged = shownState->ShownWorld != world || shownState->ShownIdentity != worldIdentity;
    shownState->ShownWorld = world;
    shownState->ShownIdentity = worldIdentity; // The fields are sent again below, once the looks on are known

    // On an RO map out of the form there is no Ragnarok look to show (an identity reset is leaving it), but the one the form about to come will have
    // (MW-DEV4 T1316 B3: GetComingFormLookSpellID, 0 in a reset): the form then finds its own illusion on and keeps it, so the body never changes
    uint32 wantedIllusionSpellID = 0;
    if (worldIdentity == ROWOW_WORLD_IDENTITY_RAGNAROK)
        wantedIllusionSpellID = isInForm == true || world != ROWOW_WORLD_MIDGARD ? GetWorldIdentityRagnarokLookSpellID(player) : GetComingFormLookSpellID(player);
    uint32 wantedEverQuestSpellID = worldIdentity == ROWOW_WORLD_IDENTITY_EVERQUEST ? GetEverQuestIdentityLookSpellID(player) : 0;
    // The City of Heroes look out of Primal Earth (in it the CoH form's own look is shown, whatever this says), which mod-cityofheroes puts on as the
    // character's native display: any transform below still shows over it, and the body under them is the hero's
    SetCityOfHeroesIdentityLook(player, worldIdentity == ROWOW_WORLD_IDENTITY_CITY_OF_HEROES && world != ROWOW_WORLD_PRIMAL_EARTH && world < ROWOW_WORLD_COUNT);
    // MW-DEV chunk 18.32 (D747, 1832-PLAN W11, Q6): in Primal Earth the CoH form's body is the hero under any identity but Warcraft (an RO sprite or
    // the EverQuest guise shows over it, and a viewer without the transform sees the hero), and the race body for Warcraft.  Only with
    // mod-cityofheroes' form body call (nothing without it: lock O keeps Warcraft from Primal Earth then).  Elsewhere it isn't called
    if (world == ROWOW_WORLD_PRIMAL_EARTH)
        SetCityOfHeroesFormBody(player, worldIdentity != ROWOW_WORLD_IDENTITY_WARCRAFT);

    // What is on now.  The RO illusions: in the form every one is the form's (the wanted one is made the identity's, any other goes); out of it only
    // the ones an identity put on are touched.  Any other hidden transform is an EverQuest look an identity put on, and any other visible one a look
    // put on by hand
    bool hasWantedIllusion = false;
    bool hasWantedEverQuestLook = false;
    bool hasByHandLook = false;
    std::vector<uint32> spellIDsToRemove;
    std::vector<Aura*> aurasToHide;
    for (AuraEffect const* auraEffect : player->GetAuraEffectsByType(SPELL_AURA_TRANSFORM))
    {
        uint32 spellID = auraEffect->GetId();
        Aura* aura = auraEffect->GetBase();
        bool isHidden = aura->IsClientHidden();
        if (IllusionsBySpellID.find(spellID) != IllusionsBySpellID.end())
        {
            if (spellID == wantedIllusionSpellID)
            {
                hasWantedIllusion = true;
                if (isInForm == true && isHidden == false)
                    aurasToHide.push_back(aura);
            }
            else if (isInForm == true || isHidden == true)
                spellIDsToRemove.push_back(spellID);
            else
                hasByHandLook = true;
        }
        else if (spellID == wantedEverQuestSpellID)
            hasWantedEverQuestLook = true; // By hand or the identity's: the look is there either way
        else if (isHidden == true)
            spellIDsToRemove.push_back(spellID);
        else
            hasByHandLook = true;
    }
    for (Aura* aura : aurasToHide)
        aura->SetClientHidden();
    for (uint32 spellID : spellIDsToRemove)
        player->RemoveAurasDueToSpell(spellID);

    // The newest transform is the one the core shows, so an identity's look that went missing under a look put on by hand (a profile swap and a dispel
    // take it, and leave the other) isn't put back over it: it comes back the moment the look put on by hand ends (UpdateWorldIdentity)
    if (wantedEverQuestSpellID != 0 && hasWantedEverQuestLook == false && hasByHandLook == false)
        if (AddWorldIdentityAura(player, wantedEverQuestSpellID) != nullptr)
            OnEverQuestIdentityLookHidden(player);
    if (wantedIllusionSpellID != 0 && hasWantedIllusion == false && hasByHandLook == false)
        AddWorldIdentityAura(player, wantedIllusionSpellID);

    // What UpdateWorldIdentity watches between two checks
    ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
    uint32 oldLookEverQuestSpellID = state->LookEverQuestSpellID;
    bool oldHasByHandLook = state->HasByHandLook;
    state->LookIllusionSpellID = (wantedIllusionSpellID != 0 && player->HasAura(wantedIllusionSpellID) == true) ? wantedIllusionSpellID : 0;
    state->LookEverQuestSpellID = (wantedEverQuestSpellID != 0 && player->HasAura(wantedEverQuestSpellID) == true) ? wantedEverQuestSpellID : 0;
    state->HasByHandLook = hasByHandLook;
    // MW-DEV4 chunk 18.32b: a hiding viewer's patch reads these too (GetHiddenIdentityLook), so a change sends the body and the worn items again to every
    // viewer, patched or not (the stored fields may not have moved: a by-hand look ending leaves the mirror bit as it was)
    if (isArriving == false && isShownChanged == false && (oldLookEverQuestSpellID != state->LookEverQuestSpellID || oldHasByHandLook != hasByHandLook))
        isShownChanged = true;
    if (isShownChanged == true && isArriving == false)
    {
        player->ForceValuesUpdateAtIndex(UNIT_FIELD_DISPLAYID);
        player->ForceValuesUpdateAtIndex(UNIT_FIELD_NATIVEDISPLAYID);
        player->ForceValuesUpdateAtIndex(UNIT_FIELD_FLAGS_2);
        player->MarkLookFieldsForViewers();
    }
    // Arriving: once the character is on its map the core handles its transform aura again, which sets the aura's own display over the look's
    // (the EverQuest form's creature display over its dressed character, the job sprite's bare display over the one holding its weapon).  The
    // character's first update there takes the look's display back, before any client is sent the other (UpdateWorldIdentity)
    if (isArriving == true)
        state->IsArrivalCheckPending = true;
    // MW-DEV4 66g-2 (66g2-PLAN 3.1): the core's shown identity world from the look just decided, before the display refreshes below; on the arrival too,
    // so the first create any client gets on the new map carries its fields
    ReportShownIdentityWorld(player);

    // The EverQuest look's own display (mod-everquest's, dressed in the character's gear), should anything have set another under it
    if (state->LookEverQuestSpellID != 0 && hasByHandLook == false)
        RefreshEverQuestIdentityLookDisplay(player);

    // A look the character still has that the core has stopped showing: when a transform put over it ends (a guise spell cast by hand, cancelled),
    // the core shows a remaining harmless transform again only on a character in no stance or form (Unit::RestoreDisplayId), so a Warrior in its
    // stance stayed in its own body.  The EverQuest look needs none of this: mod-everquest takes its display back itself
    if (wantedIllusionSpellID != 0 && player->getTransForm() == 0)
        if (AuraEffect* illusionEffect = player->GetAuraEffect(wantedIllusionSpellID, EFFECT_0))
            illusionEffect->HandleEffect(player, AURA_EFFECT_HANDLE_SEND_FOR_CLIENT, true);

    // The sprite's weapon and shield, its head and what it wears on it.  A shapeshift form with its own model shows over an illusion out of the RO
    // form (the core's rule for a harmless transform), so the sprite's display isn't forced on it, and the head has no sprite to sit on
    bool isShapeshiftShown = false;
    if (isInForm == false)
    {
        Unit::AuraEffectList const& shapeshiftAuras = player->GetAuraEffectsByType(SPELL_AURA_MOD_SHAPESHIFT);
        if (shapeshiftAuras.empty() == false && player->GetModelForForm(player->GetShapeshiftForm(), shapeshiftAuras.front()->GetId()) != 0)
            isShapeshiftShown = true;
    }
    if (isShapeshiftShown == true)
    {
        RefreshIllusionHead(player, nullptr);
        RefreshIllusionHeadgear(player, nullptr);
    }
    else
        RefreshIllusionDisplay(player);

    // On a ground mount out of Midgard the body wanted may be the job's on its Peco (GetWorldIdentityRagnarokLookSpellID).  While that body is the
    // one showing, the mount's own model isn't shown; under a look put on by hand or a shapeshift form, and for any other look, it is
    bool isPecoShown = false;
    if (wantedIllusionSpellID != 0 && isInForm == false && isShapeshiftShown == false && player->getTransForm() == wantedIllusionSpellID)
    {
        auto illusionIter = IllusionsBySpellID.find(wantedIllusionSpellID);
        isPecoShown = illusionIter != IllusionsBySpellID.end() && illusionIter->second.IsRiding == true;
    }
    RefreshWorldIdentityMount(player, isPecoShown);

    // MW-DEV chunk 18.32 (1832-PLAN W12): the "world identity:" line, mode 1 only and on change (fix batch S2: DEBUG, and the flip applied)
    if (state->Mode == ROWOW_WORLD_IDENTITY_MODE_OUT_OF_COMBAT)
        LogWorldIdentityLook(player, world, worldIdentity, isCombatLookApplied);
}

// ------------------------------------------------------------------ MW-DEV4 29-L O1: the core's look provider (MWIdentityLook.h, PLAN-C8 Rev 1)

namespace
{
    // The identity of a core world the Ability Link pairs, ROWOW_WORLD_IDENTITY_COUNT for any other (it pairs only Azeroth's and Norrath's classes)
    uint8 GetIdentityOfMWWorld(uint8 mwWorld)
    {
        if (mwWorld == MW_WORLD_AZEROTH)
            return ROWOW_WORLD_IDENTITY_WARCRAFT;
        if (mwWorld == MW_WORLD_NORRATH)
            return ROWOW_WORLD_IDENTITY_EVERQUEST;
        return ROWOW_WORLD_IDENTITY_COUNT;
    }

    class ROWOWIdentityLookProvider : public MWIdentityLookProvider
    {
    public:
        bool IsLookHeld(Player* player, uint8 world, uint8& shownWorld, std::string& why) const override
        {
            return ROWOW->IsIdentityLookHeld(player, world, shownWorld, why);
        }

        void ShowIdentity(Player* player, uint8 world, uint32 backstopMs) override
        {
            ROWOW->AssumeIdentityLook(player, world, backstopMs);
        }

        void Restore(Player* player) override
        {
            ROWOW->RestoreIdentityLook(player);
        }
    };
}

void ROWOWMod::RegisterIdentityLookProvider()
{
    static ROWOWIdentityLookProvider provider;
    MWAbilityLink::RegisterLookProvider(&provider, "mod-rowow");
}

bool ROWOWMod::IsAssumedIdentityHeldBack(Player const* player) const
{
    // Nathan's ruling (D1222): a physical battleground or arena shows the character's own body, an astral one doesn't hold the link's look
    Map const* map = player != nullptr ? player->FindMap() : nullptr;
    return map != nullptr && map->IsBattlegroundOrArena() == true && map->IsAstral() == false;
}

bool ROWOWMod::IsIdentityLookHeld(Player* player, uint8 mwWorld, uint8& shownWorld, std::string& why)
{
    // A look put on by hand (a guise, a polymorph) shows neither identity
    if (HasByHandLook(player) == true)
    {
        shownWorld = MW_CLASS_WORLD_NONE;
        why = "a look put on by hand";
        return true;
    }
    uint8 const world = GetWorldOfMap(player->GetMapId());
    uint8 const worldIdentity = GetIdentityOfMWWorld(mwWorld);
    if (world >= ROWOW_WORLD_COUNT)
        why = "a map of no world";
    else if (IsAssumedIdentityHeldBack(player) == true)
        why = "a battleground or arena";
    else if (worldIdentity >= ROWOW_WORLD_IDENTITY_COUNT)
        why = Acore::StringFormat("world {} has no identity to link", uint32(mwWorld));
    else if (char lock = GetWorldIdentityLock(player, world, worldIdentity); lock != ROWOW_WORLD_IDENTITY_LOCK_NONE)
        why = Acore::StringFormat("lock {}", lock);
    else
        return false;
    // What it shows: the look that is on, as the last refresh left it.  A hero or a job sprite is neither of the pair's
    ROWOWWorldIdentityState const* state = GetWorldIdentityState(player);
    if (state->LookEverQuestSpellID != 0)
        shownWorld = MW_WORLD_NORRATH;
    else if (state->ShownIdentity == ROWOW_WORLD_IDENTITY_WARCRAFT || state->ShownIdentity == ROWOW_WORLD_IDENTITY_EVERQUEST)
        shownWorld = MW_WORLD_AZEROTH;
    else
        shownWorld = MW_CLASS_WORLD_NONE;
    return true;
}

void ROWOWMod::AssumeIdentityLook(Player* player, uint8 mwWorld, uint32 backstopInMS)
{
    uint8 const worldIdentity = GetIdentityOfMWWorld(mwWorld);
    if (worldIdentity >= ROWOW_WORLD_IDENTITY_COUNT)
        return;
    ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
    state->AssumedUntilMS = uint64(GameTime::GetGameTimeMS().count()) + backstopInMS;
    if (state->AssumedIdentity == worldIdentity)
        return;
    // The look is made at the end of the player's update (UpdateWorldIdentity), where every look change is: this may run inside Spell::prepare
    state->AssumedIdentity = worldIdentity;
    RequestWorldIdentityLookRefresh(player);
}

void ROWOWMod::RestoreIdentityLook(Player* player)
{
    ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
    if (state->AssumedIdentity >= ROWOW_WORLD_IDENTITY_COUNT)
        return;
    state->AssumedIdentity = ROWOW_WORLD_IDENTITY_COUNT;
    state->AssumedUntilMS = 0;
    RequestWorldIdentityLookRefresh(player);
}

void ROWOWMod::ReportShownIdentityWorld(Player* player)
{
    // MW-DEV4 66g-2 (66g2-PLAN 3.2, 3.5; 66e design E12, Rev 2 S1; Q1 agreed with Lane CoH): the world whose identity the character shows, reporting the
    // look that is ON.  The Ragnarok look is on (its illusion, no look put on by hand over it): Midgard.  Off: back to Azeroth only while the shown world
    // is still Midgard, our own claim; never Norrath (mod-everquest's, which sets 5 and releases only 5: 66f) and never 0 over another module's world.
    // Under rule G3 the look shows only on an RO map, so no per-viewer answer is needed (no OnPlayerGetViewerLookWorld: 3.5)
    if (player == nullptr)
        return;
    ROWOWWorldIdentityState const* state = GetWorldIdentityState(player);
    bool const isRagnarokLookOn = state->LookIllusionSpellID != 0 && state->HasByHandLook == false;
    if (isRagnarokLookOn)
        player->SetShownIdentityWorld(MW_WORLD_MIDGARD);
    else if (player->GetShownIdentityWorld() == MW_WORLD_MIDGARD)
        player->SetShownIdentityWorld(MW_WORLD_AZEROTH);
}

Aura* ROWOWMod::AddWorldIdentityAura(Player* player, uint32 spellID)
{
    // Unit::AddAura by its spell: the overload that also takes a dead target (a look is put back on a character that logs in dead)
    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellID);
    if (spellInfo == nullptr)
        return nullptr;
    // The core's apply runs ROWOW_UnitScript::OnAuraApply, which refreshes the sprite's display before the aura can be hidden below: the
    // headgear is the identity's all the same (RefreshIllusionHeadgear).  Taken for a look put on by hand, the Ragnarok Online character's
    // headgear aura came off and went on again at every change of body, and a client still loading the new body lost it
    ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
    state->LookSpellIDBeingAdded = spellID;
    Aura* aura = player->AddAura(spellInfo, MAX_EFFECT_MASK, player);
    state->LookSpellIDBeingAdded = 0;
    if (aura != nullptr)
        aura->SetClientHidden();
    return aura;
}

void ROWOWMod::UpdateWorldIdentity(Player* player, uint32 diffInMS)
{
    // Once a second: the look kept as the identity wants it, and the client told when anything it shows changed (the world, a choice, a lock)
    if (IsEnabled == false || player == nullptr || player->IsInWorld() == false || player->IsBeingTeleported() == true)
        return;
    ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
    state->CheckTimer += diffInMS;
    // Getting on or off a WoW mount, or from one mount onto another, changes the look at once (a Peco rider's body, the cart, the Peco in a
    // ground mount's place)
    uint32 mountSpellID = GetMountAuraSpellID(player);
    if (state->IsOnMount != player->IsMounted() || state->MountSpellID != mountSpellID)
    {
        state->IsOnMount = player->IsMounted();
        state->MountSpellID = mountSpellID;
        state->CheckTimer = ROWOW_WORLD_IDENTITY_CHECK_TIME_IN_MS;
    }
    // The first update on a map arrived on: the look's display taken back from the core's arrival handling (RefreshWorldIdentityLook), in the
    // same server update, so the clients are never sent the other display
    if (state->IsArrivalCheckPending == true)
    {
        state->IsArrivalCheckPending = false;
        state->CheckTimer = ROWOW_WORLD_IDENTITY_CHECK_TIME_IN_MS;
    }
    // MW-DEV4 29-L O1: an assumed identity the core never ended (its backstop; the core moves it on while the look is wanted)
    if (state->AssumedIdentity < ROWOW_WORLD_IDENTITY_COUNT && uint64(GameTime::GetGameTimeMS().count()) >= state->AssumedUntilMS)
    {
        LOG_WARN("module.ROWOW", "world identity: {} ({}): the identity {} assumed for an Ability Link was never ended; its backstop ends it", player->GetName(),
            player->GetGUID().GetCounter(), WorldIdentityNames[state->AssumedIdentity]);
        RestoreIdentityLook(player);
    }
    // A look the identity had on is gone (the secondary class change's profile swap takes every aura that isn't saved, as a dispel may), or a look
    // put on by hand over it has ended: made right now.  This runs at the end of the player's update, so in the one that took the look (the client
    // never sees the character without it), or at the latest in the next
    if ((state->LookIllusionSpellID != 0 && player->HasAura(state->LookIllusionSpellID) == false)
        || (state->LookEverQuestSpellID != 0 && player->HasAura(state->LookEverQuestSpellID) == false)
        || (state->HasByHandLook == true && HasByHandLook(player) == false))
    {
        state->LookIllusionSpellID = 0;
        state->LookEverQuestSpellID = 0;
        state->HasByHandLook = false;
        state->CheckTimer = ROWOW_WORLD_IDENTITY_CHECK_TIME_IN_MS;
    }
    // MW-DEV chunk 18.32 (D748, 1832-PLAN W13; 1832-DESIGN-CHECK S1): mode 1's combat flip, for every kind of fight (Warcraft's, the RO form's, the CoH
    // form's).  Fighting keeps the hold's time; the look of combat coming or going makes the check due in this same update.  Mode 0 never flips, so
    // nothing is asked (the core's combat hooks, ROWOW_WorldIdentityCombatScript, only make the check due early; this compare decides)
    if (state->Mode == ROWOW_WORLD_IDENTITY_MODE_OUT_OF_COMBAT)
    {
        if (IsWorldIdentityFighting(player) == true)
            state->LastFightMS = uint64(GameTime::GetGameTimeMS().count());
        bool isCombatLookShown = IsWorldIdentityCombatLookShown(player);
        if (isCombatLookShown != state->WasCombatLookShown)
        {
            state->WasCombatLookShown = isCombatLookShown;
            state->CheckTimer = ROWOW_WORLD_IDENTITY_CHECK_TIME_IN_MS;
        }
    }
    if (state->CheckTimer < ROWOW_WORLD_IDENTITY_CHECK_TIME_IN_MS)
        return;
    state->CheckTimer = 0;
    RefreshWorldIdentityLook(player);
    SendWorldIdentityToClient(player, false);
}

void ROWOWMod::SendWorldIdentityToClient(Player* player, bool isForced)
{
    // ROWOWIDENT: "<world the character is in: 0 Azeroth, 1 Norrath, 2 Midgard><tab><the identity shown in Azeroth, in Norrath and in Midgard, a digit
    // each: 0 Warcraft, 1 EverQuest, 2 Ragnarok><tab><nine lock letters, the three identities of Azeroth, then Norrath's, then Midgard's: 0 may be
    // picked, R the Ragnarok identity out of Midgard (MW-DEV chunk G3; C, a Ragnarok Online character, before it), E the character has no EverQuest
    // identity, B not in a battleground or arena, F not in combat
    // (P and W, Midgard Pathfinder's and Wayfarer's, are retired since 18.24c and never reused)><tab><always 0 since 18.24c (was Midgard
    // Worldwalker's; kept so an older client reads the message as before)><tab><the override's mode: 0 Always, 1 only out of combat>".  Sent when
    // asked for (.identity), each time the client's interface has loaded (ROWOW_IdentityServerScript), on every arrival and whenever it changes.
    // MW-DEV4 chunk 18.32b: then <tab><hide other worlds' identities: 1 on, 0 off> (.identity hideothers).
    // The mode field is MW-DEV chunk 18.32's (D748): a client before it reads the first three fields alone (strsplit), so it ignores the fifth; a
    // server before it sends four fields, which a client reads as Always.  The shown digits are the picks, never the combat flip (1832-PLAN Q2):
    // the client knows the mode, and every lock letter is F in combat
    if (player == nullptr || player->GetSession() == nullptr)
        return;
    // With mod-cityofheroes four worlds (Primal Earth the fourth) and four identities (City of Heroes the fourth): sixteen lock letters, each world's
    // four in turn, with H (no City of Heroes hero yet) and O (MW-DEV chunk 18.32: only Warcraft in Primal Earth, while mod-cityofheroes has no form
    // body call; M, the City of Heroes identity in Midgard, is retired and never reused).  A world with no identities (another game's map) is sent
    // as the first number past the worlds told (3 without CoH, as before)
    ROWOWWorldIdentityState* state = GetWorldIdentityState(player);
    uint8 worldCount = HasCityOfHeroes() == true ? ROWOW_WORLD_COUNT : ROWOW_WORLD_COUNT_WITHOUT_COH;
    uint8 worldIdentityCount = HasCityOfHeroes() == true ? ROWOW_WORLD_IDENTITY_COUNT : ROWOW_WORLD_IDENTITY_COUNT_WITHOUT_COH;
    std::string shown;
    std::string locks;
    bool isInCombat = IsInWorldIdentityCombat(player); // MW-DEV chunk 18.32: asked once for every letter (1832-DESIGN-CHECK N6)
    for (uint8 world = 0; world < worldCount; world++)
    {
        shown += char('0' + GetWorldIdentity(player, world));
        for (uint8 worldIdentity = 0; worldIdentity < worldIdentityCount; worldIdentity++)
            locks += GetWorldIdentityChangeLock(player, world, worldIdentity, isInCombat);
    }
    uint8 worldOfMap = GetWorldOfMap(player->GetMapId());
    if (worldOfMap >= worldCount)
        worldOfMap = worldCount;
    // MW-DEV4 chunk 18.32b (D749): a sixth field, the viewer setting (1 hides other worlds' identities, 0 not), which Lane UI's client half reads;
    // a client before it reads five fields and ignores it
    std::string addonMessage = fmt::format("ROWOWIDENT\t{}\t{}\t{}\t0\t{}\t{}", worldOfMap, shown, locks, uint32(state->Mode), state->HideOthers == true ? 1 : 0);
    if (isForced == false && addonMessage == state->SentMessage)
        return;
    state->SentMessage = addonMessage;
    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_ADDON, nullptr, nullptr, addonMessage);
    player->SendDirectMessage(&data);
}

void ROWOWMod::DeleteWorldIdentityRows(ObjectGuid::LowType guid, CharacterDatabaseTransaction trans)
{
    trans->Append("DELETE FROM `mod_rowow_world_identity` WHERE `guid` = {}", guid);
    // MW-DEV chunk 18.32: the override's mode, in the same transaction.  Fix batch (1832-REVIEW M1): only when the table exists (a missing table
    // aborts the server, here on the database thread at the commit)
    if (IsWorldIdentityModeTableReady() == true)
        trans->Append("DELETE FROM `mod_rowow_world_identity_mode` WHERE `guid` = {}", guid);
    // MW-DEV4 chunk 18.32b: the viewer setting, likewise
    if (IsWorldIdentityHideTableReady() == true)
        trans->Append("DELETE FROM `mod_rowow_world_identity_hide` WHERE `guid` = {}", guid);
}

void ROWOWMod::ReadWorldIdentityModeTableStateLocked() const
{
    // MW-DEV chunk 18.32 fix batch (1832-REVIEW M1): whether mod_rowow_world_identity_mode exists, once per process, as ReadCarriedSetCutStateLocked.
    // The first to ask may be the purge of deleted characters (Player::DeleteOldCharacters, inside SetInitialWorldSettings, before OnStartup), else
    // CheckWorldIdentityAtStartup.  Missing: one error line, here, at the start
    WorldIdentityModeTableState = false;
    if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) AS `n` FROM `information_schema`.`tables` WHERE `table_schema` = DATABASE() AND `table_name` = "
        "'mod_rowow_world_identity_mode'"))
        WorldIdentityModeTableState = result->Fetch()[0].Get<uint64>() == 1;
    // MW-DEV4 chunk 18.32b: the viewer setting's table, in the same read (one lock, one moment)
    WorldIdentityHideTableState = false;
    if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) AS `n` FROM `information_schema`.`tables` WHERE `table_schema` = DATABASE() AND `table_name` = "
        "'mod_rowow_world_identity_hide'"))
        WorldIdentityHideTableState = result->Fetch()[0].Get<uint64>() == 1;
    IsWorldIdentityModeTableStateRead = true;
    if (WorldIdentityModeTableState == false)
        LOG_ERROR("module.ROWOW", "ROWOWMod::IsWorldIdentityModeTableReady found no mod_rowow_world_identity_mode table (mod-rowow's "
            "data/sql/db-characters/updates/mod_rowow_world_identity_mode.sql is not applied), so every character's identity mode is Always, a character "
            "delete leaves no mode row to delete, and .identity mode is refused until the file is applied and the server restarted");
    if (WorldIdentityHideTableState == false)
        LOG_ERROR("module.ROWOW", "ROWOWMod::IsWorldIdentityHideTableReady found no mod_rowow_world_identity_hide table (mod-rowow's "
            "data/sql/db-characters/updates/mod_rowow_world_identity_hide.sql is not applied), so no character hides other worlds' identities, a character "
            "delete leaves no row to delete, and .identity hideothers is refused until the file is applied and the server restarted");
}

bool ROWOWMod::IsWorldIdentityHideTableReady() const
{
    std::lock_guard<std::mutex> guard(WorldIdentityModeTableStateMutex);
    if (IsWorldIdentityModeTableStateRead == false)
        ReadWorldIdentityModeTableStateLocked();
    return WorldIdentityHideTableState;
}

bool ROWOWMod::IsWorldIdentityModeTableReady() const
{
    std::lock_guard<std::mutex> guard(WorldIdentityModeTableStateMutex);
    if (IsWorldIdentityModeTableStateRead == false)
        ReadWorldIdentityModeTableStateLocked();
    return WorldIdentityModeTableState;
}

void ROWOWMod::CheckWorldIdentityAtStartup() const
{
    // MW-DEV chunk 18.32 fix batch: OnStartup, before any session.  The mode table's state, read now if nothing read it yet (1832-REVIEW M1), whatever
    // ROWOW.Enabled says (as the carried-set cut's gates); and with mod-cityofheroes, whether its form body call is built in (1832-REVIEW N5), so a
    // deploy can see which state it got
    IsWorldIdentityModeTableReady();
    if (IsEnabled == true && HasCityOfHeroes() == true)
        LOG_INFO("module.ROWOW", "World identity: mod-cityofheroes' form body call (COH_IDENTITY_FORM_BODY_API) is {}", HasCityOfHeroesFormBodyCall() == true ?
            "on: the Warcraft identity may show in Primal Earth" : "off: lock O keeps the Warcraft identity from Primal Earth");
}

void ROWOWMod::ForgetWorldIdentityFight(Player* player)
{
    // MW-DEV chunk 18.32 fix batch (1832-REVIEW N1): LeaveROForm (leaving Midgard, an identity reset): the RO fight is over, so lock F and mode 1's
    // look of combat don't last up to ROWOW_WORLD_IDENTITY_FIGHT_WINDOW_IN_MS into the next world.  Memory only: CustomData.Get (no create, no query)
    if (player == nullptr)
        return;
    if (ROWOWWorldIdentityState* state = player->CustomData.Get<ROWOWWorldIdentityState>(WorldIdentityStateKey))
    {
        state->LastROHitMS = 0;
        state->LastFightMS = 0;
    }
}

void ROWOWMod::DressSpriteCorpse(Corpse* corpse)
{
    // The corpse of a character that died showing an RO job sprite (the Ragnarok identity out of Midgard: an RO death leaves no corpse) is that
    // sprite lying dead: mod-everquest gives a corpse the display its character showed.  A corpse can have no auras, and the sprite's head and
    // headgear are auras' looks, so it lay there headless.  The sprite has no use for the corpse's item fields (the character's own gear, which
    // dresses a character model), so they name the head's and headgear's spells instead, and the client plays those looks on the corpse
    // (CGCorpse_C::PlayItemFieldSpellLooks).  This runs as the corpse is put on its map, after Player::CreateCorpse has filled its fields and before
    // it is saved or sent to anyone, on the owner's own map thread
    if (corpse == nullptr || corpse->GetType() == CORPSE_BONES)
        return;
    Player* owner = ObjectAccessor::FindPlayer(corpse->GetOwnerGUID());
    if (owner == nullptr || owner->IsAlive() == true || owner->GetMap() != corpse->GetMap())
        return;
    if (GetActiveIllusion(owner) == nullptr)
        return;
    uint32 corpseDisplayID = corpse->GetUInt32Value(CORPSE_FIELD_DISPLAY_ID);
    if (corpseDisplayID != owner->GetDisplayId())
    {
        // A character that died on a ground mount shown as its Peco: the display its corpse was given is the one it showed as it died (the body on
        // its Peco), and the body has been the one on foot since the death took it off the mount.  The corpse lies as the body does: on foot
        bool isIllusionDisplay = false;
        for (auto const& illusionBySpellID : IllusionsBySpellID)
            for (auto const& displayIDByKey : illusionBySpellID.second.DisplayIDsByKey)
                if (displayIDByKey.second == corpseDisplayID)
                    isIllusionDisplay = true;
        if (isIllusionDisplay == false)
            return;
        corpse->SetUInt32Value(CORPSE_FIELD_DISPLAY_ID, owner->GetDisplayId());
    }
    for (uint8 slot = 0; slot < EQUIPMENT_SLOT_END; slot++)
        corpse->SetUInt32Value(CORPSE_FIELD_ITEM + slot, 0);
    uint8 nextSlot = 0;
    for (AuraEffect const* auraEffect : owner->GetAuraEffectsByType(SPELL_AURA_DUMMY))
    {
        uint32 spellID = auraEffect->GetId();
        if (HeadSpellIDs.find(spellID) == HeadSpellIDs.end() && HeadgearSpellIDs.find(spellID) == HeadgearSpellIDs.end())
            continue;
        if (nextSlot < EQUIPMENT_SLOT_END)
            corpse->SetUInt32Value(CORPSE_FIELD_ITEM + nextSlot++, spellID);
    }
}

class ROWOW_WorldIdentityWorldObjectScript : public WorldObjectScript
{
public:
    ROWOW_WorldIdentityWorldObjectScript() : WorldObjectScript("ROWOW_WorldIdentityWorldObjectScript", { WORLDOBJECTHOOK_ON_WORLD_OBJECT_SET_MAP }) {}

    void OnWorldObjectSetMap(WorldObject* object, Map* /*map*/) override
    {
        if (ROWOW->IsEnabled == false || object == nullptr || object->GetTypeId() != TYPEID_CORPSE)
            return;
        ROWOW->DressSpriteCorpse(object->ToCorpse());
    }
};

// The who list (Nathan 2026-11-12): a player on an RO map is in Midgard, and shows the RO map it is on, which inside a stitched map (Midgard, a
// dungeon group) is the member's own area under the stitched map's zone (Izlude Town, not Midgard).  In the RO form the primary class is the job
// and the secondary the character's own class.  Norrath and the EverQuest secondary class are mod-everquest's (it leaves a game identity form's
// classes alone).  The world thread, as the who list's cache is rebuilt
class ROWOW_WorldIdentityPlayerScript : public PlayerScript
{
public:
    ROWOW_WorldIdentityPlayerScript() : PlayerScript("ROWOW_WorldIdentityPlayerScript", { PLAYERHOOK_ON_WHO_LIST_INFO }) {}

    void OnPlayerWhoListInfo(Player* player, WhoListWorldInfo& info) override
    {
        if (ROWOW->IsEnabled == false || ROWOW->IsROMap(player->GetMapId()) == false)
            return;
        info.World = WorldNames[ROWOW_WORLD_MIDGARD];
        uint32 zoneID = player->GetZoneId();
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(player->GetAreaId());
        for (uint8 depth = 0; area != nullptr && area->zone != 0 && area->zone != zoneID && depth < 8; depth++)
            area = sAreaTableStore.LookupEntry(area->zone);
        if (area != nullptr && area->zone == zoneID)
            info.ZoneID = area->ID;
        std::string jobName = ROWOW->GetPlayerJobDisplayName(player);
        if (jobName.empty() == false)
        {
            info.IsPrimaryClassTheClass = false;
            info.PrimaryClass = jobName;
            info.IsSecondaryClassTheClass = true;
        }
    }
};

// MW-DEV chunk 18.32 (research 18 R4.6, 1832-PLAN W16, Q9): Warcraft's combat starting or ending makes mode 1's look check due at the end of the
// character's update (UpdateWorldIdentity), which decides.  The owner's map thread (CombatManager).  Memory only: CustomData.Get (no create, no
// query), no aura put on or taken off here, and nothing at all for a character in mode 0
class ROWOW_WorldIdentityCombatScript : public PlayerScript
{
public:
    ROWOW_WorldIdentityCombatScript() : PlayerScript("ROWOW_WorldIdentityCombatScript", { PLAYERHOOK_ON_PLAYER_ENTER_COMBAT, PLAYERHOOK_ON_PLAYER_LEAVE_COMBAT }) {}

    void OnPlayerEnterCombat(Player* player, Unit* /*enemy*/) override
    {
        MakeCheckDue(player);
    }

    void OnPlayerLeaveCombat(Player* player) override
    {
        MakeCheckDue(player);
    }

private:
    static void MakeCheckDue(Player* player)
    {
        if (ROWOW->IsEnabled == false || player == nullptr)
            return;
        ROWOWWorldIdentityState* state = player->CustomData.Get<ROWOWWorldIdentityState>(WorldIdentityStateKey);
        if (state != nullptr && state->Mode == ROWOW_WORLD_IDENTITY_MODE_OUT_OF_COMBAT)
            state->CheckTimer = ROWOW_WORLD_IDENTITY_CHECK_TIME_IN_MS;
    }
};

std::string ROWOWMod::GetJobDisplayName(uint16 jobID) const
{
    // T549: a player never sees rAthena's underscore.  The owner's name of the job's step on a Midgard class line (mw_class_stage.name: "High Mage",
    // not Mage_High), else the job table's with "_" made spaces (a Baby job, Bard and Dancer, Clown and Gypsy, a job on no line).  The registry and
    // the job table are frozen at startup: any thread
    ROWOWJob const* job = GetJob(jobID);
    if (job == nullptr)
        return "";
    if (job->IsBaby == false)
        for (MWClassId const& cls : sMWClassMgr->GetClassIds())
            if (cls.world == MW_WORLD_MIDGARD)
                for (MWClassStage const& stage : sMWClassMgr->GetClassStages(cls))
                    if (stage.StageId == jobID && stage.StageIdFemale == 0 && stage.Name.empty() == false)
                        return stage.Name;
    return GetJobPlainDisplayName(jobID);
}

std::string ROWOWMod::GetJobPlainDisplayName(uint16 jobID) const
{
    ROWOWJob const* job = GetJob(jobID);
    if (job == nullptr)
        return "";
    std::string jobName = job->Name;
    std::replace(jobName.begin(), jobName.end(), '_', ' '); // Lord_Knight as Lord Knight
    return jobName;
}

std::string ROWOWMod::GetPlayerJobDisplayName(Player* player)
{
    if (player == nullptr || IsInROForm(player) == false)
        return "";
    ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    return identity != nullptr ? GetJobDisplayName(identity->JobID) : "";
}

// The unit tooltip (Nathan 2026-11-12): a player in the RO form shows its RO job where WoW's tooltip names its class.  The job travels with the
// player itself, in the core's PLAYER_FIELD_MW_RO_JOB (public, so every client that sees the player has it as it has the class, with no asking),
// and the client reads it with UnitRagnarokJob; the jobs' names come once, at the addon's ".ro sync" (RO_Identity_UnitTooltip.lua)
void ROWOWMod::UpdateJobField(Player* player)
{
    uint32 value = 0;
    if (IsEnabled == true && IsInROForm(player) == true)
        if (ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity"); identity != nullptr && identity->Exists == true)
            value = uint32(identity->JobID) + 1;
    if (player->GetUInt32Value(PLAYER_FIELD_MW_RO_JOB) != value)
        player->SetUInt32Value(PLAYER_FIELD_MW_RO_JOB, value); // Sent to the clients around with the player's next values update
}

void ROWOWMod::SendJobNamesToClient(Player* player)
{
    // "ROWOWJOBNAMES<tab><job ID>:<name>,<job ID>:<name>..." a few at a time, in job order
    std::vector<uint16> jobIDs;
    for (auto const& jobEntry : JobsByID)
        jobIDs.push_back(jobEntry.first);
    std::sort(jobIDs.begin(), jobIDs.end());
    std::string entries;
    uint32 count = 0;
    auto send = [&]()
    {
        if (entries.empty() == true)
            return;
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_ADDON, nullptr, nullptr, "ROWOWJOBNAMES\t" + entries);
        player->SendDirectMessage(&data);
        entries.clear();
        count = 0;
    };
    for (uint16 jobID : jobIDs)
    {
        std::string name = GetJobDisplayName(jobID);
        if (name.empty() == true)
            continue;
        entries += fmt::format("{}{}:{}", entries.empty() == true ? "" : ",", jobID, name);
        if (++count >= ROWOW_JOB_NAMES_PER_MESSAGE)
            send();
    }
    send();
}

// .identity: the client's way to ask for and set the identities (the unit frame's menu, Options > Interface > Display).  Any player's
class ROWOW_WorldIdentityCommandScript : public CommandScript
{
public:
    ROWOW_WorldIdentityCommandScript() : CommandScript("ROWOW_WorldIdentityCommandScript") { }

    Acore::ChatCommands::ChatCommandTable GetCommands() const override
    {
        static Acore::ChatCommands::ChatCommandTable commandTable =
        {
            { "identity", HandleIdentityCommand, SEC_PLAYER, Acore::ChatCommands::Console::No },
        };
        return commandTable;
    }

    static bool HandleIdentityCommand(ChatHandler* handler, Optional<std::string> worldText, Optional<std::string> identityText)
    {
        // ".identity": the ROWOWIDENT message again.  ".identity <world> <identity>": by name (or its start) or number.  MW-DEV chunk 18.32 (D748):
        // ".identity mode" tells the override's mode (a line, and ROWOWIDENT again); ".identity mode <always/combat>" (or its start, or 0/1) sets it.
        // "mode" is read whole, before the world names, so "m" and "mid" are still Midgard (no world's name starts with "mode")
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        // MW-DEV chunk RO-H1b follow-up (H1B-PROOF F-2): with the module off the client's bare ".identity" at every login ends silently, and a pick or
        // mode gets one line, never the core's USAGE lines
        if (ROWOW->IsEnabled == false)
        {
            if (worldText.has_value() == false)
                return true;
            handler->SendSysMessage("Ragnarok Online is off on this realm.");
            handler->SetSentErrorMessage(true);
            return false;
        }
        if (worldText.has_value() == false)
        {
            ROWOW->SendWorldIdentityToClient(player, true);
            return true;
        }
        if (worldText->size() == 4 && IsNameMatch(*worldText, "mode") == true)
        {
            std::string error;
            if (identityText.has_value() == false)
            {
                handler->SendSysMessage(ROWOW->GetWorldIdentityModeText(ROWOW->GetWorldIdentityMode(player)));
                ROWOW->SendWorldIdentityToClient(player, true);
                return true;
            }
            uint8 mode = ROWOW_WORLD_IDENTITY_MODE_COUNT;
            if (IsNameMatch(*identityText, "always") == true || *identityText == "0")
                mode = ROWOW_WORLD_IDENTITY_MODE_ALWAYS;
            else if (IsNameMatch(*identityText, "combat") == true || *identityText == "1")
                mode = ROWOW_WORLD_IDENTITY_MODE_OUT_OF_COMBAT;
            if (ROWOW->SetWorldIdentityMode(player, mode, error) == false)
            {
                handler->SendSysMessage(error);
                ROWOW->SendWorldIdentityToClient(player, true); // The options show what's kept again
            }
            return true;
        }
        // MW-DEV4 chunk 18.32b (D749): ".identity hideothers" tells the viewer setting (a line, and ROWOWIDENT again); ".identity hideothers <on/off>"
        // (or 1/0) sets it.  Read whole, as "mode" (no world's name starts with it)
        if (worldText->size() == 10 && IsNameMatch(*worldText, "hideothers") == true)
        {
            std::string error;
            if (identityText.has_value() == false)
            {
                handler->SendSysMessage(ROWOW->GetWorldIdentityHideOthersText(ROWOW->GetWorldIdentityState(player)->HideOthers));
                ROWOW->SendWorldIdentityToClient(player, true);
                return true;
            }
            // The whole word, any case ("o" would be either)
            bool isOn = *identityText == "1" || (identityText->size() == 2 && IsNameMatch(*identityText, "on") == true);
            bool isOff = *identityText == "0" || (identityText->size() == 3 && IsNameMatch(*identityText, "off") == true);
            bool isHiding = isOn;
            if (isOn == false && isOff == false)
            {
                handler->SendSysMessage("Use .identity hideothers <on/off>.");
                ROWOW->SendWorldIdentityToClient(player, true);
                return true;
            }
            if (ROWOW->SetWorldIdentityHideOthers(player, isHiding, error) == false)
            {
                handler->SendSysMessage(error);
                ROWOW->SendWorldIdentityToClient(player, true); // The option shows what's kept again
                return true;
            }
            handler->SendSysMessage(ROWOW->GetWorldIdentityHideOthersText(isHiding));
            return true;
        }
        uint8 world = ROWOW_WORLD_COUNT;
        uint8 worldIdentity = ROWOW_WORLD_IDENTITY_COUNT;
        // (Primal Earth and City of Heroes only with mod-cityofheroes: SetWorldIdentity refuses them without it)
        for (uint8 i = 0; i < ROWOW_WORLD_COUNT; i++)
            if (IsNameMatch(*worldText, WorldNames[i]) == true || *worldText == std::to_string(i))
                world = i;
        if (identityText.has_value() == true)
            for (uint8 i = 0; i < ROWOW_WORLD_IDENTITY_COUNT; i++)
                if (IsNameMatch(*identityText, WorldIdentityNames[i]) == true || *identityText == std::to_string(i))
                    worldIdentity = i;
        std::string error;
        if (ROWOW->SetWorldIdentity(player, world, worldIdentity, error) == false)
        {
            handler->SendSysMessage(error);
            ROWOW->SendWorldIdentityToClient(player, true); // The menu and the options show what's kept again
        }
        return true; // Answered above (false would add the command's usage lines)
    }
};

void AddROWOWWorldIdentityScripts()
{
    new ROWOW_WorldIdentityCommandScript();
    new ROWOW_WorldIdentityWorldObjectScript();
    new ROWOW_WorldIdentityPlayerScript();
    new ROWOW_WorldIdentityCombatScript(); // MW-DEV chunk 18.32
}
