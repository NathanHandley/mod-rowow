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

// Disabled maps (Nathan 2026-11-27).  `.disable add map` (then `.reload disables`, or a restart) already keeps players out of a map: every way in
// (zone lines, .tele, summons, EverQuest's Gate, RO's Butterfly Wing, Teleport and warps) goes through Player::TeleportTo, which refuses a disabled
// destination.  Nothing took out a player already in one, or one who logs in to one (logged out there, or moved there offline by .tele), since
// logging in never checks the disables.  This does: each player's map is checked every few seconds, and one standing in a disabled map is taken to
// its world's safe zone, or the next world's when that one is missing or disabled too (EverQuest, then WoW, then Ragnarok Online, the player's own
// world first), and to its home as a last resort.  Those who may enter disabled maps (RBAC_PERM_SKIP_CHECK_DISABLE_MAP, as TeleportTo) are left.
//
// This lives in mod-rowow, which knows all three worlds (RO's maps, Norrath's through mod-everquest, and the RO content a client may lack), but it
// has its own switch and works with ROWOW.Enabled off too.  Its settings are in rowow.conf (ROWOW.DisabledMap.*), read at startup.

#include "AccountMgr.h"
#include "Chat.h"
#include "Config.h"
#include "DBCStores.h"
#include "DisableMgr.h"
#include "Log.h"
#include "MapMgr.h"
#include "Player.h"
#include "RBAC.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "Tokenize.h"
#include "WorldSession.h"

#include "ROWOW.h"

#include <array>
#include <string>
#include <utility>
#include <vector>

namespace
{
    enum ROWOWDisabledMapWorld : uint8
    {
        ROWOW_DISABLED_MAP_WORLD_EVERQUEST = 0,
        ROWOW_DISABLED_MAP_WORLD_WOW,
        ROWOW_DISABLED_MAP_WORLD_RAGNAROK,
        ROWOW_DISABLED_MAP_WORLD_COUNT
    };

    struct ROWOWSafeZone
    {
        bool IsSet = false;
        uint32 MapID = 0;
        float X = 0.0f;
        float Y = 0.0f;
        float Z = 0.0f;
        float O = 0.0f;
    };

    struct ROWOWDisabledMapConfig
    {
        bool IsEnabled = true;
        uint32 CheckIntervalInMS = 2000;
        std::array<ROWOWSafeZone, ROWOW_DISABLED_MAP_WORLD_COUNT> SafeZones;
    };

    // Loaded once at startup, before any player is in the world, and only read after (the map update threads read it lock-free)
    ROWOWDisabledMapConfig DisabledMapConfig;

    char const* const DisabledMapWorldNames[ROWOW_DISABLED_MAP_WORLD_COUNT] = { "EverQuest", "WoW", "Ragnarok" };

    // The defaults, "map x y z orientation":
    //   EverQuest: East Commonlands
    //   WoW: The Barrens (area 17), by the Crossroads
    //   Ragnarok Online: Prontera (zone 10953, area 10000)
    char const* const DisabledMapDefaultSafeZones[ROWOW_DISABLED_MAP_WORLD_COUNT] =
    {
        "774 -315.57 247.207 -1.20227 0",
        "1 943.8553 -2508.1083 211.24648 2.627098",
        "2453 -775.5651 -2092.5898 -0.20981227 0"
    };

    // A player's check timer, kept on the player
    struct ROWOWDisabledMapState : public DataMap::Base
    {
        uint32 TimeSinceCheckInMS = 0;
        uint32 RetryDelayInMS = 0; // After a relocation that found nowhere to go, the next try waits this long (no error every check)
    };
    char const* const DisabledMapStateKey = "ROWOWDisabledMapState";

    ROWOWSafeZone ParseSafeZone(std::string const& optionName, std::string const& text)
    {
        ROWOWSafeZone safeZone;
        std::vector<std::string_view> tokens = Acore::Tokenize(text, ' ', false);
        if (tokens.size() != 5)
        {
            LOG_ERROR("module.ROWOW", "{} is '{}', which isn't 'map x y z orientation': that world has no safe zone", optionName, text);
            return safeZone;
        }
        Optional<uint32> mapID = Acore::StringTo<uint32>(tokens[0]);
        Optional<float> x = Acore::StringTo<float>(tokens[1]);
        Optional<float> y = Acore::StringTo<float>(tokens[2]);
        Optional<float> z = Acore::StringTo<float>(tokens[3]);
        Optional<float> o = Acore::StringTo<float>(tokens[4]);
        if (!mapID || !x || !y || !z || !o)
        {
            LOG_ERROR("module.ROWOW", "{} is '{}', which isn't 'map x y z orientation': that world has no safe zone", optionName, text);
            return safeZone;
        }
        safeZone.IsSet = true;
        safeZone.MapID = *mapID;
        safeZone.X = *x;
        safeZone.Y = *y;
        safeZone.Z = *z;
        safeZone.O = *o;
        return safeZone;
    }

    void LoadDisabledMapConfig()
    {
        DisabledMapConfig.IsEnabled = sConfigMgr->GetOption<bool>("ROWOW.DisabledMap.Relocate", true);
        DisabledMapConfig.CheckIntervalInMS = std::max<uint32>(250, sConfigMgr->GetOption<uint32>("ROWOW.DisabledMap.CheckIntervalInMS", 2000));
        for (uint8 world = 0; world < ROWOW_DISABLED_MAP_WORLD_COUNT; ++world)
        {
            std::string optionName = std::string("ROWOW.DisabledMap.SafeZone.") + DisabledMapWorldNames[world];
            DisabledMapConfig.SafeZones[world] = ParseSafeZone(optionName, sConfigMgr->GetOption<std::string>(optionName, DisabledMapDefaultSafeZones[world]));
        }
    }

    ROWOWDisabledMapWorld GetMapWorld(uint32 mapID)
    {
        if (ROWOW->IsROMap(mapID) == true)
            return ROWOW_DISABLED_MAP_WORLD_RAGNAROK;
        if (ROWOW->IsNorrathMap(mapID) == true)
            return ROWOW_DISABLED_MAP_WORLD_EVERQUEST;
        return ROWOW_DISABLED_MAP_WORLD_WOW;
    }

    bool IsMapDisabledForPlayer(Player* player, uint32 mapID)
    {
        // The disables table is data, by the physical map: an astral twin of a disabled map is disabled too (DataMapId; SHARED.md section 12)
        return sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, ROWOWMod::DataMapId(mapID), player) == true;
    }

    // Whether the player can be put at this spot: a real map and spot, its client can go there, and it isn't disabled too
    bool IsDestinationUsable(Player* player, uint32 mapID, float x, float y, float z, float o)
    {
        MapEntry const* mapEntry = sMapStore.LookupEntry(mapID);
        if (mapEntry == nullptr || MapMgr::IsValidMapCoord(mapID, x, y, z, o) == false)
            return false;
        if (mapEntry->Instanceable() == true || player->GetSession()->Expansion() < mapEntry->Expansion())
            return false;
        if (IsMapDisabledForPlayer(player, mapID) == true)
            return false;
        // A client without Ragnarok Online's content can't be in the RO world (ROWOW_Content.cpp would only send it out again)
        if (ROWOW->IsROMap(mapID) == true && ROWOW->HasRagnarokContent(player) == false)
            return false;
        return true;
    }

    // Where the player may be taken, best first: its own world's safe zone, the other worlds' in order, then its home.  Only the ones that pass
    // IsDestinationUsable; a teleport hook (EverQuest's expansion and key checks, RO's content check) may still turn one down
    std::vector<std::pair<ROWOWSafeZone, std::string>> GetRelocationDestinations(Player* player)
    {
        std::vector<std::pair<ROWOWSafeZone, std::string>> destinations;
        ROWOWDisabledMapWorld ownWorld = GetMapWorld(player->GetMapId());
        std::vector<uint8> order = { uint8(ownWorld) };
        for (uint8 world = 0; world < ROWOW_DISABLED_MAP_WORLD_COUNT; ++world)
            if (world != ownWorld)
                order.push_back(world);
        for (uint8 world : order)
        {
            ROWOWSafeZone const& safeZone = DisabledMapConfig.SafeZones[world];
            if (safeZone.IsSet == true && IsDestinationUsable(player, safeZone.MapID, safeZone.X, safeZone.Y, safeZone.Z, safeZone.O) == true)
                destinations.emplace_back(safeZone, std::string(DisabledMapWorldNames[world]) + " safe zone");
        }
        if (IsDestinationUsable(player, player->m_homebindMapId, player->m_homebindX, player->m_homebindY, player->m_homebindZ, player->GetOrientation()) == true)
        {
            ROWOWSafeZone home;
            home.IsSet = true;
            home.MapID = player->m_homebindMapId;
            home.X = player->m_homebindX;
            home.Y = player->m_homebindY;
            home.Z = player->m_homebindZ;
            home.O = player->GetOrientation();
            destinations.emplace_back(home, "home");
        }
        return destinations;
    }

    // True when the player is on its way out
    bool RelocateOutOfDisabledMap(Player* player)
    {
        uint32 fromMapID = player->GetMapId();
        std::vector<std::pair<ROWOWSafeZone, std::string>> destinations = GetRelocationDestinations(player);
        if (destinations.empty() == true)
        {
            LOG_ERROR("module.ROWOW", "{} (GUID {}) is on disabled map {}, but no safe zone (nor its home) can take it: left there", player->GetName(),
                player->GetGUID().GetCounter(), fromMapID);
            return false;
        }

        // A dead player's body would stay behind in a map it can't go back to, so it comes back to life first
        if (player->IsAlive() == false)
        {
            if (player->getDeathState() == DeathState::JustDied)
                player->KillPlayer();
            player->ResurrectPlayer(0.5f);
            player->SpawnCorpseBones();
        }

        for (auto const& [destination, name] : destinations)
        {
            // A hook that sends the player somewhere else itself (EverQuest's reroute into a private copy) answers false too, but the player is then
            // being teleported
            if (player->TeleportTo(destination.MapID, destination.X, destination.Y, destination.Z, destination.O) == false && player->IsBeingTeleported() == false)
            {
                LOG_INFO("module.ROWOW", "{} (GUID {}) on disabled map {} was turned away from the {} (map {})", player->GetName(), player->GetGUID().GetCounter(),
                    fromMapID, name, destination.MapID);
                continue;
            }
            LOG_INFO("module.ROWOW", "{} (GUID {}) is on disabled map {}: taken to the {} (map {}, {}, {}, {})", player->GetName(), player->GetGUID().GetCounter(),
                fromMapID, name, destination.MapID, destination.X, destination.Y, destination.Z);
            ChatHandler(player->GetSession()).SendSysMessage("This area has been closed, so you have been taken to safety.");
            return true;
        }
        LOG_ERROR("module.ROWOW", "{} (GUID {}) is on disabled map {}, and every safe zone (and its home) turned it away: left there", player->GetName(),
            player->GetGUID().GetCounter(), fromMapID);
        return false;
    }
}

class ROWOW_DisabledMapWorldScript : public WorldScript
{
public:
    ROWOW_DisabledMapWorldScript() : WorldScript("ROWOW_DisabledMapWorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD }) {}

    void OnAfterConfigLoad(bool reload) override
    {
        // Read lock-free by the map update threads, so only at startup (as the rest of ROWOW's settings)
        if (reload == true)
            return;
        LoadDisabledMapConfig();
    }
};

class ROWOW_DisabledMapPlayerScript : public PlayerScript
{
public:
    ROWOW_DisabledMapPlayerScript() : PlayerScript("ROWOW_DisabledMapPlayerScript", { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_UPDATE }) {}

    void OnPlayerLogin(Player* player) override
    {
        // Checked at the first update after logging in, rather than after a whole interval
        if (player == nullptr)
            return;
        player->CustomData.GetDefault<ROWOWDisabledMapState>(DisabledMapStateKey)->TimeSinceCheckInMS = DisabledMapConfig.CheckIntervalInMS;
    }

    void OnPlayerUpdate(Player* player, uint32 p_time) override
    {
        if (DisabledMapConfig.IsEnabled == false || player == nullptr || player->GetSession() == nullptr)
            return;
        ROWOWDisabledMapState* state = player->CustomData.GetDefault<ROWOWDisabledMapState>(DisabledMapStateKey);
        if (state->RetryDelayInMS > 0)
        {
            state->RetryDelayInMS = state->RetryDelayInMS > p_time ? state->RetryDelayInMS - p_time : 0;
            return;
        }
        state->TimeSinceCheckInMS += p_time;
        if (state->TimeSinceCheckInMS < DisabledMapConfig.CheckIntervalInMS)
            return;
        if (player->IsInWorld() == false || player->IsBeingTeleported() == true || player->GetSession()->PlayerLoading() == true)
            return;
        state->TimeSinceCheckInMS = 0;
        if (player->GetSession()->HasPermission(rbac::RBAC_PERM_SKIP_CHECK_DISABLE_MAP) == true)
            return;
        if (IsMapDisabledForPlayer(player, player->GetMapId()) == false)
            return;
        if (RelocateOutOfDisabledMap(player) == false)
            state->RetryDelayInMS = 60 * IN_MILLISECONDS;
    }
};

void AddROWOWDisabledMapScripts()
{
    new ROWOW_DisabledMapWorldScript();
    new ROWOW_DisabledMapPlayerScript();
}
