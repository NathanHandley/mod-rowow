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

#include "MWStandby.h"
#include "MWClasses.h"
#include "MWMetaMgr.h"
#include "MWCreateBlock.h"
#include "MWCharacterService.h"
#include "MWSelfTest.h"
#include "Config.h"
#include "MWCurrencies.h"
#include "MWWorldTeleport.h"
#include "Bag.h"
#include "Chat.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include "Map.h"
#include "MapMgr.h"
#include "MapWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QueryResult.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Tokenize.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "ROWOW.h"
#include "ROWOW_JobMapIDs.h"
#include "ROWOW_Script.h"

using namespace std;

// RO identity: one per character, made on its first entry into the RO world (a level 1 Novice at the training ground, as rAthena makes
// a new pre-renewal character).  In the RO world the character is in the identity's form: the job's look in the character's gender,
// the identity's level, HP, SP and zeny, and the form's own spells and action bars.  Leaving the RO world puts the character back.
// The character row (characters) always keeps the character's own level, experience, money, health and powers: while in the form,
// the save hook writes those in place of the form's, and the identity's values to mod_rowow_identity in the same transaction

namespace
{
    // rAthena's pre-renewal jobs: their IDs (e_job in mmo.hpp) and names (the job database's keys)
    struct ROWOWJobName
    {
        uint16 JobID;
        char const* Name;
        char const* ItemJobName; // The item_db Jobs name it uses items as (a transcendent job its first or second job's)
    };

    ROWOWJobName const PreRenewalJobNames[] =
    {
        { 0, "Novice", "Novice" }, { 1, "Swordman", "Swordman" }, { 2, "Mage", "Mage" }, { 3, "Archer", "Archer" },
        { 4, "Acolyte", "Acolyte" }, { 5, "Merchant", "Merchant" }, { 6, "Thief", "Thief" }, { 7, "Knight", "Knight" },
        { 8, "Priest", "Priest" }, { 9, "Wizard", "Wizard" }, { 10, "Blacksmith", "Blacksmith" }, { 11, "Hunter", "Hunter" },
        { 12, "Assassin", "Assassin" }, { 14, "Crusader", "Crusader" }, { 15, "Monk", "Monk" }, { 16, "Sage", "Sage" },
        { 17, "Rogue", "Rogue" }, { 18, "Alchemist", "Alchemist" }, { 19, "Bard", "BardDancer" }, { 20, "Dancer", "BardDancer" },
        { 23, "Super_Novice", "SuperNovice" }, { 24, "Gunslinger", "Gunslinger" }, { 25, "Ninja", "Ninja" },
        { 4001, "Novice_High", "Novice" }, { 4002, "Swordman_High", "Swordman" }, { 4003, "Mage_High", "Mage" },
        { 4004, "Archer_High", "Archer" }, { 4005, "Acolyte_High", "Acolyte" }, { 4006, "Merchant_High", "Merchant" },
        { 4007, "Thief_High", "Thief" }, { 4008, "Lord_Knight", "Knight" }, { 4009, "High_Priest", "Priest" },
        { 4010, "High_Wizard", "Wizard" }, { 4011, "Whitesmith", "Blacksmith" }, { 4012, "Sniper", "Hunter" },
        { 4013, "Assassin_Cross", "Assassin" }, { 4015, "Paladin", "Crusader" }, { 4016, "Champion", "Monk" },
        { 4017, "Professor", "Sage" }, { 4018, "Stalker", "Rogue" }, { 4019, "Creator", "Alchemist" }, { 4020, "Clown", "BardDancer" },
        { 4021, "Gypsy", "BardDancer" }, { 4046, "Taekwon", "Taekwon" }, { 4047, "Star_Gladiator", "StarGladiator" },
        { 4049, "Soul_Linker", "SoulLinker" }, { 4023, "Baby", "Novice" }, { 4024, "Baby_Swordman", "Swordman" }, { 4025, "Baby_Mage", "Mage" },
        { 4026, "Baby_Archer", "Archer" }, { 4027, "Baby_Acolyte", "Acolyte" }, { 4028, "Baby_Merchant", "Merchant" }, { 4029, "Baby_Thief", "Thief" },
        { 4030, "Baby_Knight", "Knight" }, { 4031, "Baby_Priest", "Priest" }, { 4032, "Baby_Wizard", "Wizard" }, { 4033, "Baby_Blacksmith", "Blacksmith" },
        { 4034, "Baby_Hunter", "Hunter" }, { 4035, "Baby_Assassin", "Assassin" }, { 4037, "Baby_Crusader", "Crusader" }, { 4038, "Baby_Monk", "Monk" },
        { 4039, "Baby_Sage", "Sage" }, { 4040, "Baby_Rogue", "Rogue" }, { 4041, "Baby_Alchemist", "Alchemist" }, { 4042, "Baby_Bard", "BardDancer" },
        { 4043, "Baby_Dancer", "BardDancer" }, { 4045, "Super_Baby", "SuperNovice" },
    };

    // Each Baby job's normal job (pc_mapid2jobid of its class_ less JOBL_BABY).  A Baby has its job's look, items, skills and data, but is
    // small, has a lower stat cap (max_baby_parameter) and makes potions and weapons less often
    std::pair<uint16, uint16> const BabyJobNormalJobIDs[] =
    {
        { 4023, 0 }, { 4024, 1 }, { 4025, 2 }, { 4026, 3 }, { 4027, 4 }, { 4028, 5 }, { 4029, 6 }, { 4030, 7 }, { 4031, 8 }, { 4032, 9 }, { 4033, 10 },
        { 4034, 11 }, { 4035, 12 }, { 4037, 14 }, { 4038, 15 }, { 4039, 16 }, { 4040, 17 }, { 4041, 18 }, { 4042, 19 }, { 4043, 20 }, { 4045, 23 },
    };

    // Each second job's first job, as a normal job (rAthena's MAPID_FIRSTMASK of a JOBL_2 job; the Super Novice is a Novice of its own)
    std::pair<uint16, uint16> const SecondJobFirstJobIDs[] =
    {
        { 7, 1 }, { 14, 1 }, { 8, 4 }, { 15, 4 }, { 9, 2 }, { 16, 2 }, { 10, 5 }, { 18, 5 }, { 11, 3 }, { 19, 3 }, { 20, 3 }, { 12, 6 }, { 17, 6 },
        { 4008, 1 }, { 4015, 1 }, { 4009, 4 }, { 4016, 4 }, { 4010, 2 }, { 4017, 2 }, { 4011, 5 }, { 4019, 5 }, { 4012, 3 }, { 4020, 3 }, { 4021, 3 },
        { 4013, 6 }, { 4018, 6 }, { 4047, 4046 }, { 4049, 4046 },
    };

    std::string ToLower(std::string text)
    {
        for (char& curChar : text)
            curChar = char(tolower((unsigned char)curChar));
        return text;
    }

    // "Level=1,Hp=40;Level=2,Hp=45;..." into values by level (index is the level less 1)
    template<typename T>
    void ReadValuesByLevel(std::string const& cell, char const* valueName, std::vector<T>& valuesOut)
    {
        for (auto const& entry : ROWOWDataTable::ParseMapList(cell))
        {
            uint32 level = 0;
            T value = 0;
            bool hasValue = false;
            for (auto const& field : entry)
            {
                if (field.first == "Level")
                    level = uint32(strtoul(field.second.c_str(), nullptr, 10));
                else if (field.first == valueName)
                {
                    value = T(strtoull(field.second.c_str(), nullptr, 10));
                    hasValue = true;
                }
            }
            if (level == 0 || hasValue == false)
                continue;
            if (valuesOut.size() < level)
                valuesOut.resize(level, 0);
            valuesOut[level - 1] = value;
        }
    }

    // The positions are kept as a map (-1 for none) and its coordinates
    void ReadPosition(Field* fields, uint32 firstFieldIndex, ROWOWPosition& positionOut)
    {
        int32 mapID = fields[firstFieldIndex].Get<int32>();
        positionOut.IsSet = mapID >= 0;
        positionOut.MapID = mapID >= 0 ? uint32(mapID) : 0;
        positionOut.X = fields[firstFieldIndex + 1].Get<float>();
        positionOut.Y = fields[firstFieldIndex + 2].Get<float>();
        positionOut.Z = fields[firstFieldIndex + 3].Get<float>();
        positionOut.O = fields[firstFieldIndex + 4].Get<float>();
    }

    int32 GetPositionMapValue(ROWOWPosition const& position)
    {
        return position.IsSet == true ? int32(position.MapID) : -1;
    }

    // MW-DEV stage 6 chunk 6.4b (the core holds a talent's last points when its build is over its class's allowance, Player::UpdateHeldTalents): a
    // talent rank spell the form hid comes back only while it is still the rank in effect (Player::HasTalentInEffect); any other spell as before.
    // The player's own thread (its map thread), the player's own state
    bool IsHiddenSpellShownAgain(Player* player, uint32 spellID)
    {
        return GetTalentSpellPos(spellID) == nullptr || player->HasTalentInEffect(spellID, player->GetActiveSpec()) == true;
    }

    void SendQuietSpellChange(Player* player, uint32 spellID, bool isLearned)
    {
        // The 1 after the stock fields keeps the client quiet about it (MergedWorldClient's Packet_SMSG_LEARNED_SPELL/REMOVED_SPELL)
        if (isLearned == true)
        {
            WorldPacket data(SMSG_LEARNED_SPELL, 4 + 2 + 1);
            data << uint32(spellID);
            data << uint16(0);
            data << uint8(1);
            player->SendDirectMessage(&data);
        }
        else
        {
            WorldPacket data(SMSG_REMOVED_SPELL, 4 + 1);
            data << uint32(spellID);
            data << uint8(1);
            player->SendDirectMessage(&data);
        }
    }

    // Takes off every aura that isn't passive and is good for the player (buffs, mounts, forms, illusions), but not those the keep
    // test keeps.  Bad ones run out on their own
    template<typename KeepTest>
    void RemovePositiveAuras(Player* player, KeepTest keepTest)
    {
        std::vector<uint32> spellIDsToRemove;
        for (auto const& appliedAura : player->GetAppliedAuras())
        {
            Aura const* aura = appliedAura.second->GetBase();
            if (aura->IsPassive() == true || appliedAura.second->IsPositive() == false || keepTest(aura->GetId()) == true)
                continue;
            if (MWMetaMechanics::IsMechanicSpell(aura->GetId()) == true) // MW-DEV4 36-X10 (D1708): the Meta mechanics' auras stay through the form's entry and leave
                continue;
            if (aura->IsClientHidden() == true) // An identity's look (RefreshWorldIdentityLook keeps it right), not a buff
                continue;
            spellIDsToRemove.push_back(aura->GetId());
        }
        for (uint32 spellID : spellIDsToRemove)
            player->RemoveAurasDueToSpell(spellID);
    }

    bool IsCarriedBagSlot(uint8 bag, uint8 slot)
    {
        return bag == INVENTORY_SLOT_BAG_0 && slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_BAG_END;
    }
}

void ROWOWMod::LoadIdentityData()
{
    JobsByID.clear();
    StatusPointsByBaseLevel.clear();
    MapIDsByMapName.clear();
    MapNamesByMapID.clear();
    MapAliasNames.clear();
    MapPartsByMapName.clear();
    MapPartsByMapKey.clear();
    MapPartIndexesByMapID.clear();
    MapPartsByMapID.clear();
    ItemTemplateIDsByItemID.clear();
    ItemTemplateIDs.clear();
    StartMapID = 0;
    StartItems.clear();
    StartZeny = 0;
    StartBagItemTemplateID = 0;
    if (IsEnabled == false)
        return;

    // The jobs, with the values the job database has for each (rows are in rAthena's load order, so a later one wins, as in rAthena)
    std::unordered_map<std::string, uint16> jobIDsByName;
    for (ROWOWJobName const& jobName : PreRenewalJobNames)
    {
        ROWOWJob& job = JobsByID[jobName.JobID];
        job.JobID = jobName.JobID;
        job.Name = jobName.Name;
        job.IsUpper = jobName.JobID >= ROWOW_JOB_UPPER_START && jobName.JobID <= ROWOW_JOB_UPPER_END;
        for (int32 itemJobIndex = 0; itemJobIndex < ROWOW_ITEM_JOB_COUNT; itemJobIndex++)
            if (strcmp(ROWOWItemJobNames[itemJobIndex], jobName.ItemJobName) == 0)
                job.ItemJobIndex = itemJobIndex;
        job.NormalJobID = job.JobID;
        job.IllusionJobKey = ToLower(job.Name);
        if (job.IllusionJobKey.size() > 5 && job.IllusionJobKey.compare(job.IllusionJobKey.size() - 5, 5, "_high") == 0
            && HasIllusionJobKey(job.IllusionJobKey) == false)
        {
            // Transcendent first jobs are their first job's body in cloth palette 1 (the converter's novice_high and others, as the client draws
            // them); a world database built before those were has only the first job's look
            job.IllusionJobKey.resize(job.IllusionJobKey.size() - 5);
        }
        jobIDsByName[GetJobNameKey(job.Name)] = job.JobID;
    }
    for (auto const& secondJobFirstJobID : SecondJobFirstJobIDs)
        JobsByID[secondJobFirstJobID.first].FirstJobID = secondJobFirstJobID.second;
    for (auto const& babyJobNormalJobID : BabyJobNormalJobIDs)
    {
        // A Baby job looks like its job and is in the same line (a Baby_Knight's first job is the Swordman, as a normal job)
        ROWOWJob& job = JobsByID[babyJobNormalJobID.first];
        ROWOWJob const& normalJob = JobsByID[babyJobNormalJobID.second];
        job.IsBaby = true;
        job.NormalJobID = normalJob.JobID;
        job.IllusionJobKey = normalJob.IllusionJobKey;
        job.FirstJobID = normalJob.FirstJobID;
    }
    if (ROWOWDataTable const* jobTable = GetDataTable(ROWOW_DATA_TABLE_JOB))
    {
        int32 jobsColumnIndex = jobTable->GetColumnIndex("Jobs");
        int32 maxBaseLevelColumnIndex = jobTable->GetColumnIndex("MaxBaseLevel");
        int32 maxJobLevelColumnIndex = jobTable->GetColumnIndex("MaxJobLevel");
        int32 baseHPColumnIndex = jobTable->GetColumnIndex("BaseHp");
        int32 baseSPColumnIndex = jobTable->GetColumnIndex("BaseSp");
        int32 baseExpColumnIndex = jobTable->GetColumnIndex("BaseExp");
        int32 jobExpColumnIndex = jobTable->GetColumnIndex("JobExp");
        for (size_t rowIndex = 0; rowIndex < jobTable->Rows.size(); rowIndex++)
        {
            for (auto const& jobField : ROWOWDataTable::ParseMap(jobTable->GetCell(rowIndex, jobsColumnIndex)))
            {
                auto jobIDIter = jobIDsByName.find(GetJobNameKey(jobField.first));
                if (jobIDIter == jobIDsByName.end() || jobField.second != "true")
                    continue;
                ROWOWJob& job = JobsByID[jobIDIter->second];
                job.MaxBaseLevel = uint32(jobTable->GetInt(rowIndex, maxBaseLevelColumnIndex, job.MaxBaseLevel));
                job.MaxJobLevel = uint32(jobTable->GetInt(rowIndex, maxJobLevelColumnIndex, job.MaxJobLevel));
                ReadValuesByLevel(jobTable->GetCell(rowIndex, baseHPColumnIndex), "Hp", job.BaseHPByLevel);
                ReadValuesByLevel(jobTable->GetCell(rowIndex, baseSPColumnIndex), "Sp", job.BaseSPByLevel);
                ReadValuesByLevel(jobTable->GetCell(rowIndex, baseExpColumnIndex), "Exp", job.BaseExpByLevel);
                ReadValuesByLevel(jobTable->GetCell(rowIndex, jobExpColumnIndex), "Exp", job.JobExpByLevel);
            }
        }
    }
    else
        LOG_ERROR("module.ROWOW", "ROWOWMod::LoadIdentityData found no {} table, so RO identities have 1 HP and SP", ROWOW_DATA_TABLE_JOB);

    // Status points by base level
    if (ROWOWDataTable const* statPointTable = GetDataTable(ROWOW_DATA_TABLE_STATPOINT))
    {
        int32 levelColumnIndex = statPointTable->GetColumnIndex("Level");
        int32 pointsColumnIndex = statPointTable->GetColumnIndex("Points");
        for (size_t rowIndex = 0; rowIndex < statPointTable->Rows.size(); rowIndex++)
            StatusPointsByBaseLevel[uint32(statPointTable->GetInt(rowIndex, levelColumnIndex, 0))] = uint32(statPointTable->GetInt(rowIndex, pointsColumnIndex, 0));
    }

    // RO map names and RO items (the converter creates these tables, so they may not exist yet)
    QueryResult tableResult = WorldDatabase.Query("SELECT `table_name` FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name IN ('mod_rowow_map_name', 'mod_rowow_item')");
    std::unordered_set<std::string> tableNames;
    if (tableResult)
    {
        do
        {
            tableNames.insert(tableResult->Fetch()[0].Get<std::string>());
        } while (tableResult->NextRow());
    }
    if (tableNames.find("mod_rowow_map_name") != tableNames.end())
    {
        // A map's own name (not one of rAthena's aliases for it) is the one the warp lists show.  A map stitched into a bigger one (RoMapMerges)
        // is a name of the bigger map, with its cells' offset there, its own size and the map it was (columns an older conversion doesn't have read 0)
        auto getColumn = [](char const* columnName)
        {
            bool hasColumn = WorldDatabase.Query("SELECT 1 FROM information_schema.columns WHERE table_schema = DATABASE() AND table_name = 'mod_rowow_map_name' AND column_name = '{}'",
                columnName) != nullptr;
            return hasColumn == true ? std::string("`") + columnName + "`" : std::string("0");
        };
        std::string partColumns = getColumn("CellOffsetX") + ", " + getColumn("CellOffsetY") + ", " + getColumn("CellWidth") + ", " + getColumn("CellHeight") + ", " +
            getColumn("FormerMapID");
        // A part's own name is its row that isn't an alias and has a size (prt_fild08); rAthena's other names for it (prt_fild08a) are aliases with its
        // offsets, and the stitched map's own row (no size) names the stitched map.  An older conversion made every name of a part an alias
        std::unordered_set<std::string> partOwnNames;
        if (QueryResult result = WorldDatabase.Query("SELECT `MapName`, `MapID`, {}, {} FROM `mod_rowow_map_name`", getColumn("IsAlias"), partColumns))
        {
            do
            {
                Field* fields = result->Fetch();
                std::string mapName = ToLower(fields[0].Get<std::string>());
                uint32 mapID = fields[1].Get<uint32>();
                bool isAlias = fields[2].Get<uint32>() != 0;
                ROWOWMapPart part;
                part.MapID = mapID;
                part.CellOffsetX = fields[3].Get<int32>();
                part.CellOffsetY = fields[4].Get<int32>();
                part.CellWidth = fields[5].Get<int32>();
                part.CellHeight = fields[6].Get<int32>();
                part.FormerMapID = fields[7].Get<uint32>();
                part.Name = mapName;
                MapIDsByMapName[mapName] = mapID;
                if (isAlias == true)
                    MapAliasNames.insert(mapName);
                if (isAlias == false && part.HasArea() == false)
                    MapNamesByMapID[mapID] = mapName; // A part's own name is the part's (GetMapNameAt), not the stitched map's
                if (part.CellOffsetX != 0 || part.CellOffsetY != 0 || part.HasArea() == true || part.FormerMapID != 0)
                {
                    MapPartsByMapName[mapName] = part;
                    if (isAlias == false && part.HasArea() == true)
                        partOwnNames.insert(mapName);
                }
            } while (result->NextRow());
        }

        // Each stitched map's parts, the names of one part (its own and rAthena's aliases, prt_fild08a) being one part by its offset: the part is its
        // own name's row, or with none (an older conversion) the shortest name's, its size and former map from any of its rows
        std::map<std::pair<uint32, std::pair<int32, int32>>, ROWOWMapPart> partsByOffset;
        for (auto const& partByName : MapPartsByMapName)
        {
            ROWOWMapPart const& part = partByName.second;
            auto partEmplace = partsByOffset.emplace(std::make_pair(part.MapID, std::make_pair(part.CellOffsetX, part.CellOffsetY)), part);
            if (partEmplace.second == true)
                continue;
            ROWOWMapPart& groupPart = partEmplace.first->second;
            bool isOwnName = partOwnNames.count(part.Name) != 0;
            bool isGroupOwnName = partOwnNames.count(groupPart.Name) != 0;
            bool isShorter = part.Name.size() < groupPart.Name.size() || (part.Name.size() == groupPart.Name.size() && part.Name < groupPart.Name);
            ROWOWMapPart otherPart = part;
            if (isOwnName != isGroupOwnName ? isOwnName == true : isShorter == true)
            {
                otherPart = groupPart;
                groupPart = part;
            }
            if (groupPart.HasArea() == false)
            {
                groupPart.CellWidth = otherPart.CellWidth;
                groupPart.CellHeight = otherPart.CellHeight;
            }
            if (groupPart.FormerMapID == 0)
                groupPart.FormerMapID = otherPart.FormerMapID;
        }
        for (auto& partByOffset : partsByOffset)
            MapPartsByMapID[partByOffset.first.first].push_back(partByOffset.second);
        for (auto const& partsByMapID : MapPartsByMapID)
            for (ROWOWMapPart const& part : partsByMapID.second)
                if (part.FormerMapID != 0)
                    MapPartsByMapKey[part.FormerMapID] = &part;
        for (auto& partByName : MapPartsByMapName)
            if (auto partIter = partsByOffset.find(std::make_pair(partByName.second.MapID, std::make_pair(partByName.second.CellOffsetX, partByName.second.CellOffsetY)));
                partIter != partsByOffset.end())
                partByName.second = partIter->second; // Every name of a part is the part: its name, size and map key

        // GetMapPartAt takes the first part a cell is in, so parts that overlap give the cells they share to one of them
        for (auto const& partsByMapID : MapPartsByMapID)
        {
            std::vector<ROWOWMapPart> const& parts = partsByMapID.second;
            for (size_t partIndex = 0; partIndex < parts.size(); partIndex++)
            {
                ROWOWMapPart const& part = parts[partIndex];
                for (size_t otherIndex = partIndex + 1; otherIndex < parts.size(); otherIndex++)
                {
                    ROWOWMapPart const& other = parts[otherIndex];
                    if (part.HasArea() == false || other.HasArea() == false || part.CellOffsetX >= other.CellOffsetX + other.CellWidth ||
                        other.CellOffsetX >= part.CellOffsetX + part.CellWidth || part.CellOffsetY >= other.CellOffsetY + other.CellHeight ||
                        other.CellOffsetY >= part.CellOffsetY + part.CellHeight)
                        continue;
                    LOG_ERROR("module.ROWOW", "ROWOWMod::LoadIdentityData: the parts {} (cells {},{} size {}x{}) and {} (cells {},{} size {}x{}) of stitched map {} overlap, "
                        "and the cells they share are {}'s", part.Name, part.CellOffsetX, part.CellOffsetY, part.CellWidth, part.CellHeight, other.Name, other.CellOffsetX,
                        other.CellOffsetY, other.CellWidth, other.CellHeight, partsByMapID.first, part.Name);
                }
            }
        }

        // ...found by block, each part grown a cell (a gap cell is its nearer part's)
        for (auto const& partsByMapID : MapPartsByMapID)
        {
            if (partsByMapID.second.size() > std::numeric_limits<uint16>::max())
            {
                LOG_ERROR("module.ROWOW", "ROWOWMod::LoadIdentityData: stitched map {} has {} parts, too many to index, so they're looked up one by one",
                    partsByMapID.first, partsByMapID.second.size());
                continue;
            }
            std::vector<ROWOWCellRect> partRects;
            for (ROWOWMapPart const& part : partsByMapID.second)
                partRects.push_back({ part.CellOffsetX, part.CellOffsetY, part.HasArea() == true ? part.CellWidth : 0, part.HasArea() == true ? part.CellHeight : 0 });
            MapPartIndexesByMapID[partsByMapID.first].Build(partRects, 1);
        }
        if (MapPartsByMapName.empty() == false)
            LOG_INFO("module.ROWOW", "ROWOWMod::LoadIdentityData: {} RO map names are {} parts of {} stitched maps", MapPartsByMapName.size(), partsByOffset.size(),
                MapPartsByMapID.size());
    }
    if (tableNames.find("mod_rowow_item") != tableNames.end())
    {
        if (QueryResult result = WorldDatabase.Query("SELECT `ItemTemplateID`, `ItemID` FROM `mod_rowow_item`"))
        {
            do
            {
                Field* fields = result->Fetch();
                ItemTemplateIDsByItemID[fields[1].Get<uint32>()] = fields[0].Get<uint32>();
                ItemTemplateIDs.insert(fields[0].Get<uint32>());
            } while (result->NextRow());
        }
    }

    // What a new identity starts with: rAthena's pre-renewal new character values.  rAthena picks one of the start points at random to
    // spread new characters over copies of the training ground; there's one copy here, so it's always the first
    if (ROWOWDataTable const* charConfigTable = GetDataTable(ROWOW_DATA_TABLE_CHAR_CONFIG))
    {
        int32 keyColumnIndex = charConfigTable->GetColumnIndex("Key");
        int32 valueColumnIndex = charConfigTable->GetColumnIndex("Value");
        for (size_t rowIndex = 0; rowIndex < charConfigTable->Rows.size(); rowIndex++)
        {
            std::string const& key = charConfigTable->GetCell(rowIndex, keyColumnIndex);
            std::string const& value = charConfigTable->GetCell(rowIndex, valueColumnIndex);
            if (key == "start_point_pre")
            {
                // "<map>,<x>,<y>:<map>,<x>,<y>:..."
                std::vector<std::string_view> pointFields = Acore::Tokenize(std::string_view(value).substr(0, value.find(':')), ',', false);
                if (pointFields.size() < 3)
                    continue;
                StartCellX = int32(strtol(std::string(pointFields[1]).c_str(), nullptr, 10));
                StartCellY = int32(strtol(std::string(pointFields[2]).c_str(), nullptr, 10));
                StartMapID = ResolveMapCell(std::string(pointFields[0]), StartCellX, StartCellY);
                if (StartMapID == 0)
                    LOG_ERROR("module.ROWOW", "ROWOWMod::LoadIdentityData found no converted map for the RO start point '{}', so new RO identities can't enter the RO world", value);
            }
            else if (key == "start_items_pre")
            {
                // "<item id>,<amount>,<equip position>:..."
                for (std::string_view itemText : Acore::Tokenize(value, ':', false))
                {
                    std::vector<std::string_view> itemFields = Acore::Tokenize(itemText, ',', false);
                    if (itemFields.empty() == true)
                        continue;
                    uint32 itemID = uint32(strtoul(std::string(itemFields[0]).c_str(), nullptr, 10));
                    auto itemTemplateIDIter = ItemTemplateIDsByItemID.find(itemID);
                    if (itemTemplateIDIter == ItemTemplateIDsByItemID.end())
                    {
                        LOG_ERROR("module.ROWOW", "ROWOWMod::LoadIdentityData found no item template for RO start item {}", itemID);
                        continue;
                    }
                    ROWOWStartItem startItem;
                    startItem.ItemTemplateID = itemTemplateIDIter->second;
                    if (itemFields.size() > 1)
                        startItem.Amount = std::max<uint32>(1, uint32(strtoul(std::string(itemFields[1]).c_str(), nullptr, 10)));
                    if (itemFields.size() > 2)
                        startItem.EquipPosition = uint32(strtoul(std::string(itemFields[2]).c_str(), nullptr, 10));
                    StartItems.push_back(startItem);
                }
            }
            else if (key == "start_zeny")
                StartZeny = uint32(strtoul(value.c_str(), nullptr, 10));
        }
    }

    // The general bag a new identity is given: the converter's one container in its RO item range (none from an older convert).  MW-DEV chunk W3b
    // phase B (W2a note 10, plan A3): a bag place takes INVTYPE_BAG only (W2.3 refuses "not a bag"), and the convert has a container with slots that
    // is no bag (entry 98870, InventoryType 0), so the pick asks for it
    for (auto const& itemTemplateByEntry : *sObjectMgr->GetItemTemplateStore())
    {
        ItemTemplate const& itemTemplate = itemTemplateByEntry.second;
        if (itemTemplate.World != MW_WORLD_MIDGARD || itemTemplate.Class != ITEM_CLASS_CONTAINER ||
            itemTemplate.ContainerSlots == 0 || itemTemplate.InventoryType != INVTYPE_BAG)
            continue;
        if (StartBagItemTemplateID == 0 || itemTemplate.ItemId < StartBagItemTemplateID)
            StartBagItemTemplateID = itemTemplate.ItemId;
    }
    if (StartBagItemTemplateID == 0)
        LOG_ERROR("module.ROWOW", "ROWOWMod::LoadIdentityData found no start bag in the RO item range, so new RO identities get no bags");
    LOG_INFO("module.ROWOW", "ROWOWMod::LoadIdentityData loaded {} jobs, {} map names, {} items and {} start items (start map {} cell {},{}), start bag {} (InventoryType {})",
        JobsByID.size(), MapIDsByMapName.size(), ItemTemplateIDs.size(), StartItems.size(), StartMapID, StartCellX, StartCellY, StartBagItemTemplateID,
        StartBagItemTemplateID != 0 ? uint32(sObjectMgr->GetItemTemplate(StartBagItemTemplateID)->InventoryType) : 0);
}

// MW-DEV4 ROWOW (b), FARM-LIST 14, PLAN-ROWOW-TAKEOVER Rev 1: the saved spots' moves, split from LoadIdentityData's end (characters reads and writes, MapWorlds reads): in OnStartup, after
// RegisterMapWorlds, as LoadIdentityData ran them (only with the module on)
void ROWOWMod::MoveSavedSpotsAtStartup()
{
    if (IsEnabled == false)
        return;
    MoveSavedSpotsOffStitchedMaps();
    MoveSavedSpotsOnMovedParts();
}

bool ROWOWMod::HasIllusionJobKey(std::string const& jobKey) const
{
    return IllusionSpellIDsByJobKey.find(GetIllusionJobKey(jobKey, true)) != IllusionSpellIDsByJobKey.end()
        || IllusionSpellIDsByJobKey.find(GetIllusionJobKey(jobKey, false)) != IllusionSpellIDsByJobKey.end();
}

uint64 ROWOWMod::GetIllusionJobKey(std::string const& jobKey, bool isMale)
{
    return (uint64(std::hash<std::string>{}(jobKey)) << 1) | (isMale == true ? 1 : 0);
}

std::string ROWOWMod::GetJobNameKey(std::string const& jobName)
{
    // The job database names its jobs by rAthena's JOB_ constants, some of which have aliases differing only in underscores
    std::string jobNameKey;
    for (char curChar : jobName)
        if (curChar != '_')
            jobNameKey.push_back(char(tolower((unsigned char)curChar)));
    return jobNameKey;
}

ROWOWJob const* ROWOWMod::GetJob(uint16 jobID) const
{
    auto jobIter = JobsByID.find(jobID);
    if (jobIter == JobsByID.end())
        return nullptr;
    return &jobIter->second;
}

uint16 ROWOWMod::GetNonBabyJobID(uint16 jobID) const
{
    ROWOWJob const* job = GetJob(jobID);
    return job != nullptr ? job->NormalJobID : jobID;
}

uint8 ROWOWMod::GetItemClassMask(ROWOWJob const& job)
{
    if (job.IsUpper == true)
        return ROWOW_ITEM_CLASS_UPPER;
    return job.IsBaby == true ? ROWOW_ITEM_CLASS_BABY : ROWOW_ITEM_CLASS_NORMAL;
}

uint16 ROWOWMod::GetBabyJobID(uint16 normalJobID) const
{
    for (auto const& jobByID : JobsByID)
        if (jobByID.second.IsBaby == true && jobByID.second.NormalJobID == normalJobID)
            return jobByID.first;
    return 0;
}

uint32 ROWOWMod::GetMapIDByMapName(std::string const& mapName) const
{
    auto mapIDIter = MapIDsByMapName.find(ToLower(mapName));
    if (mapIDIter == MapIDsByMapName.end())
        return 0;
    return mapIDIter->second;
}

ROWOWMapPart const* ROWOWMod::GetMapPart(std::string const& mapName) const
{
    auto partIter = MapPartsByMapName.find(ToLower(mapName));
    if (partIter == MapPartsByMapName.end())
        return nullptr;
    return &partIter->second;
}

uint32 ROWOWMod::ResolveMapCell(std::string const& mapName, int32& cellX, int32& cellY) const
{
    // A map's own cells are the map's; a part of a stitched map (prt_fild08 of prt_fields) has its cells moved by its offset
    if (ROWOWMapPart const* part = GetMapPart(mapName))
    {
        cellX += part->CellOffsetX;
        cellY += part->CellOffsetY;
        return part->MapID;
    }
    return GetMapIDByMapName(mapName);
}

uint32 ROWOWMod::ResolveMapArea(std::string const& mapName, int32& x1, int32& y1, int32& x2, int32& y2) const
{
    // A box (mapwarp's and areawarp's -1 for the whole map): a part's box is moved like its cells, and its whole map is its own cells only
    ROWOWMapPart const* part = GetMapPart(mapName);
    if (part == nullptr)
        return GetMapIDByMapName(mapName);
    if (x1 < 0)
    {
        if (part->HasArea() == true)
        {
            x1 = part->CellOffsetX;
            y1 = part->CellOffsetY;
            x2 = part->CellOffsetX + part->CellWidth - 1;
            y2 = part->CellOffsetY + part->CellHeight - 1;
        }
        return part->MapID;
    }
    x1 += part->CellOffsetX;
    y1 += part->CellOffsetY;
    x2 += part->CellOffsetX;
    y2 += part->CellOffsetY;
    if (part->HasArea() == true)
    {
        // Kept to the part's cells, as rAthena keeps a box to its map's (one larger than the map would reach into the next part); a box wholly
        // off the part holds no cell (far past every map, never -1, which is "the whole map")
        int32 maxX = part->CellOffsetX + part->CellWidth - 1;
        int32 maxY = part->CellOffsetY + part->CellHeight - 1;
        int32 lowX = std::max(std::min(x1, x2), part->CellOffsetX);
        int32 highX = std::min(std::max(x1, x2), maxX);
        int32 lowY = std::max(std::min(y1, y2), part->CellOffsetY);
        int32 highY = std::min(std::max(y1, y2), maxY);
        if (lowX > highX || lowY > highY)
        {
            constexpr int32 noCell = std::numeric_limits<int32>::max() / 2;
            x1 = x2 = y1 = y2 = noCell;
        }
        else
        {
            x1 = lowX;
            x2 = highX;
            y1 = lowY;
            y2 = highY;
        }
    }
    return part->MapID;
}

void ROWOWMod::MoveSavedSpotsOffStitchedMaps()
{
    // A map that's now a part of a stitched one (its FormerMapID) no longer is a map: the characters on it, its home binds and corpses, and the
    // identities' save, last and return spots and memo points on it go to the same spot of the stitched map.  At startup, before any session (the
    // world thread, on the character database directly).  A former map's cells had its middle at the WoW origin (the converter's layout of one
    // map), so a spot's cell there is its cell in the part
    std::unordered_map<uint32, ROWOWMapPart const*> partsByFormerMapID;
    for (auto const& partByName : MapPartsByMapName)
        if (partByName.second.FormerMapID != 0 && partByName.second.HasArea() == true && GetMapGrid(partByName.second.MapID) != nullptr)
            partsByFormerMapID.emplace(partByName.second.FormerMapID, &partByName.second);
    if (partsByFormerMapID.empty() == true)
        return;
    std::string formerMapIDsText;
    std::string twinFormerMapIDsText; // MW-DEV4 RO-GRID-G (gap G3, review N5): the former maps' astral twins too, for the spots stored as true ids
    for (auto const& partByFormerMapID : partsByFormerMapID)
    {
        formerMapIDsText += (formerMapIDsText.empty() == true ? "" : ",") + std::to_string(partByFormerMapID.first);
        twinFormerMapIDsText += "," + std::to_string(MapWorlds::GetMapOfPlane(partByFormerMapID.first, MAP_PLANE_ASTRAL));
    }

    // The stitched map's position of a former map's spot (one off the part goes to the nearest cell of it; false when there's no position there)
    auto getStitchedPosition = [this, &partsByFormerMapID](uint32 formerMapID, float x, float y, ROWOWPosition& positionOut)
    {
        ROWOWMapPart const* part = partsByFormerMapID.at(formerMapID);
        ROWOWMapGrid const* mapGrid = GetMapGrid(part->MapID);
        float originX = -float(part->CellHeight) * mapGrid->CellSize * 0.5f;
        float originY = float(part->CellWidth) * mapGrid->CellSize * 0.5f;
        int32 cellX = std::clamp(int32(std::floor((originY - y) / mapGrid->CellSize)), 0, part->CellWidth - 1) + part->CellOffsetX;
        int32 cellY = std::clamp(int32(std::floor((x - originX) / mapGrid->CellSize)), 0, part->CellHeight - 1) + part->CellOffsetY;
        return GetCellPosition(part->MapID, cellX, cellY, positionOut);
    };
    // Each table's map column read as its own type: the core's are smallint unsigned (character_entry_point's int unsigned), the identity's signed
    // (-1 for none).  The zones the core keeps with them (characters.zone, character_homebind.zoneId) stay: the module doesn't know the stitched
    // map's areas, and the core works the character's zone out again once it's on the map
    auto getSmallMapID = [](Field const& field) { return uint32(field.Get<uint16>()); };
    auto getMapID = [](Field const& field) { return field.Get<uint32>(); };
    auto getSignedMapID = [](Field const& field) { return uint32(std::max<int32>(0, field.Get<int32>())); };
    uint32 movedCount = 0;
    // hasTwins: the column holds true ids (where the character stood: SHARED 12's stored-place rule), so a former map's astral twin goes to the
    // stitched map's twin, the same spot (MW-DEV4 RO-GRID-G, gap G3).  The others hold data ids (home binds, save points) and match physical ids only
    auto moveSpots = [&](char const* tableName, char const* keyColumn, char const* mapColumn, char const* xColumn, char const* yColumn, char const* zColumn,
        uint32 (*readMapID)(Field const&), bool hasTwins)
    {
        QueryResult result = CharacterDatabase.Query("SELECT `{}`, `{}`, `{}`, `{}` FROM `{}` WHERE `{}` IN ({}{})", keyColumn, mapColumn, xColumn, yColumn, tableName,
            mapColumn, formerMapIDsText, hasTwins == true ? twinFormerMapIDsText : std::string());
        if (!result)
            return;
        do
        {
            Field* fields = result->Fetch();
            uint32 storedMapID = readMapID(fields[1]);
            uint32 formerMapID = DataMapId(storedMapID);
            ROWOWPosition position;
            if (partsByFormerMapID.count(formerMapID) == 0 || getStitchedPosition(formerMapID, fields[2].Get<float>(), fields[3].Get<float>(), position) == false)
                continue;
            CharacterDatabase.DirectExecute("UPDATE `{}` SET `{}` = {}, `{}` = {}, `{}` = {}, `{}` = {} WHERE `{}` = {} AND `{}` = {}", tableName, mapColumn,
                MapWorlds::GetMapOfPlane(position.MapID, MapWorlds::GetPlaneOfMap(storedMapID)), xColumn, position.X, yColumn, position.Y, zColumn, position.Z, keyColumn,
                fields[0].Get<uint32>(), mapColumn, storedMapID);
            movedCount++;
        } while (result->NextRow());
    };
    moveSpots("characters", "guid", "map", "position_x", "position_y", "position_z", getSmallMapID, true);
    moveSpots("character_homebind", "guid", "mapId", "posX", "posY", "posZ", getSmallMapID, false);
    moveSpots("corpse", "guid", "mapId", "posX", "posY", "posZ", getSmallMapID, true);
    moveSpots("character_entry_point", "guid", "joinMapId", "joinX", "joinY", "joinZ", getMapID, true); // Where leaving a battleground or dungeon finder group goes
    moveSpots("mod_rowow_identity", "guid", "save_map", "save_x", "save_y", "save_z", getSignedMapID, false);
    moveSpots("mod_rowow_identity", "guid", "last_map", "last_x", "last_y", "last_z", getSignedMapID, true);
    moveSpots("mod_rowow_identity", "guid", "return_map", "return_x", "return_y", "return_z", getSignedMapID, true);
    moveSpots("mod_rowow_identity_tether", "guid", "map", "x", "y", "z", getMapID, true); // The return tether's spot (ROWOW_ReturnTether.cpp)
    // T1267: other workstreams' saved spots that can hold an RO map (SHARED.md): each only when its table is there (a build or database without the
    // module, or without the core update), checked silently.  mw_character_world_position's map is a data id (its plane and world stay as they are)
    auto tableExists = [](char const* tableName)
    {
        return CharacterDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = '{}'", tableName) != nullptr;
    };
    if (tableExists("mod_cityofheroes_identity") == true)
        moveSpots("mod_cityofheroes_identity", "guid", "return_map", "return_x", "return_y", "return_z", getSignedMapID, true); // CoH (COHWOW): where the hero came into the CoH world from
    if (tableExists("mod_cityofheroes_mission_return") == true)
        moveSpots("mod_cityofheroes_mission_return", "guid", "map", "x", "y", "z", getMapID, true); // CoH (COHWOW): a mission's way back (the GM enter command works from anywhere)
    if (tableExists("mod_everquest_character_settings") == true)
    {
        moveSpots("mod_everquest_character_settings", "guid", "lasthearthMapId", "lasthearthPosX", "lasthearthPosY", "lasthearthPosZ", getSmallMapID, true); // EQ (EQWOW-Live): the Hearthstone's tether
        moveSpots("mod_everquest_character_settings", "guid", "lastgateMapId", "lastgatePosX", "lastgatePosY", "lastgatePosZ", getSmallMapID, true); // EQ (EQWOW-Live): the Gate's tether
    }
    if (tableExists("mw_character_world_position") == true)
        moveSpots("mw_character_world_position", "guid", "map", "position_x", "position_y", "position_z", getSmallMapID, false); // Core (Lane Core): a world's last position

    // Memo points are cells of their map
    if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `slot`, `map`, `x`, `y` FROM `mod_rowow_identity_memo` WHERE `map` IN ({})", formerMapIDsText))
    {
        do
        {
            Field* fields = result->Fetch();
            auto partIter = partsByFormerMapID.find(fields[2].Get<uint32>());
            if (partIter == partsByFormerMapID.end())
                continue;
            ROWOWMapPart const* part = partIter->second;
            CharacterDatabase.DirectExecute("UPDATE `mod_rowow_identity_memo` SET `map` = {}, `x` = {}, `y` = {} WHERE `guid` = {} AND `slot` = {}", part->MapID,
                fields[3].Get<int32>() + part->CellOffsetX, fields[4].Get<int32>() + part->CellOffsetY, fields[0].Get<uint32>(), uint32(fields[1].Get<uint8>()));
            movedCount++;
        } while (result->NextRow());
    }
    if (movedCount > 0)
        LOG_INFO("module.ROWOW", "ROWOWMod::MoveSavedSpotsOffStitchedMaps moved {} saved spots from the maps now stitched into others ({})", movedCount, formerMapIDsText);
}

void ROWOWMod::MoveSavedSpotsOnMovedParts()
{
    // A stitched map's grid has its middle at the WoW origin, so moving a part of it in RoMapMerges, or anything that changes the grid's size, moves
    // the WoW position of that part's cells (and of the other parts' too): a spot saved before is then on another cell, often under or over the ground.
    // grp_training_ground's new_zone03 moved from offset 0,224 to 200,224 (2026-11-10): the grid grew from 200 to 400 cells across, and every save
    // point there, the start cell's, was then 105 yards off, under new_zone01's castle (Nathan: every login put Bits under the ground there).  Each
    // startup keeps the layout it ran with (mod_rowow_map_layout, in the character database), and a part found elsewhere since takes the spots saved
    // on it along, to the same cell of it.  At startup, before any session (the world thread, on the character database directly)
    if (!CharacterDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = 'mod_rowow_map_layout'"))
    {
        LOG_ERROR("module.ROWOW", "ROWOWMod::MoveSavedSpotsOnMovedParts found no mod_rowow_map_layout table (the module's character database update), so saved spots on a "
            "stitched map's moved parts aren't moved with them");
        return;
    }
    struct ROWOWPartPlacement
    {
        uint32 MapKey = 0;
        float OriginX = 0;
        float OriginY = 0;
        float CellSize = 0;
        int32 OffsetX = 0;
        int32 OffsetY = 0;
        int32 Width = 0;
        int32 Height = 0;
        bool HasCell(int32 x, int32 y, int32 margin) const
        {
            return x >= OffsetX - margin && y >= OffsetY - margin && x < OffsetX + Width + margin && y < OffsetY + Height + margin;
        }
    };

    // The layout now: every stitched map's parts in its grid
    std::map<std::pair<uint32, uint32>, ROWOWPartPlacement> currentPlacements;
    for (auto const& mapGridByMapID : MapGridsByMapID)
    {
        ROWOWMapGrid const& mapGrid = mapGridByMapID.second;
        for (ROWOWMapGridPart const& gridPart : mapGrid.Parts)
        {
            if (gridPart.MapKey == 0)
                continue;
            ROWOWPartPlacement placement;
            placement.MapKey = gridPart.MapKey;
            placement.OriginX = mapGrid.OriginX;
            placement.OriginY = mapGrid.OriginY;
            placement.CellSize = mapGrid.CellSize;
            placement.OffsetX = gridPart.OffsetX;
            placement.OffsetY = gridPart.OffsetY;
            placement.Width = gridPart.Width;
            placement.Height = gridPart.Height;
            currentPlacements[std::make_pair(mapGridByMapID.first, gridPart.MapKey)] = placement;
        }
    }

    // The layout the last startup ran with, and how far each of its parts has moved since (a part gone or of another cell size stays)
    struct ROWOWPartMove
    {
        ROWOWPartPlacement Last;
        bool IsMoved = false;
        float DeltaX = 0;
        float DeltaY = 0;
        int32 DeltaCellX = 0;
        int32 DeltaCellY = 0;
    };
    std::unordered_map<uint32, std::vector<ROWOWPartMove>> partMovesByMapID;
    std::string movedMapIDsText;
    if (QueryResult result = CharacterDatabase.Query("SELECT `map`, `part`, `origin_x`, `origin_y`, `cell_size`, `cell_offset_x`, `cell_offset_y`, `cell_width`, `cell_height` "
        "FROM `mod_rowow_map_layout`"))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 mapID = fields[0].Get<uint32>();
            ROWOWPartMove partMove;
            partMove.Last.MapKey = fields[1].Get<uint32>();
            partMove.Last.OriginX = fields[2].Get<float>();
            partMove.Last.OriginY = fields[3].Get<float>();
            partMove.Last.CellSize = fields[4].Get<float>();
            partMove.Last.OffsetX = fields[5].Get<int32>();
            partMove.Last.OffsetY = fields[6].Get<int32>();
            partMove.Last.Width = fields[7].Get<int32>();
            partMove.Last.Height = fields[8].Get<int32>();
            auto currentIter = currentPlacements.find(std::make_pair(mapID, partMove.Last.MapKey));
            if (currentIter != currentPlacements.end() && std::fabs(currentIter->second.CellSize - partMove.Last.CellSize) < 0.0001f)
            {
                ROWOWPartPlacement const& current = currentIter->second;
                float cellSize = current.CellSize;
                partMove.DeltaX = (current.OriginX + float(current.OffsetY) * cellSize) - (partMove.Last.OriginX + float(partMove.Last.OffsetY) * cellSize);
                partMove.DeltaY = (current.OriginY - float(current.OffsetX) * cellSize) - (partMove.Last.OriginY - float(partMove.Last.OffsetX) * cellSize);
                partMove.DeltaCellX = current.OffsetX - partMove.Last.OffsetX;
                partMove.DeltaCellY = current.OffsetY - partMove.Last.OffsetY;
                partMove.IsMoved = std::fabs(partMove.DeltaX) > 0.001f || std::fabs(partMove.DeltaY) > 0.001f || partMove.DeltaCellX != 0 || partMove.DeltaCellY != 0;
            }
            partMovesByMapID[mapID].push_back(partMove);
        } while (result->NextRow());
    }
    for (auto iter = partMovesByMapID.begin(); iter != partMovesByMapID.end();)
    {
        bool isAnyMoved = std::any_of(iter->second.begin(), iter->second.end(), [](ROWOWPartMove const& partMove) { return partMove.IsMoved; });
        if (isAnyMoved == false)
            iter = partMovesByMapID.erase(iter);
        else
        {
            movedMapIDsText += (movedMapIDsText.empty() == true ? "" : ",") + std::to_string(iter->first);
            ++iter;
        }
    }

    // A spot's part in the last layout: the one whose cells it's on, else one a cell off (the gaps between parts are the nearer part's)
    auto findPartMove = [](std::vector<ROWOWPartMove> const& partMoves, int32 cellX, int32 cellY) -> ROWOWPartMove const*
    {
        for (int32 margin = 0; margin <= 1; margin++)
            for (ROWOWPartMove const& partMove : partMoves)
                if (partMove.Last.HasCell(cellX, cellY, margin) == true)
                    return &partMove;
        return nullptr;
    };
    uint32 movedCount = 0;
    if (movedMapIDsText.empty() == false)
    {
        // The tables MoveSavedSpotsOffStitchedMaps moves spots in, with their map columns read as their own types; Z stays (the part's ground moved with it)
        auto getSmallMapID = [](Field const& field) { return uint32(field.Get<uint16>()); };
        auto getMapID = [](Field const& field) { return field.Get<uint32>(); };
        auto getSignedMapID = [](Field const& field) { return uint32(std::max<int32>(0, field.Get<int32>())); };
        // hasTwins: a column of true ids (MoveSavedSpotsOffStitchedMaps): a moved map's astral twin moves the same (MW-DEV4 RO-GRID-G, gap G3).  The
        // twin keeps its id; only the position moves, by its physical map's part
        std::string twinMovedMapIDsText;
        for (auto const& partMovesByMap : partMovesByMapID)
            twinMovedMapIDsText += "," + std::to_string(MapWorlds::GetMapOfPlane(partMovesByMap.first, MAP_PLANE_ASTRAL));
        auto moveSpots = [&](char const* tableName, char const* keyColumn, char const* mapColumn, char const* xColumn, char const* yColumn, uint32 (*readMapID)(Field const&),
            bool hasTwins)
        {
            QueryResult result = CharacterDatabase.Query("SELECT `{}`, `{}`, `{}`, `{}` FROM `{}` WHERE `{}` IN ({}{})", keyColumn, mapColumn, xColumn, yColumn, tableName, mapColumn,
                movedMapIDsText, hasTwins == true ? twinMovedMapIDsText : std::string());
            if (!result)
                return;
            do
            {
                Field* fields = result->Fetch();
                uint32 mapID = readMapID(fields[1]);
                auto partMovesIter = partMovesByMapID.find(DataMapId(mapID));
                if (partMovesIter == partMovesByMapID.end() || partMovesIter->second.empty() == true)
                    continue;
                float x = fields[2].Get<float>();
                float y = fields[3].Get<float>();
                ROWOWPartPlacement const& anyLast = partMovesIter->second.front().Last;
                int32 cellX = int32(std::floor((anyLast.OriginY - y) / anyLast.CellSize));
                int32 cellY = int32(std::floor((x - anyLast.OriginX) / anyLast.CellSize));
                ROWOWPartMove const* partMove = findPartMove(partMovesIter->second, cellX, cellY);
                if (partMove == nullptr || partMove->IsMoved == false)
                    continue;
                float newX = x + partMove->DeltaX;
                float newY = y + partMove->DeltaY;
                CharacterDatabase.DirectExecute("UPDATE `{}` SET `{}` = {}, `{}` = {} WHERE `{}` = {} AND `{}` = {}", tableName, xColumn, newX, yColumn, newY, keyColumn,
                    fields[0].Get<uint32>(), mapColumn, mapID);
                LOG_INFO("module.ROWOW", "ROWOWMod::MoveSavedSpotsOnMovedParts: {} {} {} on map {} moved from {},{} to {},{} with its part {}", tableName, keyColumn,
                    fields[0].Get<uint32>(), mapID, x, y, newX, newY, partMove->Last.MapKey);
                movedCount++;
            } while (result->NextRow());
        };
        moveSpots("characters", "guid", "map", "position_x", "position_y", getSmallMapID, true);
        moveSpots("character_homebind", "guid", "mapId", "posX", "posY", getSmallMapID, false);
        moveSpots("corpse", "guid", "mapId", "posX", "posY", getSmallMapID, true);
        moveSpots("character_entry_point", "guid", "joinMapId", "joinX", "joinY", getMapID, true);
        moveSpots("mod_rowow_identity", "guid", "save_map", "save_x", "save_y", getSignedMapID, false);
        moveSpots("mod_rowow_identity", "guid", "last_map", "last_x", "last_y", getSignedMapID, true);
        moveSpots("mod_rowow_identity", "guid", "return_map", "return_x", "return_y", getSignedMapID, true);
        moveSpots("mod_rowow_identity_tether", "guid", "map", "x", "y", getMapID, true); // The return tether's spot (ROWOW_ReturnTether.cpp)
        // T1267: other workstreams' saved spots (MoveSavedSpotsOffStitchedMaps), each only when its table is there, checked silently; x/y only
        auto tableExists = [](char const* tableName)
        {
            return CharacterDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = '{}'", tableName) != nullptr;
        };
        if (tableExists("mod_cityofheroes_identity") == true)
            moveSpots("mod_cityofheroes_identity", "guid", "return_map", "return_x", "return_y", getSignedMapID, true);
        if (tableExists("mod_cityofheroes_mission_return") == true)
            moveSpots("mod_cityofheroes_mission_return", "guid", "map", "x", "y", getMapID, true);
        if (tableExists("mod_everquest_character_settings") == true)
        {
            moveSpots("mod_everquest_character_settings", "guid", "lasthearthMapId", "lasthearthPosX", "lasthearthPosY", getSmallMapID, true);
            moveSpots("mod_everquest_character_settings", "guid", "lastgateMapId", "lastgatePosX", "lastgatePosY", getSmallMapID, true);
        }
        if (tableExists("mw_character_world_position") == true)
            moveSpots("mw_character_world_position", "guid", "map", "position_x", "position_y", getSmallMapID, false);

        // Memo points are cells of the stitched map
        if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `slot`, `map`, `x`, `y` FROM `mod_rowow_identity_memo` WHERE `map` IN ({})", movedMapIDsText))
        {
            do
            {
                Field* fields = result->Fetch();
                auto partMovesIter = partMovesByMapID.find(fields[2].Get<uint32>());
                if (partMovesIter == partMovesByMapID.end())
                    continue;
                ROWOWPartMove const* partMove = findPartMove(partMovesIter->second, fields[3].Get<int32>(), fields[4].Get<int32>());
                if (partMove == nullptr || partMove->IsMoved == false || (partMove->DeltaCellX == 0 && partMove->DeltaCellY == 0))
                    continue;
                CharacterDatabase.DirectExecute("UPDATE `mod_rowow_identity_memo` SET `x` = {}, `y` = {} WHERE `guid` = {} AND `slot` = {}", fields[3].Get<int32>() + partMove->DeltaCellX,
                    fields[4].Get<int32>() + partMove->DeltaCellY, fields[0].Get<uint32>(), uint32(fields[1].Get<uint8>()));
                movedCount++;
            } while (result->NextRow());
        }
        LOG_INFO("module.ROWOW", "ROWOWMod::MoveSavedSpotsOnMovedParts moved {} saved spots with the parts that moved in stitched maps {}", movedCount, movedMapIDsText);
    }

    // The layout this startup runs with, for the next
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    trans->Append("DELETE FROM `mod_rowow_map_layout`");
    for (auto const& placementByKey : currentPlacements)
    {
        ROWOWPartPlacement const& placement = placementByKey.second;
        trans->Append("INSERT INTO `mod_rowow_map_layout` (`map`, `part`, `origin_x`, `origin_y`, `cell_size`, `cell_offset_x`, `cell_offset_y`, `cell_width`, `cell_height`) "
            "VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {})", placementByKey.first.first, placementByKey.first.second, placement.OriginX, placement.OriginY, placement.CellSize,
            placement.OffsetX, placement.OffsetY, placement.Width, placement.Height);
    }
    CharacterDatabase.DirectCommitTransaction(trans);
}

std::unordered_map<std::string, std::unordered_set<uint32>> ROWOWMod::GetMapIDsByMapFlag() const
{
    // RoMapFlags' rows in order (an "off" takes the flag away again), by any of a map's RO names, by map key: a part of a stitched map keeps its own
    // flags (Prontera's town flags stay inside Prontera)
    std::unordered_map<std::string, std::unordered_set<uint32>> mapIDsByFlag;
    ROWOWDataTable const* mapFlagTable = GetDataTable(ROWOW_DATA_TABLE_MAP_FLAG);
    if (mapFlagTable == nullptr)
        return mapIDsByFlag;
    int32 mapColumnIndex = mapFlagTable->GetColumnIndex("Map");
    int32 flagColumnIndex = mapFlagTable->GetColumnIndex("Flag");
    int32 valueColumnIndex = mapFlagTable->GetColumnIndex("Value");
    for (size_t rowIndex = 0; rowIndex < mapFlagTable->Rows.size(); rowIndex++)
    {
        // An alias is another rAthena map on the same ground (pvp_y_1-1 is a PvP arena copy of prontera, bossnia_01 an MVP map on gef_dun03's), whose
        // flags are that map's, not the one it shares the ground with: the converter made it a name of the map, so its key is the map's own.  Taken as
        // the map's, pvp_y_1-1's nosave made Prontera (and Payon, Alberta and Morocc) nosave, and every login there went to the save point (Nathan 2026-11-10)
        std::string const& mapName = mapFlagTable->GetCell(rowIndex, mapColumnIndex);
        if (IsMapAliasOfAnother(mapName) == true)
            continue;
        uint32 mapKey = GetMapKeyByMapName(mapName);
        if (mapKey == 0)
            continue;
        std::string const& flag = mapFlagTable->GetCell(rowIndex, flagColumnIndex);
        if (mapFlagTable->GetCell(rowIndex, valueColumnIndex) == "off")
            mapIDsByFlag[flag].erase(mapKey);
        else
            mapIDsByFlag[flag].insert(mapKey);
    }
    return mapIDsByFlag;
}

bool ROWOWMod::IsMapAliasOfAnother(std::string const& mapName) const
{
    // Only while the map or part it names has an own name that isn't an alias (an older conversion made every name of a part an alias)
    std::string name = ToLower(mapName);
    if (MapAliasNames.find(name) == MapAliasNames.end())
        return false;
    if (ROWOWMapPart const* part = GetMapPart(name))
        return part->Name != name && MapAliasNames.find(part->Name) == MapAliasNames.end();
    auto mapIDIter = MapIDsByMapName.find(name);
    if (mapIDIter == MapIDsByMapName.end())
        return false;
    auto ownNameIter = MapNamesByMapID.find(mapIDIter->second);
    return ownNameIter != MapNamesByMapID.end() && ownNameIter->second != name;
}

ROWOWMapPart const* ROWOWMod::GetMapPartAt(uint32 mapID, int32 cellX, int32 cellY) const
{
    // A stitched map's parts are side by side with no overlap (Midgard has a couple of hundred, so they're found by block: the parts a cell's block
    // lists, in their order).  A cell in the 2-cell gap between two parts is the nearer one's (one cell off it), as the converter's sub-areas reach
    // the middle of the gaps: the gaps aren't walkable in RO, but WoW movement isn't held to the cells, and a step over a gap shouldn't leave the
    // part and come back (map-change steps twice)
    mapID = DataMapId(mapID); // An astral twin's parts are its physical map's
    auto partsIter = MapPartsByMapID.find(mapID);
    if (partsIter == MapPartsByMapID.end())
        return nullptr;
    std::vector<ROWOWMapPart> const& parts = partsIter->second;
    auto isNear = [cellX, cellY](ROWOWMapPart const& part)
    {
        return part.HasArea() == true && cellX >= part.CellOffsetX - 1 && cellY >= part.CellOffsetY - 1 && cellX <= part.CellOffsetX + part.CellWidth &&
            cellY <= part.CellOffsetY + part.CellHeight;
    };
    ROWOWMapPart const* nearPart = nullptr;
    auto indexIter = MapPartIndexesByMapID.find(mapID);
    if (indexIter != MapPartIndexesByMapID.end() && indexIter->second.IsBuilt() == true)
    {
        uint16 const* candidate = nullptr;
        uint16 const* candidateEnd = nullptr;
        indexIter->second.GetCandidates(cellX, cellY, candidate, candidateEnd);
        for (; candidate != candidateEnd; ++candidate)
        {
            ROWOWMapPart const& part = parts[*candidate];
            if (part.HasCell(cellX, cellY) == true)
                return &part;
            if (nearPart == nullptr && isNear(part) == true)
                nearPart = &part;
        }
        return nearPart;
    }
    for (ROWOWMapPart const& part : parts)
    {
        if (part.HasCell(cellX, cellY) == true)
            return &part;
        if (nearPart == nullptr && isNear(part) == true)
            nearPart = &part;
    }
    return nearPart;
}

uint32 ROWOWMod::GetMapKey(uint32 mapID, int32 cellX, int32 cellY) const
{
    // A map key is RO data (map flags, names, script maps): an astral twin's is its physical map's
    ROWOWMapPart const* part = GetMapPartAt(mapID, cellX, cellY);
    return part != nullptr ? part->GetMapKey() : DataMapId(mapID);
}

uint32 ROWOWMod::GetUnitMapKey(Unit const* unit) const
{
    // Only a stitched map's units need their cell
    if (MapPartsByMapID.find(DataMapId(unit->GetMapId())) == MapPartsByMapID.end())
        return DataMapId(unit->GetMapId());
    int32 x = 0, y = 0;
    GetUnitCell(unit, x, y);
    return GetMapKey(unit->GetMapId(), x, y);
}

bool ROWOWMod::IsOnSameROMap(Unit const* a, Unit const* b) const
{
    // Units on one WoW map share its thread, so their positions are safe to read here
    return a->IsInMap(b) == true && GetUnitMapKey(a) == GetUnitMapKey(b);
}

uint32 ROWOWMod::GetPositionMapKey(ROWOWPosition const& position) const
{
    ROWOWMapGrid const* mapGrid = GetMapGrid(position.MapID);
    if (mapGrid == nullptr || MapPartsByMapID.find(DataMapId(position.MapID)) == MapPartsByMapID.end())
        return DataMapId(position.MapID);
    return GetMapKey(position.MapID, mapGrid->GetCellX(position.Y), mapGrid->GetCellY(position.X));
}

uint32 ROWOWMod::GetMapKeyByMapName(std::string const& mapName) const
{
    ROWOWMapPart const* part = GetMapPart(mapName);
    return part != nullptr ? part->GetMapKey() : GetMapIDByMapName(mapName);
}

uint32 ROWOWMod::GetMapIDOfMapKey(uint32 mapKey) const
{
    auto partIter = MapPartsByMapKey.find(mapKey);
    return partIter != MapPartsByMapKey.end() ? partIter->second->MapID : mapKey;
}

std::string ROWOWMod::GetMapNameAt(uint32 mapID, int32& cellX, int32& cellY) const
{
    // strcharinfo(3) and getmapxy: a part's own name and cells (prt_fild08 170,370; a gap cell its part's edge cell), the stitched map's own off
    // every part
    if (ROWOWMapPart const* part = GetMapPartAt(mapID, cellX, cellY))
    {
        cellX = std::clamp(cellX - part->CellOffsetX, 0, part->CellWidth - 1);
        cellY = std::clamp(cellY - part->CellOffsetY, 0, part->CellHeight - 1);
        return part->Name;
    }
    auto mapNameIter = MapNamesByMapID.find(DataMapId(mapID));
    return mapNameIter != MapNamesByMapID.end() ? mapNameIter->second : std::string();
}

std::string ROWOWMod::GetMapNameOfMapKey(uint32 mapKey) const
{
    auto partIter = MapPartsByMapKey.find(mapKey);
    if (partIter != MapPartsByMapKey.end())
        return partIter->second->Name;
    auto mapNameIter = MapNamesByMapID.find(mapKey);
    return mapNameIter != MapNamesByMapID.end() ? mapNameIter->second : std::string();
}

bool ROWOWMod::GetCellPosition(uint32 mapID, int32 cellX, int32 cellY, ROWOWPosition& positionOut) const
{
    // The ground height from the server's own cells, the GAT's: this can run on any map's thread for any map, so it touches no Map.  The arrival puts the
    // player down on the floor if it's left in the air (CheckArrivalFloor)
    ROWOWMapGrid const* mapGrid = GetMapGrid(mapID);
    if (mapGrid == nullptr || mapGrid->IsCellOnMap(cellX, cellY) == false)
        return false;
    positionOut.IsSet = true;
    positionOut.MapID = mapID;
    positionOut.X = mapGrid->GetCellCenterWorldX(cellY);
    positionOut.Y = mapGrid->GetCellCenterWorldY(cellX);
    positionOut.Z = mapGrid->GetCellGroundZ(cellX, cellY) + 0.5f; // A little above, so arriving there never starts under the ground
    positionOut.O = 0;
    return true;
}

float ROWOWMod::GetWarpArrivalOrientation(uint32 mapID, int32 cellX, int32 cellY, float fallback) const
{
    // RO has no facing (its players click where to walk); WoW's arrive facing a way and walk on with forward held.  Kept as it was, a script's
    // warp often pointed the player at a wall, or back into the portal it came through, beside the arrival on the other side (a door's, a
    // room's), so holding forward walked straight back out (Nathan 2026-11-25).  Of RO's eight directions:
    // - With a portal's area within 6 cells, the one closest to straight away from the nearest, of those with a walk of at least two cells
    // - Else the one with the longest walk, the map's middle breaking a tie
    // A walk counts walkable cells up to 12 (a diagonal step only past two walkable sides, as RO's paths go) and stops in a portal's area.
    // Startup data only, so any map's thread may ask
    ROWOWMapGrid const* mapGrid = GetMapGrid(mapID);
    if (mapGrid == nullptr || mapGrid->HasCells() == false || mapGrid->IsCellOnMap(cellX, cellY) == false)
        return fallback;
    static std::vector<std::array<int32, 4>> const noPortals;
    auto portalsIter = PortalAreasByMapID.find(DataMapId(mapID));
    std::vector<std::array<int32, 4>> const& portals = portalsIter != PortalAreasByMapID.end() ? portalsIter->second : noPortals;
    auto isInPortal = [&portals](int32 x, int32 y)
    {
        for (std::array<int32, 4> const& portal : portals)
            if (std::abs(x - portal[0]) <= portal[2] && std::abs(y - portal[1]) <= portal[3])
                return true;
        return false;
    };
    auto isWalkable = [mapGrid](int32 x, int32 y) { return mapGrid->IsCellOnMap(x, y) == true && mapGrid->IsCellWalkable(x, y) == true; };

    // The nearest portal's way
    float awayX = 0.0f;
    float awayY = 0.0f;
    int32 nearestDistance = INT32_MAX;
    for (std::array<int32, 4> const& portal : portals)
    {
        int32 distance = std::max(std::max(0, std::abs(cellX - portal[0]) - portal[2]), std::max(0, std::abs(cellY - portal[1]) - portal[3]));
        if (distance > 6 || distance >= nearestDistance || (cellX == portal[0] && cellY == portal[1]))
            continue;
        // Away from the area's nearest cell (its middle when the cell is in it), so a long portal along a map's edge turns the player off the edge
        nearestDistance = distance;
        awayX = float(cellX - std::clamp(cellX, portal[0] - portal[2], portal[0] + portal[2]));
        awayY = float(cellY - std::clamp(cellY, portal[1] - portal[3], portal[1] + portal[3]));
        if (awayX == 0.0f && awayY == 0.0f)
        {
            awayX = float(cellX - portal[0]);
            awayY = float(cellY - portal[1]);
        }
    }
    float awayLength = std::sqrt(awayX * awayX + awayY * awayY);
    bool hasNearPortal = awayLength > 0.0f;

    int32 const directionXs[8] = { 0, 1, 1, 1, 0, -1, -1, -1 };
    int32 const directionYs[8] = { 1, 1, 0, -1, -1, -1, 0, 1 };
    int32 walks[8] = {};
    int32 longestWalk = 0;
    for (uint8 direction = 0; direction < 8; direction++)
    {
        int32 dx = directionXs[direction];
        int32 dy = directionYs[direction];
        for (int32 step = 1; step <= 12; step++)
        {
            int32 fromX = cellX + dx * (step - 1);
            int32 fromY = cellY + dy * (step - 1);
            int32 x = fromX + dx;
            int32 y = fromY + dy;
            if (isWalkable(x, y) == false || (dx != 0 && dy != 0 && (isWalkable(x, fromY) == false || isWalkable(fromX, y) == false)) || isInPortal(x, y) == true)
                break;
            walks[direction]++;
        }
        longestWalk = std::max(longestWalk, walks[direction]);
    }
    if (longestWalk == 0)
        return fallback;
    float centerX = float(mapGrid->Width) * 0.5f - float(cellX);
    float centerY = float(mapGrid->Height) * 0.5f - float(cellY);
    float centerLength = std::sqrt(centerX * centerX + centerY * centerY);
    int32 neededWalk = hasNearPortal == true ? std::min(2, longestWalk) : longestWalk;
    int32 bestDirection = -1;
    int32 bestWalk = 0;
    float bestAlignment = -2.0f;
    for (uint8 direction = 0; direction < 8; direction++)
    {
        if (walks[direction] < neededWalk)
            continue;
        float directionLength = std::sqrt(float(directionXs[direction] * directionXs[direction] + directionYs[direction] * directionYs[direction]));
        float alignment = 0.0f;
        if (hasNearPortal == true)
            alignment = (float(directionXs[direction]) * awayX + float(directionYs[direction]) * awayY) / (directionLength * awayLength);
        else if (centerLength > 0.0f)
            alignment = (float(directionXs[direction]) * centerX + float(directionYs[direction]) * centerY) / (directionLength * centerLength);
        if (alignment > bestAlignment + 0.001f || (std::abs(alignment - bestAlignment) <= 0.001f && walks[direction] > bestWalk))
        {
            bestDirection = direction;
            bestAlignment = alignment;
            bestWalk = walks[direction];
        }
    }
    if (bestDirection < 0)
        return fallback;
    // RO's x runs against WoW's Y and its y along WoW's X
    float orientation = std::atan2(-float(directionXs[bestDirection]), float(directionYs[bestDirection]));
    return orientation < 0.0f ? orientation + 2.0f * float(M_PI) : orientation;
}

void ROWOWMod::CheckNoSaveArrival(Player* player)
{
    // pc_makesavestatus: a nosave map keeps no last position, so a login there comes back at the save point.  In the player's update, once it's on the map
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->IsNoSaveLoginPending == false || player->IsBeingTeleported() == true || player->IsInWorld() == false)
        return;
    identity->IsNoSaveLoginPending = false;
    TeleportToSavePoint(player);
}

void ROWOWMod::CheckArrivalFloor(Player* player)
{
    // Once after arriving on an RO map in the form (its map's thread, the grid around it loaded): a player left in the air above the floor
    // (an arrival worked out before the map's models were loaded, see GetCellPosition) is put down on it, as RO has no falling
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->IsArrivalFloorCheckPending == false || player->IsBeingTeleported() == true)
        return;
    identity->IsArrivalFloorCheckPending = false;
    if (player->GetTransport() != nullptr || player->IsFlying() == true)
        return;
    Map* map = player->GetMap();
    // ... and one left under the cell's ground (a position saved before its map's layout changed, see MoveSavedSpotsOnMovedParts: Bits arrived 6
    // yards under the Training Ground's castle walk and was put down on a floor 16 yards further under it) is put up on it: the floor is looked for
    // from just above the GAT's ground, which RO has only one of
    float searchZ = player->GetPositionZ();
    float floorZ = INVALID_HEIGHT;
    if (ROWOWMapGrid const* mapGrid = GetMapGrid(player->GetMapId()))
    {
        int32 cellX = mapGrid->GetCellX(player->GetPositionY());
        int32 cellY = mapGrid->GetCellY(player->GetPositionX());
        if (mapGrid->IsCellWalkable(cellX, cellY) == true)
        {
            float groundZ = mapGrid->GetCellGroundZ(cellX, cellY);
            if (player->GetPositionZ() < groundZ - ROWOW_ARRIVAL_FLOOR_TOLERANCE)
                searchZ = groundZ + ROWOW_ARRIVAL_FLOOR_TOLERANCE;
            // The cell's floor, the one nearest its GAT ground: not the bush or tree standing on it, which the search from over it finds first
            if (mapGrid->IsCellInGrid(cellX, cellY) == true)
                floorZ = GetCellFloorZ(map, player->GetPhaseMask(), *mapGrid, cellX, cellY, player->GetPositionX(), player->GetPositionY());
        }
    }
    if (floorZ <= INVALID_HEIGHT)
        floorZ = map->GetMapCollisionData().GetStaticTree().getHeight(player->GetPositionX(), player->GetPositionY(), searchZ + 1.0f, MAX_FALL_DISTANCE);
    if (floorZ <= INVALID_HEIGHT)
        return;
    floorZ = std::max(floorZ, map->GetWaterLevel(player->GetPositionX(), player->GetPositionY()));
    if (player->GetPositionZ() - floorZ > ROWOW_ARRIVAL_FLOOR_TOLERANCE || floorZ - player->GetPositionZ() > ROWOW_ARRIVAL_FLOOR_TOLERANCE)
        player->NearTeleportTo(player->GetPositionX(), player->GetPositionY(), floorZ + 0.5f, player->GetOrientation());
}

void ROWOWMod::UpdateMapKey(Player* player)
{
    // A stitched map's parts are RO maps of their own, so walking over a seam, or a warp from one part into another (or off every part), is RO's
    // map change (pc_setpos to another map) on one WoW map, which the core never sees as one: what a map change ends ends here as the core's map
    // change ends it (OnPlayerMapChanged's statuses, chat room and storage, OnPlayerBeforeTeleport's ground and timer skills; a warp's floor check
    // is OnPlayerBeforeTeleport's).  A change of WoW map is the core's own, and OnPlayerMapChanged keeps the key then.  The player's own map thread,
    // in the form, once it's landed
    ROWOWIdentity* identity = GetIdentity(player);
    if (player->IsBeingTeleported() == true || player->IsInWorld() == false)
        return;
    uint32 mapKey = GetUnitMapKey(player);
    if (mapKey == identity->MapKey)
        return;
    uint32 lastMapKey = identity->MapKey;
    identity->MapKey = mapKey;
    if (lastMapKey == 0 || GetMapIDOfMapKey(lastMapKey) != DataMapId(player->GetMapId())) // (Map keys are data: an astral twin's are its physical map's)
        return; // The first update, or another WoW map
    StatusChangeClearOnChangeMap(player);
    SkillClearUnitGroup(player);
    SkillClearTimerSkill(player);
    ChatLeaveChat(player, false);
    StorageClose(player);
}

void ROWOWMod::UpdateLoginDeath(Player* player, uint32 diff)
{
    // pc_authok with 0 HP: an identity that logged out dead is dead again where it lay, with RO's restart window.  It dies a moment after
    // the login (the player's own thread), so the client already has the form and shows RO's window, not WoW's release.  Nothing of a
    // death runs again: no penalty, no events, it only lies dead
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->LoginDeathTimer == 0 || player->IsBeingTeleported() == true)
        return;
    if (identity->LoginDeathTimer > diff)
    {
        identity->LoginDeathTimer -= diff;
        return;
    }
    identity->LoginDeathTimer = 0;
    if (player->IsAlive() == false)
        return;
    player->SetHealth(0);
    player->KillPlayer();
}

ROWOWIdentity* ROWOWMod::GetIdentity(Player* player)
{
    ROWOWIdentity* identity = player->CustomData.GetDefault<ROWOWIdentity>("ROWOWIdentity");
    if (identity->IsLoaded == true)
        return identity; // One loaded before the core's world equipment has its set put in use by its own update (ROWOW_ItemScripts.cpp)
    identity->IsLoaded = true;
    identity->CharacterGUID = player->GetGUID().GetCounter();
    // MW-DEV chunk W3b (fix batch S0): the login refusal is decided before the first identity load, whatever hook asks first (a refused character's rows
    // are still read, for the hooks that ask; nothing of them is put in use, moved or saved: ActivateIdentityEquipment and SaveIdentity ask it too)
    IsLoginRefused(player);
    // MW-DEV chunk R2 (R2-PLAN A1): the character's row, the old save slots (MW-DEV chunk R3: a read-only record, no picker), then every made identity's
    // summary, before the login's repair (which may link a class to one of them) and the identity's own rows; then the job history from the summaries
    // MW-DEV chunk R3 (R3-PLAN P5, research 15e D531): no identity is picked here.  IdentityID stays 0 (the empty identity) unless a Ragnarok class is
    // active (SelectActiveClassIdentityAtLoad: its link, the Primary's first); LoadIdentityRows then reads that identity, or only what the empty one has
    LoadIdentityCharacter(player, *identity);
    LoadIdentitySlotRecord(player);
    LoadIdentitySummaries(player, *identity);
    LoadIdentityLook(player, *identity);
    SelectActiveClassIdentityAtLoad(player, *identity); // MW-DEV stage 10 chunk 10.3: with a Ragnarok class active, its identity (ROWOW_ClassHandler.cpp)
    LoadIdentityRows(player, *identity);
    player->MarkCurrenciesChanged(); // MW-DEV 77: the zeny pool and the made identities are known now (Midgard's currency row)
    return identity;
}

bool ROWOWMod::HasMidgardPathfinder(Player const* player) const
{
    return player != nullptr && player->HasAchieved(ROWOW_ACHIEVEMENT_MIDGARD_PATHFINDER) == true;
}

bool ROWOWMod::HasMidgardWayfarer(Player const* player) const
{
    return player != nullptr && player->HasAchieved(ROWOW_ACHIEVEMENT_MIDGARD_WAYFARER) == true;
}

bool ROWOWMod::HasMidgardWorldwalker(Player const* player) const
{
    return player != nullptr && player->HasAchieved(ROWOW_ACHIEVEMENT_MIDGARD_WORLDWALKER) == true;
}

uint32 ROWOWMod::GetHighestBaseLevel(Player* player)
{
    // The identity in use, and the summary of each other made identity (MW-DEV chunk R2: in a save slot or not; read at load, kept at each put away)
    ROWOWIdentity* identity = GetIdentity(player);
    uint32 highestBaseLevel = identity->Exists == true ? identity->BaseLevel : 0;
    for (auto const& summaryPair : GetIdentitySummaries(player)->ByID)
        if (summaryPair.first != identity->IdentityID)
            highestBaseLevel = std::max(highestBaseLevel, summaryPair.second.Facts.BaseLevel);
    return highestBaseLevel;
}

bool ROWOWMod::IsMidgardWorldwalkerJob(uint16 jobID, uint32 jobLevel) const
{
    // A Transcendent second job (JOBL_UPPER and JOBL_2: Lord Knight .. Gypsy, and the Peco forms) at its max Job level, 70 in the job database.  Not
    // Gunslinger or Ninja (also 70, but no Transcendent jobs), nor Star Gladiator or Soul Linker (second jobs, not Transcendent)
    ROWOWJob const* job = GetJob(jobID);
    if (job == nullptr || job->IsUpper == false || job->IsBaby == true || jobLevel < job->MaxJobLevel)
        return false;
    int64 mapID = PCJobIDToMapID(jobID);
    return mapID >= 0 && (uint64(mapID) & ROWOW_JOBL_2) != 0;
}

bool ROWOWMod::HasMidgardWorldwalkerJob(Player* player)
{
    // The identity in use, and the summary of each other made identity, as GetHighestBaseLevel
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->Exists == true && IsMidgardWorldwalkerJob(identity->JobID, identity->JobLevel) == true)
        return true;
    for (auto const& summaryPair : GetIdentitySummaries(player)->ByID)
        if (summaryPair.first != identity->IdentityID && IsMidgardWorldwalkerJob(summaryPair.second.Facts.JobID, summaryPair.second.Facts.JobLevel) == true)
            return true;
    return false;
}

void ROWOWMod::GrantMidgardAchievements(Player* player)
{
    if (IsEnabled == false || player == nullptr || player->GetSession() == nullptr)
        return;
    uint32 baseLevel = GetHighestBaseLevel(player);
    bool hasWorldwalkerJob = HasMidgardWorldwalkerJob(player);
    // Every one of the three reached is given at once, however it was reached (one level or many, by exp or a GM command).  Held back
    // for UpdateMidgardAchievementCheck while one can't be earned properly:
    // - in GM mode the core refuses achievements (with a chat message);
    // - while the login loads (an arrival in the RO world at login checks here from inside the core's map add) the core completes it on the server
    //   but sends the client nothing (AchievementMgr::SendAchievementEarned), and the client was already sent the full achievement list, so it only
    //   saw the achievement after the next login (Follow-up 5: "Pathfinder only appeared after a relog").  The check after the loading has the
    //   toast and the achievement window in step at once
    if (baseLevel < ROWOW_ACHIEVEMENT_MIDGARD_PATHFINDER_BASE_LEVEL && hasWorldwalkerJob == false)
        return;
    if (player->IsGameMaster() == true || player->GetSession()->PlayerLoading() == true)
    {
        GetIdentity(player)->IsMidgardAchievementCheckPending = true;
        return;
    }
    std::pair<uint32, bool> const achievementIDsAndReached[] =
    {
        { ROWOW_ACHIEVEMENT_MIDGARD_PATHFINDER, baseLevel >= ROWOW_ACHIEVEMENT_MIDGARD_PATHFINDER_BASE_LEVEL },
        { ROWOW_ACHIEVEMENT_MIDGARD_WAYFARER, baseLevel >= ROWOW_ACHIEVEMENT_MIDGARD_WAYFARER_BASE_LEVEL },
        { ROWOW_ACHIEVEMENT_MIDGARD_WORLDWALKER, hasWorldwalkerJob },
    };
    for (auto const& achievementIDAndReached : achievementIDsAndReached)
    {
        if (achievementIDAndReached.second == false || player->HasAchieved(achievementIDAndReached.first) == true)
            continue;
        AchievementEntry const* achievementEntry = sAchievementStore.LookupEntry(achievementIDAndReached.first);
        if (achievementEntry == nullptr)
        {
            LOG_ERROR("module.ROWOW", "ROWOWMod::GrantMidgardAchievements error, no achievement with ID {} exists (base level {} of {})", achievementIDAndReached.first,
                baseLevel, player->GetName());
            continue;
        }
        player->CompletedAchievement(achievementEntry);
    }
}

void ROWOWMod::UpdateMidgardAchievementCheck(Player* player)
{
    // A check GrantMidgardAchievements held back, made in the first update the character can earn them: just after the login's loading, or once
    // GM mode is off (.gm off grants what .ro level gave in GM mode, with no relog)
    ROWOWIdentity* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (identity == nullptr || identity->IsMidgardAchievementCheckPending == false || player->IsInWorld() == false || player->GetSession() == nullptr ||
        player->GetSession()->PlayerLoading() == true || player->IsGameMaster() == true)
        return;
    identity->IsMidgardAchievementCheckPending = false;
    CheckMidgardAchievements(player);
}

void ROWOWMod::LoadLastIdentityID()
{
    // The slots' identity IDs go on from the highest given (startup, before any session)
    if (QueryResult result = CharacterDatabase.Query("SELECT MAX(`identity`) FROM `mod_rowow_identity_slot` WHERE `identity` >= {}", ROWOW_IDENTITY_ID_SLOT_START))
        if (result->Fetch()[0].IsNull() == false)
            LastIdentityID = std::max<uint32>(result->Fetch()[0].Get<uint32>(), ROWOW_IDENTITY_ID_SLOT_START - 1);
    // MW-DEV stage 10 chunk 10.3: and the Ragnarok classes' identities, which may be in no save slot (Q7: a class taken new gets an ID from the same run)
    if (QueryResult result = CharacterDatabase.Query("SELECT MAX(`identity`) FROM `mod_rowow_class_identity` WHERE `identity` >= {}", ROWOW_IDENTITY_ID_SLOT_START))
        if (result->Fetch()[0].IsNull() == false)
            LastIdentityID = std::max<uint32>(result->Fetch()[0].Get<uint32>(), LastIdentityID.load());
    // MW-DEV chunk R1: and the placement rows, the one place an identity a GM unlinked (in no save slot, no link) is still named, so its ID is never given
    // out again
    if (QueryResult result = CharacterDatabase.Query("SELECT MAX(`identity`) FROM `mod_rowow_identity_placement` WHERE `identity` >= {}", ROWOW_IDENTITY_ID_SLOT_START))
        if (result->Fetch()[0].IsNull() == false)
            LastIdentityID = std::max<uint32>(result->Fetch()[0].Get<uint32>(), LastIdentityID.load());
    // MW-DEV chunk W3a (review S6): and the carried-set cut's markers and pending rows, which outlive an identity's slot, link and placement rows (a reset,
    // a GM unlink), so an ID with a marker or a pending set is never given to a new identity
    if (AreCarriedSetCutTablesReady() == true)
        for (char const* table : { "mod_rowow_identity_carried_migration", "mod_rowow_identity_carried_pending" })
            if (QueryResult result = CharacterDatabase.Query("SELECT MAX(`identity`) AS `last` FROM `{}` WHERE `identity` >= {}", table, ROWOW_IDENTITY_ID_SLOT_START))
                if (result->Fetch()[0].IsNull() == false)
                    LastIdentityID = std::max<uint32>(result->Fetch()[0].Get<uint32>(), LastIdentityID.load());
    // MergedWorlds devops (DevOpsNotes/plan.md section 22): in a rollover window the old release's process still gives out IDs from
    // the number just read, so this process starts a block above it
    if (sMWStandby->BesideOutgoing() == true)
        LastIdentityID += ROWOW_ROLLOVER_ID_BLOCK;
}

void ROWOWMod::LoadIdentityCharacter(Player* player, ROWOWIdentity& identity)
{
    // The identities' shared zeny (mod_rowow_identity_character), with the head and the options they share.  A character from before the slots has no
    // row: its identity, if it has one, is slot 1's (its ID is the character's GUID), and its zeny the shared zeny.  MW-DEV chunk R3 (R3-PLAN C1): the
    // slot column is the old picker's last pick, a read-only record: read into the summaries' record (GetDefault: GetIdentitySummaries would enter
    // GetIdentity again), never written (SaveIdentity's upsert leaves it as it is)
    ObjectGuid::LowType guid = player->GetGUID().GetCounter();
    ROWOWIdentitySummaries* summaries = player->CustomData.GetDefault<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
    summaries->RecordedPick = 1;
    identity.IsZenyShared = false;
    identity.IsHairShared = false;
    identity.SpriteJobID = -1;
    identity.IsPecoMountLookEnabled = true;
    identity.IsAutolootEnabled = false;
    identity.IsWarcraftHPRegen = true;
    identity.IsFiveSecondRuleSPRegen = true;
    // MW-DEV4 66g-2 (66g2-PLAN 7; O-292 b): `hidden_looks` is no longer read or written (world 1's hidden slots on the core replace it; the column stays)
    if (QueryResult result = CharacterDatabase.Query("SELECT `slot`, `zeny`, `hair_style`, `hair_color`, `sprite_job`, `peco_mount_look`, `autoloot`, `hp_regen_type`, `sp_regen_rule` FROM `mod_rowow_identity_character` WHERE `guid` = {}", guid))
    {
        Field* fields = result->Fetch();
        summaries->RecordedPick = uint8(std::clamp<uint32>(fields[0].Get<uint8>(), 1, ROWOW_IDENTITY_SLOT_COUNT));
        identity.Zeny = fields[1].Get<uint32>();
        identity.IsZenyShared = true;
        // The head its slots share (style 0: none yet, the slot in use has its own row's then, as before the shared head)
        if (fields[2].Get<uint8>() != 0)
        {
            identity.HairStyle = fields[2].Get<uint8>();
            identity.HairColor = fields[3].Get<uint8>();
            identity.IsHairShared = true;
        }
        identity.SpriteJobID = fields[4].Get<int16>();
        identity.IsPecoMountLookEnabled = fields[5].Get<uint8>() != 0;
        identity.IsAutolootEnabled = fields[6].Get<uint8>() != 0;
        identity.IsWarcraftHPRegen = fields[7].Get<uint8>() == 0;
        identity.IsFiveSecondRuleSPRegen = fields[8].Get<uint8>() != 0;
    }
}

void ROWOWMod::LoadIdentitySlotRecord(Player* player)
{
    // MW-DEV chunk R3 (R3-PLAN C1, P7): the old save slots, a read-only record (mod_rowow_identity_slot: never written since R3; only the character delete
    // removes a deleted character's rows).  Each slot's identity (slot 1's is always the character's GUID), and the old pick (LoadIdentityCharacter's)
    // normalised as the old picker did: a pick whose slot row is missing is slot 1 (R3-DESIGN-CHECK S7; as CUT's FindIdentityInUse).  No names are kept
    ObjectGuid::LowType guid = player->GetGUID().GetCounter();
    ROWOWIdentitySummaries* summaries = player->CustomData.GetDefault<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
    summaries->RecordedSlotIdentityIDs.fill(0);
    summaries->RecordedSlotIdentityIDs[0] = guid;
    if (QueryResult result = CharacterDatabase.Query("SELECT `slot`, `identity` FROM `mod_rowow_identity_slot` WHERE `guid` = {}", guid))
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 slot = fields[0].Get<uint8>();
            if (slot < 2 || slot > ROWOW_IDENTITY_SLOT_COUNT) // (Slot 1's is always the character's GUID)
                continue;
            summaries->RecordedSlotIdentityIDs[slot - 1] = fields[1].Get<uint32>();
        } while (result->NextRow());
    }
    if (summaries->RecordedPick < 1 || summaries->RecordedPick > ROWOW_IDENTITY_SLOT_COUNT || summaries->RecordedSlotIdentityIDs[summaries->RecordedPick - 1] == 0)
        summaries->RecordedPick = 1;
}

void ROWOWMod::LoadIdentitySummaries(Player* player, ROWOWIdentity& identity)
{
    // MW-DEV chunk R2 (R2-PLAN A1, C2, C3): every made identity's summary, in a save slot or not: the IDs of GetCharacterIdentityIDs without the cut
    // markers (W3a 415fbd3: a marker may name another character's identity, which must never count here); the identity picked is always one of them (its
    // slot row's, or the GUID: R2-REVIEW N6).  Its
    // job, levels, base exp and the Valkyrie's memo (ADVJOB, kept in lowercase by SetIdentityVariable) in one read, as the slot list's lines were (R1's
    // fix batch, R1-REVIEW S2: PickAdoptedClassIdentity reads them on the map thread).  Written straight into the object (GetDefault: GetIdentitySummaries
    // would enter GetIdentity again); IsLoaded is set here only, and nothing clears it (the profile-swap reload keeps the Player: R2-DESIGN-CHECK S1)
    ObjectGuid::LowType guid = player->GetGUID().GetCounter();
    ROWOWIdentitySummaries* summaries = player->CustomData.GetDefault<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
    summaries->ByID.clear();
    summaries->IsLoaded = true;
    std::vector<ObjectGuid::LowType> identityIDs = GetCharacterIdentityIDs(guid, false);
    std::string idList;
    for (ObjectGuid::LowType identityID : identityIDs)
        idList += fmt::format("{}{}", idList.empty() == true ? "" : ",", identityID);
    if (idList.empty() == true)
        return;
    // MW-DEV chunk R3 (R3-PLAN C6, N12; R3-DESIGN-CHECK S10): the positions too (save, last, return), and the head of the old pick's identity
    ObjectGuid::LowType const recordedPickID = summaries->GetRecordedPickIdentityID();
    if (QueryResult result = CharacterDatabase.Query("SELECT i.`guid`, i.`job`, i.`job_level`, i.`zeny`, i.`base_level`, i.`base_exp`, v.`value`, i.`hair_style`, i.`hair_color`, "
        "i.`save_map`, i.`save_x`, i.`save_y`, i.`save_z`, i.`save_o`, i.`last_map`, i.`last_x`, i.`last_y`, i.`last_z`, i.`last_o`, i.`return_map`, i.`return_x`, i.`return_y`, "
        "i.`return_z`, i.`return_o`, i.`skill_points`, i.`job_exp` FROM `mod_rowow_identity` i LEFT JOIN `mod_rowow_identity_variable` v ON v.`guid` = i.`guid` AND LOWER(v.`name`) = 'advjob' AND "
        "v.`index` = 0 WHERE i.`guid` IN ({})", idList))
    {
        do
        {
            Field* fields = result->Fetch();
            ObjectGuid::LowType identityID = fields[0].Get<uint32>();
            ROWOWIdentitySummary& summary = summaries->ByID[identityID];
            summary.IdentityID = identityID;
            summary.Facts.IsMade = true;
            summary.Facts.JobID = fields[1].Get<uint16>();
            summary.Facts.JobLevel = fields[2].Get<uint8>();
            summary.Facts.BaseLevel = fields[4].Get<uint8>();
            summary.Facts.BaseExp = fields[5].Get<uint32>();
            summary.Facts.AdvJobID = fields[6].IsNull() == true ? 0 : uint32(std::clamp<int64>(fields[6].Get<int64>(), 0, int64(0xFFFFFFFF)));
            ReadPosition(fields, 9, summary.SavePoint);
            ReadPosition(fields, 14, summary.LastPosition);
            ReadPosition(fields, 19, summary.ReturnPosition);
            summary.SkillPoints = fields[24].Get<uint16>(); // MW-DEV chunk 35-R1b (35R1b-PLAN 2.1): kind 5 of its row; last, after the positions' fixed indices
            summary.JobExp = fields[25].Get<uint32>();
            // From before the shared zeny and head (a character with no mod_rowow_identity_character row, or one with no head in it): the identity's own
            // are the shared ones.  MW-DEV chunk R3 (R3-PLAN N12; R3-DESIGN-CHECK S7): the old pick's identity (the record's, normalised), which is the
            // identity the old rule had in use at this point (the zeny was read here before R3 too, before the active class's link was chosen).  The head
            // was its row's only while no Ragnarok class is active (else LoadIdentityRows reads the link's own row, as before), so it is taken here only
            // then.  Marked shared, so the first swap carries them (SwapIdentityInUse) and the first save writes them to the character's row.  (Head style
            // 0 is no head: nothing is taken)
            if (identityID == recordedPickID)
            {
                if (identity.IsZenyShared == false)
                {
                    identity.Zeny = fields[3].Get<uint32>();
                    identity.IsZenyShared = true;
                }
                if (identity.IsHairShared == false && fields[7].Get<uint8>() != 0 && GetActiveROClassID(player) == 0)
                {
                    identity.HairStyle = fields[7].Get<uint8>();
                    identity.HairColor = fields[8].Get<uint8>();
                    identity.IsHairShared = true;
                }
            }
        } while (result->NextRow());
    }
    // Which of them have learned Riding (HasLearnedPecoRiding: a Peco rider's sprite on a WoW ground mount, whichever identity is in use).  A row counts
    // only for a job that has Riding on its tree, as the skill itself does (PCCheckSkill)
    if (QueryResult result = CharacterDatabase.Query("SELECT `guid` FROM `mod_rowow_identity_skill` WHERE `guid` IN ({}) AND `skill_id` = {} AND `level` > 0", idList,
        ROWOW_SKILL_KN_RIDING))
    {
        do
        {
            auto summaryIter = summaries->ByID.find(result->Fetch()[0].Get<uint32>());
            if (summaryIter != summaries->ByID.end() && GetSkillTreeEntry(summaryIter->second.Facts.JobID, ROWOW_SKILL_KN_RIDING) != nullptr)
                summaryIter->second.HasRiding = true;
        } while (result->NextRow());
    }
}

std::vector<ObjectGuid::LowType> ROWOWMod::GetCharacterIdentityIDs(ObjectGuid::LowType guid, bool withCutMarkers)
{
    // MW-DEV chunk R2 (research 15e 6.4, D526; R2-PLAN C3 a): the character's GUID (slot 1's identity, also from before the slots) first, then the
    // identities of its save slot rows (a read-only record), its links and its placement rows (one a GM unlinked is named nowhere else), in one read by
    // each table's guid index; withCutMarkers (the character delete only) adds the identities W3a's cut marked as the character's.  Blocking reads
    std::vector<ObjectGuid::LowType> identityIDs = { guid };
    auto addID = [&identityIDs](ObjectGuid::LowType identityID)
    {
        if (identityID != 0 && std::find(identityIDs.begin(), identityIDs.end(), identityID) == identityIDs.end())
            identityIDs.push_back(identityID);
    };
    if (QueryResult result = CharacterDatabase.Query("SELECT `identity` FROM `mod_rowow_identity_slot` WHERE `guid` = {} UNION SELECT `identity` FROM `mod_rowow_class_identity` "
        "WHERE `guid` = {} UNION SELECT `identity` FROM `mod_rowow_identity_placement` WHERE `guid` = {}", guid, guid, guid))
    {
        do
            addID(result->Fetch()[0].Get<uint32>());
        while (result->NextRow());
    }
    if (withCutMarkers == true && HasCarriedSetCutMarkers() == true) // (read on first use: the purge of deleted characters runs before OnStartup, W3a review M1)
    {
        if (QueryResult result = CharacterDatabase.Query("SELECT `identity` FROM `mod_rowow_identity_carried_migration` WHERE `guid` = {}", guid))
        {
            do
                addID(result->Fetch()[0].Get<uint32>());
            while (result->NextRow());
        }
    }
    return identityIDs;
}

std::vector<ObjectGuid::LowType> ROWOWMod::GetCharacterIdentitySet(Player* player)
{
    // MW-DEV chunk R2 (R2-PLAN C3 b): memory only, in this order: the old save slots' IDs (MW-DEV chunk R3: the read-only record, the same set), the
    // links, the summaries (made identities) and the identity in use.  An identity named only by a placement row and never made is in none of them: the
    // GM paths that need it add the rows they read (R2-DESIGN-CHECK M1)
    ROWOWIdentity* identity = GetIdentity(player);
    ROWOWClassLinks* links = GetClassLinks(player);
    ROWOWIdentitySummaries const* summaries = GetIdentitySummaries(player);
    std::vector<ObjectGuid::LowType> identityIDs;
    auto addID = [&identityIDs](ObjectGuid::LowType identityID)
    {
        if (identityID != 0 && std::find(identityIDs.begin(), identityIDs.end(), identityID) == identityIDs.end())
            identityIDs.push_back(identityID);
    };
    for (ObjectGuid::LowType recordedID : summaries->RecordedSlotIdentityIDs)
        addID(recordedID);
    for (auto const& linkPair : links->LinksByClassID)
        addID(linkPair.second.IdentityID);
    for (auto const& summaryPair : summaries->ByID)
        addID(summaryPair.first);
    addID(identity->IdentityID);
    return identityIDs;
}

ROWOWIdentitySummaries* ROWOWMod::GetIdentitySummaries(Player* player)
{
    // MW-DEV chunk R2 (R2-DESIGN-CHECK S4): the identity first, so the summaries load where the identity's load runs (GetIdentity), then the object it
    // loaded.  No reader makes the object any other way
    GetIdentity(player);
    return player->CustomData.GetDefault<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
}

void ROWOWMod::UpdateIdentitySummary(Player* player, ROWOWIdentity const& identity)
{
    // MW-DEV chunk R2 (R2-PLAN A13; R2-DESIGN-CHECK M2): the identity being put away, by its ID, whatever save slot it is in or none: upserted from memory
    // when made (as fresh as its save, queued in the same step), erased when not (a reset one, a slot never made).  SwapIdentityInUse's, the world thread
    if (identity.IdentityID == 0)
        return;
    MarkROProgression(player); // MW-DEV chunk 35-R1b (M7): a row whose identity is not in use reads its summary (FillROProgressionSummary)
    MarkClassBook(player); // MW-DEV 68b (PLAN-68b S1): a summary kept (a put away, an identity made: waiting and stages read it)
    ROWOWIdentitySummaries* summaries = GetIdentitySummaries(player);
    if (identity.Exists == false)
    {
        summaries->ByID.erase(identity.IdentityID);
        return;
    }
    ROWOWIdentitySummary& summary = summaries->ByID[identity.IdentityID];
    summary.IdentityID = identity.IdentityID;
    summary.Facts = ROWOWIdentityFacts();
    summary.Facts.IsMade = true;
    summary.Facts.JobID = identity.JobID;
    summary.Facts.BaseLevel = identity.BaseLevel;
    summary.Facts.BaseExp = identity.BaseExp;
    summary.Facts.JobLevel = identity.JobLevel;
    summary.Facts.AdvJobID = uint32(std::clamp<int64>(GetIdentityVariable(identity, "ADVJOB"), 0, int64(0xFFFFFFFF)));
    summary.HasRiding = PCCheckOwnSkill(identity, ROWOW_SKILL_KN_RIDING) > 0; // MW-DEV chunk 31-B23 (S8 c): its own Riding, never a lent one
    summary.SavePoint = identity.SavePoint; // MW-DEV chunk R3 (R3-PLAN C6, R3-DESIGN-CHECK S10)
    summary.LastPosition = identity.LastPosition;
    summary.ReturnPosition = identity.ReturnPosition;
    summary.SkillPoints = identity.SkillPoints; // MW-DEV chunk 35-R1b (35R1b-PLAN 2.1)
    summary.JobExp = identity.JobExp;
}

void ROWOWMod::SaveIdentityCharacterColumns(ROWOWIdentity& identity, char const* updateClause)
{
    // MW-DEV chunk R2's fix batch (R2-REVIEW S1; research 15e 5.1 "SaveIdentity, option writers: upsert without slot"): an option writer's (and
    // SaveSharedHair's) write of the character's row.  An existing row gets only the columns of updateClause ("`col` = VALUES(`col`), ...").  A character
    // with no row yet (since R2 an option may be set with the only made identity in no save slot, never saved by this character: a converter import) gets
    // one with what it shares now, as SaveIdentity's upsert writes it, the slot left to its default (1): the zeny (none shared yet: the zeny a first
    // identity starts with, SwapIdentityInUse's rule: 0 only when StartZeny is 0, as in today's data), the head only once shared, the job sprite and the options.  Written at
    // once, on its own, as the UPDATEs before it were
    if (identity.IsZenyShared == false)
    {
        identity.Zeny = StartZeny;
        identity.IsZenyShared = true;
    }
    CharacterDatabase.Execute("{} ON DUPLICATE KEY UPDATE {}", GetIdentityCharacterRowInsert(identity, identity.Zeny), updateClause); // (MW-DEV chunk W4: the row's text shared)
}

std::string ROWOWMod::GetIdentityCharacterRowInsert(ROWOWIdentity const& identity, uint32 zeny) const
{
    // MW-DEV chunk W4 (W4-PLAN section 4): SaveIdentityCharacterColumns' first row, also AppendCharacterZeny's, so a first row is the same either way (the
    // head only once shared; the slot left to its default)
    return Acore::StringFormat("INSERT INTO `mod_rowow_identity_character` (`guid`, `zeny`, `hair_style`, `hair_color`, `sprite_job`, `peco_mount_look`, `autoloot`, "
        "`hp_regen_type`, `sp_regen_rule`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {})", identity.CharacterGUID, zeny,
        identity.IsHairShared == true ? identity.HairStyle : 0, identity.IsHairShared == true ? identity.HairColor : 0, identity.SpriteJobID,
        identity.IsPecoMountLookEnabled == true ? 1 : 0, identity.IsAutolootEnabled == true ? 1 : 0, identity.IsWarcraftHPRegen == true ? 0 : 1,
        identity.IsFiveSecondRuleSPRegen == true ? 1 : 0); // MW-DEV4 66g-2: no `hidden_looks` (its DEFAULT 0 for a first row)
}

void ROWOWMod::AppendCharacterZeny(Player* player, ROWOWIdentity const& identity, CharacterDatabaseTransaction trans) const
{
    // MW-DEV chunk W4 (W4-PLAN S5, S6; W4-DESIGN-CHECK S2): never a stale identity.Zeny in the form, where the live zeny is the money field (SaveIdentity
    // copies it back only at a save and at the leave)
    uint32 const zeny = identity.IsInForm == true ? player->GetMoney() : identity.Zeny;
    trans->Append("{} ON DUPLICATE KEY UPDATE `zeny` = VALUES(`zeny`)", GetIdentityCharacterRowInsert(identity, zeny));
}

char const* ROWOWMod::GetZenyAfterChange(Player* player, ROWOWIdentity const& identity, int64 delta, uint32& zeny)
{
    // MW-DEV chunk W4 (W4-PLAN section 4 "StartZeny rule", Revision 1; W4-DESIGN-CHECK M1, N3; Integrator I-1, I-2).  Not shared yet means no character
    // row was read and no fallback took an identity's zeny.  With any identity made, that identity's own zeny may still be in its identity row (R3 keeps
    // it for its first swap in): StartZeny here would make the zeny shared and lose it, so the change is refused.  With none made, the zeny a first
    // identity starts with (SaveIdentityCharacterColumns' rule) is the base.  Sums in 64 bits
    if (IsOutOfFormZenyLocked(player, identity) == true)
        return "Take that zeny in the Ragnarok Online world.";
    int64 const base = int64(GetOutOfFormZeny(player, identity)); // (fix batch S1: the base every read shows)
    int64 const result = base + delta;
    if (result < 0)
        return "You don't have enough zeny.";
    if (result >= int64(MAX_MONEY_AMOUNT)) // As ModifyMoney keeps the money field below it
        return "That's more money than you can hold.";
    zeny = uint32(result);
    return nullptr;
}

void ROWOWMod::CreditMailZeny(Player* player, ROWOWIdentity& identity, uint32 zeny, CharacterDatabaseTransaction trans)
{
    // MW-DEV chunk W4 (W4-PLAN S5): out of the form only (HandleMailTake checks it).  Memory first, then the absolute value into the caller's transaction,
    // which also writes the mail's money 0; every later save writes this zeny again (SaveIdentity, S6), so a failed commit is healed with the mail's 0
    identity.Zeny = zeny;
    identity.IsZenyShared = true;
    player->MarkCurrenciesChanged(); // MW-DEV 77: Midgard's currency row
    AppendCharacterZeny(player, identity, trans);
}

bool ROWOWMod::IsOutOfFormZenyLocked(Player* player, ROWOWIdentity const& identity)
{
    return identity.IsZenyShared == false && HasAnyIdentity(player, identity) == true;
}

uint32 ROWOWMod::GetOutOfFormZeny(Player* player, ROWOWIdentity const& identity)
{
    // MW-DEV chunk W4 fix batch (W4-REVIEW S1)
    if (identity.IsZenyShared == true || identity.Exists == true)
        return identity.Zeny;
    return HasOtherIdentity(player, identity) == true ? 0 : StartZeny;
}

uint32 ROWOWMod::GetZeny(Player* player)
{
    // MW-DEV chunk W4 (T227 b): the form first, by its flag (no load), as the money field is the zeny there.  Fix batch S1: out of it the zeny the next
    // change works from (GetOutOfFormZeny), so a script's Zeny, the storage corner and set Zeny agree
    if (IsInROForm(player) == true)
        return player->GetMoney();
    ROWOWIdentity* identity = GetIdentity(player);
    return GetOutOfFormZeny(player, *identity);
}

void ROWOWMod::AppendMidgardCurrency(Player* player, std::vector<MWCurrencyEntry>& entries)
{
    // MW-DEV 77 (PLAN-77): CustomData only, never GetIdentity or GetIdentitySummaries (they read the database)
    if (IsEnabled == false || player == nullptr)
        return;
    ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
    if (identity == nullptr || identity->IsLoaded == false || identity->AreRowsLoaded == false || summaries == nullptr || summaries->IsLoaded == false)
        return;
    MWCurrencyEntry entry;
    entry.world = MW_WORLD_MIDGARD;
    entry.currency = MW_CURRENCY_MIDGARD_ZENY;
    if (identity->IsInForm == true)
    {
        entry.flags = MW_CURRENCY_FLAG_IN_MONEY_FIELD;
        entry.amount = player->GetMoney(); // The money field is the zeny in the form (GetZeny)
    }
    else
    {
        // The pool: an identity made or sharing the zeny, or another made one (the summaries hold the made identities; HasOtherIdentity's rule)
        bool hasPool = identity->Exists == true || identity->IsZenyShared == true;
        for (auto const& summaryPair : summaries->ByID)
            if (summaryPair.first != identity->IdentityID)
                hasPool = true;
        if (hasPool == false)
            return;
        entry.amount = GetOutOfFormZeny(player, *identity); // The summaries are loaded, so its HasOtherIdentity reads memory
    }
    entries.push_back(entry);
}

bool ROWOWMod::ModifyZeny(Player* player, int64 delta, char const* why, char const** refusalOut)
{
    // MW-DEV chunk W4 (T227 b; W4-DESIGN-CHECK S4): in the form byte for byte what the callers did (the callers' amounts are int32)
    if (IsInROForm(player) == true)
        return player->ModifyMoney(int32(std::clamp<int64>(delta, -int64(INT32_MAX), int64(INT32_MAX))));
    if (delta == 0)
        return true;
    // Out of the form (I-3: the zeny purse).  M2: memory only, never a commit of its own: a script pays with items in the same step, which are saved at
    // the next save; the zeny is written by that save too (SaveIdentity: the full upsert for a made identity, S6 for the empty or an unmade one)
    if (IsLoginRefused(player) == true)
    {
        // (Fix batch N3: logged as the other refusals)
        LOG_INFO("module.ROWOW", "ModifyZeny: player {} ({}) out of the form, {}: {} zeny refused (refused at login)", player->GetName(), player->GetGUID().GetCounter(),
            why, delta);
        if (refusalOut != nullptr)
            *refusalOut = "Try again in a moment.";
        return false;
    }
    ROWOWIdentity* identity = GetIdentity(player);
    uint32 zeny = 0;
    if (char const* refusal = GetZenyAfterChange(player, *identity, delta, zeny))
    {
        LOG_INFO("module.ROWOW", "ModifyZeny: player {} ({}) out of the form, {}: {} zeny refused ({})", player->GetName(), player->GetGUID().GetCounter(), why, delta,
            refusal);
        if (refusalOut != nullptr)
            *refusalOut = refusal;
        return false;
    }
    uint32 const before = GetOutOfFormZeny(player, *identity); // (fix batch S1)
    identity->Zeny = zeny;
    identity->IsZenyShared = true;
    player->MarkCurrenciesChanged(); // MW-DEV 77: Midgard's currency row (in the form SetMoney marks it)
    LOG_INFO("module.ROWOW", "ModifyZeny: player {} ({}) out of the form, {}: {} zeny, {} -> {} (written at the next save)", player->GetName(),
        player->GetGUID().GetCounter(), why, delta, before, zeny);
    return true;
}

void ROWOWMod::LoadIdentityLook(Player* player, ROWOWIdentity& identity)
{
    // The jobs the character's identities are or have been.  What the made identities' jobs and the jobs leading to them lack is added (and written) now:
    // the identities from before the history, and a job set straight in the database.  MW-DEV chunk R2: every made identity's (the summaries, just
    // loaded; read straight from the object inside GetIdentity), in a save slot or not
    identity.JobHistoryJobIDs.clear();
    if (QueryResult result = CharacterDatabase.Query("SELECT `job` FROM `mod_rowow_identity_job_history` WHERE `guid` = {}", identity.CharacterGUID))
    {
        do
            identity.JobHistoryJobIDs.insert(result->Fetch()[0].Get<uint16>());
        while (result->NextRow());
    }
    for (auto const& summaryPair : player->CustomData.GetDefault<ROWOWIdentitySummaries>("ROWOWIdentitySummaries")->ByID)
        RecordJobHistory(player, identity, summaryPair.second.Facts.JobID);
}

void ROWOWMod::RecordJobHistory(Player* /*player*/, ROWOWIdentity& identity, uint16 jobID)
{
    // Kept for the character, whichever slot reached the job, and never taken back (a reset slot's jobs stay).  Written at once, on its own: the
    // identity's save may be long after, and an identity reset writes no row of the new one until it is made
    for (uint16 historyJobID : GetJobHistoryJobIDs(jobID))
        if (identity.JobHistoryJobIDs.insert(historyJobID).second == true)
            CharacterDatabase.Execute("INSERT IGNORE INTO `mod_rowow_identity_job_history` (`guid`, `job`) VALUES ({}, {})", identity.CharacterGUID, historyJobID);
}

bool ROWOWMod::HasAnyIdentity(Player* player, ROWOWIdentity const& identity)
{
    return identity.Exists == true || HasOtherIdentity(player, identity) == true;
}

bool ROWOWMod::HasOtherIdentity(Player* player, ROWOWIdentity const& identity)
{
    // MW-DEV chunk R2: the summaries of the made identities but the one in use (which reads the identity itself), in a save slot or not
    for (auto const& summaryPair : GetIdentitySummaries(player)->ByID)
        if (summaryPair.first != identity.IdentityID)
            return true;
    return false;
}

bool ROWOWMod::HasJobIllusion(ROWOWJob const* job, bool isMale) const
{
    return job != nullptr && IllusionSpellIDsByJobKey.find(GetIllusionJobKey(job->IllusionJobKey, isMale)) != IllusionSpellIDsByJobKey.end();
}

ROWOWJob const* ROWOWMod::GetIdentityLookJob(Player* player)
{
    return GetIdentityLookJob(player, *GetIdentity(player));
}

ROWOWJob const* ROWOWMod::GetIdentityLookJob(Player const* player, ROWOWIdentity const& identity) const
{
    // The job picked, while it's one the character has been and has a sprite in its gender (a gender change may leave it without one); else the job of
    // the slot in use.  A picked job is shown whatever slot is in use, one with no identity yet too.  MW-DEV4 66g-2: the identity given (const, no load)
    if (identity.SpriteJobID >= 0 && identity.JobHistoryJobIDs.find(uint16(identity.SpriteJobID)) != identity.JobHistoryJobIDs.end())
    {
        ROWOWJob const* spriteJob = GetJob(uint16(identity.SpriteJobID));
        if (HasJobIllusion(spriteJob, ROWOWGetOwnGender(player) == GENDER_MALE) == true)
            return spriteJob;
    }
    return identity.Exists == true ? GetJob(identity.JobID) : nullptr;
}

std::string ROWOWMod::GetIdentityLookJobKey(Player* player)
{
    ROWOWJob const* job = GetIdentityLookJob(player);
    return job != nullptr ? job->IllusionJobKey : std::string();
}

uint32 ROWOWMod::GetIdentityLookIllusionSpellID(Player* player, bool isRiding)
{
    return GetIdentityLookIllusionSpellID(player, GetIdentityLookJob(player), isRiding);
}

uint32 ROWOWMod::GetIdentityLookIllusionSpellID(Player const* player, ROWOWJob const* job, bool isRiding) const
{
    // The look's job in the character's gender: riding its Peco, the job's mounted body (R9.5; the converter's job key with "_riding") when the job
    // shown has one (a Knight shown as a Swordman rides unseen: the Swordman on foot).  MW-DEV4 66g-2: the job given (const)
    if (job == nullptr)
        return 0;
    bool isMale = ROWOWGetOwnGender(player) == GENDER_MALE;
    auto illusionSpellIDIter = IllusionSpellIDsByJobKey.end();
    if (isRiding == true)
        illusionSpellIDIter = IllusionSpellIDsByJobKey.find(GetIllusionJobKey(job->IllusionJobKey + "_riding", isMale));
    if (illusionSpellIDIter == IllusionSpellIDsByJobKey.end())
        illusionSpellIDIter = IllusionSpellIDsByJobKey.find(GetIllusionJobKey(job->IllusionJobKey, isMale));
    return illusionSpellIDIter != IllusionSpellIDsByJobKey.end() ? illusionSpellIDIter->second : 0;
}

uint32 ROWOWMod::GetIdentityLookHeadSpellID(Player* player)
{
    ROWOWIdentity const* identity = GetIdentity(player);
    return GetHeadSpellID(identity->HairStyle, identity->HairColor, ROWOWGetOwnGender(player) == GENDER_MALE);
}

std::vector<uint16> ROWOWMod::GetSpriteJobIDs(Player* player)
{
    // One job for each sprite the history's jobs have in the character's gender, lowest job ID first: a Baby looks as its normal job does, so the two
    // are one entry (named by the lowest, the normal job when it's there).  A transcendent first job has its own colors, so its own entry
    ROWOWIdentity* identity = GetIdentity(player);
    bool isMale = ROWOWGetOwnGender(player) == GENDER_MALE;
    std::vector<uint16> spriteJobIDs;
    std::unordered_set<std::string> jobKeys;
    for (uint16 jobID : identity->JobHistoryJobIDs)
    {
        ROWOWJob const* job = GetJob(jobID);
        if (HasJobIllusion(job, isMale) == false || jobKeys.insert(job->IllusionJobKey).second == false)
            continue;
        spriteJobIDs.push_back(jobID);
    }
    return spriteJobIDs;
}

bool ROWOWMod::SetSpriteJob(Player* player, int32 jobID)
{
    // Options > Interface > Ragnarok (.ro spritejob): -1 for the job of the slot in use, else a job of the history, kept as the job its sprite is listed
    // under.  With no identity in any slot there's nothing to show it on, so only -1 is taken
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false)
        return false;
    int32 spriteJobID = -1;
    if (jobID >= 0)
    {
        ROWOWJob const* job = jobID <= std::numeric_limits<uint16>::max() ? GetJob(uint16(jobID)) : nullptr;
        if (job == nullptr || HasAnyIdentity(player, *identity) == false || identity->JobHistoryJobIDs.find(uint16(jobID)) == identity->JobHistoryJobIDs.end())
            return false;
        for (uint16 listedJobID : GetSpriteJobIDs(player))
            if (GetJob(listedJobID)->IllusionJobKey == job->IllusionJobKey)
                spriteJobID = listedJobID;
        if (spriteJobID < 0) // No sprite in the character's gender
            return false;
    }
    if (spriteJobID != identity->SpriteJobID)
    {
        identity->SpriteJobID = spriteJobID;
        // Its row is there once an identity has been saved (every save writes it too); MW-DEV chunk R2's fix batch: else made now (SaveIdentityCharacterColumns)
        SaveIdentityCharacterColumns(*identity, "`sprite_job` = VALUES(`sprite_job`)"); // MW-DEV R2 fix batch (R2-REVIEW S1): an upsert
        if (player->IsInWorld() == true)
            RefreshROFormLook(player); // In the form, or out of it showing the Ragnarok identity (RefreshWorldIdentityLook)
    }
    SendSpriteJobsToClient(player);
    return true;
}

bool ROWOWMod::SetPecoMountLook(Player* player, bool isEnabled)
{
    // Options > Interface > Ragnarok (.ro pecomount, Nathan 2026-11-10): whether, out of Midgard, a Peco rider's job sprite on a ground mount shows
    // its Peco in the mount's place (IsPecoShownForMount; the default), or sits on the mount as any other sprite does.  The character's own choice,
    // kept with its look (what the others see changes with it), and nothing of Midgard's: there the Peco is the RO character's own option
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false || HasAnyIdentity(player, *identity) == false)
        return false;
    if (isEnabled != identity->IsPecoMountLookEnabled)
    {
        identity->IsPecoMountLookEnabled = isEnabled;
        // Its row is there once an identity has been saved (every save writes it too); MW-DEV chunk R2's fix batch: else made now (SaveIdentityCharacterColumns)
        SaveIdentityCharacterColumns(*identity, "`peco_mount_look` = VALUES(`peco_mount_look`)"); // MW-DEV R2 fix batch (R2-REVIEW S1): an upsert
        if (player->IsInWorld() == true)
            RefreshWorldIdentityLook(player); // On a mount now: the Peco or the mount at once
    }
    SendSpriteJobsToClient(player);
    return true;
}

bool ROWOWMod::SetAutoloot(Player* player, bool isEnabled)
{
    // Options > Interface > Ragnarok (.ro autoloot, Nathan 2026-11-10): a monster's drops the character has the loot priority on go straight into its
    // bags when they fit, instead of onto the ground (MobDropAutoloot).  The character's own choice, shared by its save slots as the Peco look is
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false || HasAnyIdentity(player, *identity) == false)
        return false;
    if (isEnabled != identity->IsAutolootEnabled)
    {
        identity->IsAutolootEnabled = isEnabled;
        // Its row is there once an identity has been saved (every save writes it too); MW-DEV chunk R2's fix batch: else made now (SaveIdentityCharacterColumns)
        SaveIdentityCharacterColumns(*identity, "`autoloot` = VALUES(`autoloot`)"); // MW-DEV R2 fix batch (R2-REVIEW S1): an upsert
    }
    SendSpriteJobsToClient(player);
    return true;
}

bool ROWOWMod::SetRegenOptions(Player* player, Optional<bool> isWarcraftHPRegen, Optional<bool> isFiveSecondRuleSPRegen)
{
    // Options > Interface > Ragnarok (.ro hpregen, .ro spregen, Nathan 2026-11-17): the HP Regen Type, Warcraft's out of combat regen or RO's
    // natural regen, and the five second rule SP regen on top of RO's (UpdateNaturalRegen).  The character's own choices, shared by its save
    // slots as autoloot is
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false || HasAnyIdentity(player, *identity) == false)
        return false;
    bool isChanged = false;
    if (isWarcraftHPRegen.has_value() == true && *isWarcraftHPRegen != identity->IsWarcraftHPRegen)
    {
        identity->IsWarcraftHPRegen = *isWarcraftHPRegen;
        identity->RegenHPTimer = 0;
        isChanged = true;
    }
    if (isFiveSecondRuleSPRegen.has_value() == true && *isFiveSecondRuleSPRegen != identity->IsFiveSecondRuleSPRegen)
    {
        identity->IsFiveSecondRuleSPRegen = *isFiveSecondRuleSPRegen;
        isChanged = true;
    }
    // Its row is there once a slot has had an identity (every save writes it too)
    if (isChanged == true)
        SaveIdentityCharacterColumns(*identity, "`hp_regen_type` = VALUES(`hp_regen_type`), `sp_regen_rule` = VALUES(`sp_regen_rule`)"); // MW-DEV R2 fix batch (S1)
    SendSpriteJobsToClient(player);
    return true;
}

bool ROWOWMod::IsLookHidden(Player* player, uint32 equipPositions)
{
    // MW-DEV4 66g-2 (66g2-PLAN 2.4; D804, Q9; O-292 b; G7 server half): world 1's hidden slots on the core (the wardrobe's Midgard hide, 66h/66i) replace
    // HiddenLookMask.  Each head or garment position, normal or costume, is its look slot by R8b's table (GetROEquipGroupOfLocations, one position at a
    // time: given several it answers only the first), so a hidden slot hides the item and the costume in it alike.  An item taking several slots (a
    // helm over the upper and middle headgear) is hidden by any of them, as before
    static uint32 const LookPositions[] =
    {
        ROWOW_EQUIP_POSITION_HEAD_TOP, ROWOW_EQUIP_POSITION_HEAD_MID, ROWOW_EQUIP_POSITION_HEAD_LOW, ROWOW_EQUIP_POSITION_GARMENT,
        ROWOW_EQUIP_POSITION_COSTUME_HEAD_TOP, ROWOW_EQUIP_POSITION_COSTUME_HEAD_MID, ROWOW_EQUIP_POSITION_COSTUME_HEAD_LOW, ROWOW_EQUIP_POSITION_COSTUME_GARMENT,
    };
    if (player == nullptr)
        return false;
    for (uint32 position : LookPositions)
    {
        if ((equipPositions & position) == 0)
            continue;
        uint8 const lookSlot = GetROEquipGroupOfLocations(position);
        if (lookSlot < MW_APPEARANCE_SLOTS && player->GetAppliedLook(MW_WORLD_MIDGARD, lookSlot).hidden == true)
            return true;
    }
    return false;
}

void ROWOWMod::SendSpriteJobsToClient(Player* player)
{
    // ROWOWSPRITE: "<1 with an identity in any save slot, else 0><tab><the job picked, -1 for the job of the slot in use><tab><1 while the Peco is
    // shown in a ground mount's place out of Midgard, 0 with the mount shown as it is><tab><1 with autoloot on, else 0><tab><HP Regen Type, 0 Warcraft or 1
    // Ragnarok><tab><1 with the five second rule SP regen on, else 0>", then for each job that may be picked "<tab><job ID>:<job
    // name>" (the name with spaces for rAthena's underscores).  A job picked that can't be shown now is told as -1.  Sent when asked for (.ro
    // spritejob), each time the client's interface has loaded (ROWOW_IdentityServerScript), on every arrival (CompleteROFormChange) and whenever
    // it changes
    ROWOWIdentity* identity = GetIdentity(player);
    std::vector<uint16> spriteJobIDs = GetSpriteJobIDs(player);
    int32 spriteJobID = -1;
    for (uint16 jobID : spriteJobIDs)
        if (int32(jobID) == identity->SpriteJobID)
            spriteJobID = identity->SpriteJobID;
    std::string addonMessage = fmt::format("ROWOWSPRITE\t{}\t{}\t{}\t{}\t{}\t{}", HasAnyIdentity(player, *identity) == true ? 1 : 0, spriteJobID, identity->IsPecoMountLookEnabled == true ? 1 : 0,
        identity->IsAutolootEnabled == true ? 1 : 0, identity->IsWarcraftHPRegen == true ? 0 : 1, identity->IsFiveSecondRuleSPRegen == true ? 1 : 0);
    for (uint16 jobID : spriteJobIDs)
    {
        addonMessage += fmt::format("\t{}:{}", jobID, GetJobDisplayName(jobID));
    }
    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_ADDON, nullptr, nullptr, addonMessage);
    player->SendDirectMessage(&data);
}

void ROWOWMod::LoadIdentityRows(Player* player, ROWOWIdentity& slotIdentity)
{
    // The identity in use, keyed by its ID.  Its zeny is the identities' shared zeny (LoadIdentityCharacter, LoadIdentitySummaries), not its row's.
    // MW-DEV chunk R3 (R3-PLAN N8; R3-DESIGN-CHECK S2): the empty identity (ID 0, D531) reads no row (none is keyed by 0), but still gets the account's
    // variables (LoadIdentityScriptVariables reads no identity's for 0), which the next identity takes over, and ActivateIdentityEquipment's "not made"
    // answer: the world equipment set the core put in use at load is put away, so no set is worn under the empty identity
    ROWOWIdentity* identity = &slotIdentity;
    uint32 guid = identity->IdentityID;
    // MW-DEV chunk 35-R1b (M6): the identity in use's values, read now (both exits below; a mark is a flag the next second's build reads, so its place in
    // a call does not matter).  At login the player is not in the world yet: the first send after the login covers it as well
    MarkROProgression(player);
    // MW-DEV stage 10 chunk 10.3: the Ragnarok class it is linked to, and its record compared with it by the player's own next update (the drift guard:
    // a load can be lazy, on another thread, where the class set is not to be touched; ROWOW_ClassHandler.cpp CheckClassProgressAtLoad)
    identity->ClassID = GetIdentityClassID(player, guid);
    if (identity->ClassID != 0)
        GetClassLinks(player)->IsCheckPending = true;
    // MW-DEV chunk W3a (review M1): its marker, read before the row (a reset deletes the row but keeps the marker)
    ReadCarriedSetCutMarkers(player, *identity);
    QueryResult result;
    if (guid != 0)
        result = CharacterDatabase.Query("SELECT `job`, `base_level`, `base_exp`, `job_level`, `job_exp`, `status_points`, `skill_points`, `str`, `agi`, `vit`, `int`, `dex`, `luk`, "
            "`hp`, `sp`, `zeny`, `save_map`, `save_x`, `save_y`, `save_z`, `save_o`, `last_map`, `last_x`, `last_y`, `last_z`, `last_o`, `return_map`, `return_x`, `return_y`, "
            "`return_z`, `return_o`, `hair_style`, `hair_color`, `in_form`, `option`, `fame`, `carried_set` FROM `mod_rowow_identity` WHERE `guid` = {}", guid);
    if (!result)
    {
        // A new identity (or the empty one) shares its account's variables: a # variable set before its first save must not rewrite them from an empty set
        LoadIdentityScriptVariables(player, *identity);
        ActivateIdentityEquipment(player, *identity); // None worn: the set in use before it is put away
        identity->AreRowsLoaded = true; // MW-DEV chunk R1 batch 2 (N4): read, none there (not made yet)
        return;
    }
    Field* fields = result->Fetch();
    identity->Exists = true;
    identity->JobID = fields[0].Get<uint16>();
    identity->BaseLevel = fields[1].Get<uint8>();
    identity->BaseExp = fields[2].Get<uint32>();
    identity->JobLevel = fields[3].Get<uint8>();
    identity->JobExp = fields[4].Get<uint32>();
    identity->StatusPoints = fields[5].Get<uint16>();
    identity->SkillPoints = fields[6].Get<uint16>();
    for (uint8 statIndex = 0; statIndex < ROWOW_STAT_COUNT; statIndex++)
        identity->Stats[statIndex] = fields[7 + statIndex].Get<uint16>();
    identity->HP = fields[13].Get<uint32>();
    identity->SP = fields[14].Get<uint32>();
    if (identity->IsZenyShared == false)
    {
        identity->Zeny = fields[15].Get<uint32>();
        identity->IsZenyShared = true;
    }
    ReadPosition(fields, 16, identity->SavePoint);
    ReadPosition(fields, 21, identity->LastPosition);
    ReadPosition(fields, 26, identity->ReturnPosition);
    if (identity->IsHairShared == false) // From before the slots' shared head: its own row's, the character's from its next save
    {
        identity->HairStyle = fields[31].Get<uint8>();
        identity->HairColor = fields[32].Get<uint8>();
    }
    identity->WasInFormAtLoad = fields[33].Get<uint8>() != 0;
    identity->Option = fields[34].Get<uint32>();
    identity->Fame = fields[35].Get<int32>();
    // MW-DEV chunk W3b (review M4): the column is a record for EVERY identity, written back unchanged by its saves (no carried set is swapped any more).
    // An identity the cut has not marked (it skipped it, W3a) keeps its put away rows where they are, unread, for the next start's cut, which reads this
    // column to know their state.  A state 2 or unknown one is read here too, but its character is refused at login (IsLoginRefused, decided before
    // this load: GetIdentity), so nothing of it is put in use, changed or saved (fix batch S0; its line is the refusal's, N7)
    identity->RecordedCarriedSet = fields[36].Get<uint8>();
    if (identity->IsCarriedSetCut == false && AreCarriedSetCutTablesReady() == true && IsLoginRefused(player) == false)
        LOG_INFO("module.ROWOW", "ROWOWMod::LoadIdentityRows: {}'s identity {} has no carried-set cut marker (carried_set {}): its old carried rows are left where they "
            "are, unread, for the next start's cut", player->GetName(), guid, uint32(identity->RecordedCarriedSet));

    if (QueryResult actionResult = CharacterDatabase.Query("SELECT `button`, `action` FROM `mod_rowow_identity_action` WHERE `guid` = {}", guid))
    {
        do
        {
            Field* actionFields = actionResult->Fetch();
            identity->ActionsByButton[actionFields[0].Get<uint8>()] = actionFields[1].Get<uint32>();
        } while (actionResult->NextRow());
    }
    // What was worn before world equipment (the item was in the bags or the put away set): moved into the identity's set once it's in use, below
    if (QueryResult equipmentResult = CharacterDatabase.Query("SELECT `equip_position`, `item_guid` FROM `mod_rowow_identity_equipment` WHERE `guid` = {}", guid))
    {
        do
        {
            Field* equipmentFields = equipmentResult->Fetch();
            identity->LegacyEquipmentRows[equipmentFields[0].Get<uint32>()] = equipmentFields[1].Get<uint32>();
        } while (equipmentResult->NextRow());
    }
    if (QueryResult skillResult = CharacterDatabase.Query("SELECT `skill_id`, `level` FROM `mod_rowow_identity_skill` WHERE `guid` = {}", guid))
    {
        do
        {
            Field* skillFields = skillResult->Fetch();
            if (skillFields[1].Get<uint16>() > 0)
                identity->SkillLevelsByID[skillFields[0].Get<uint16>()] = skillFields[1].Get<uint16>();
        } while (skillResult->NextRow());
    }
    LoadIdentityScriptVariables(player, *identity);
    if (QueryResult statusResult = CharacterDatabase.Query("SELECT `type`, `tick`, `val1`, `val2`, `val3`, `val4` FROM `mod_rowow_identity_status` WHERE `guid` = {}", guid))
    {
        // chrif_load_scdata: the statuses kept, started again when the identity is next in the RO world
        do
        {
            Field* statusFields = statusResult->Fetch();
            ROWOWSavedStatusChange saved;
            saved.Type = statusFields[0].Get<int32>();
            saved.Tick = statusFields[1].Get<int64>();
            saved.Val1 = statusFields[2].Get<int32>();
            saved.Val2 = statusFields[3].Get<int32>();
            saved.Val3 = statusFields[4].Get<int32>();
            saved.Val4 = statusFields[5].Get<int32>();
            identity->SavedStatusChanges.push_back(saved);
        } while (statusResult->NextRow());
    }
    LoadIdentityCart(player, *identity);
    LoadIdentityMemo(player, *identity);
    LoadIdentityReturnTether(*identity);
    LoadIdentityQuests(player, *identity);
    LoadIdentityPet(player, *identity);
    LoadIdentityFollowers(player, *identity);
    // Its worn equipment: its world equipment set in use (the slot's before it put away) (ROWOW_WorldEquipment.cpp)
    ActivateIdentityEquipment(player, *identity);
    PCCalcSkillTree(*identity);
    identity->AreRowsLoaded = true; // MW-DEV chunk R1 batch 2 (N4): its values are in memory now
    player->MarkSpellOwnersChanged(); // MW-DEV 75e: out of the form no grant follows, and 0x560 lists its skills as not usable here
}

void ROWOWMod::DeleteCharacterIdentityRows(ObjectGuid::LowType guid, CharacterDatabaseTransaction trans)
{
    // Every identity of the character, the slots and their shared zeny.  MW-DEV chunk R2 (R2-PLAN B1): GetCharacterIdentityIDs with the cut markers: its
    // GUID (slot 1's), its save slot rows', its links' and its placement rows' (one a GM unlinked is named nowhere else, MW-DEV R1), and every identity
    // the carried-set cut marked as the character's (MW-DEV W3a: so its pending set, record rows and marker go too).  The rows of the tables beside
    // them go below (a character delete: not a slot "write")
    std::vector<ObjectGuid::LowType> identityIDs = GetCharacterIdentityIDs(guid, true);
    for (ObjectGuid::LowType identityID : identityIDs)
        DeleteIdentityRows(identityID, guid, trans);
    trans->Append("DELETE FROM `mod_rowow_class_identity` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_placement` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_slot` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_character` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_job_history` WHERE `guid` = {}", guid);
    if (AreWornMigrationTablesReady() == true) // MW-DEV4 chunk R8b-5 (design check S5): the migration's audit rows
        trans->Append("DELETE FROM `mod_rowow_identity_worn_migration` WHERE `guid` = {}", guid);
    DeleteWorldIdentityRows(guid, trans);
}

void ROWOWMod::DeleteIdentityRows(ObjectGuid::LowType guid, ObjectGuid::LowType characterGUID, CharacterDatabaseTransaction trans)
{
    // A character delete: what makes the identity, in tables of the character (its pet's row is the egg's: see OnPlayerDeleteFromDB).  The put away
    // carried set's items go with their rows (a deleted character's are gone already: owned by it).
    // MW-DEV chunk W3a (research 19 section 3.5, X3): a cut identity's put away rows are a record that may name items traded, mailed or given back to
    // the character since, so they never delete an item.  Its set is its pending rows: their items go by the rows' own item guids, only those still
    // the character's.  A deleted character's record rows and marker go with it, so a later identity given the ID never meets them.  Markers are
    // written at a start and (W3b, plan 5.2) with a new identity's saves, and deleted only here.  A new identity's marker may still be queued at this
    // append (the query then says not cut): such an identity has no put away or pending rows yet, so either branch deletes nothing of a set.
    // MW-DEV chunk W3b (review M1): either branch deletes an item only when it is the character's AND in no other place (an item the set's row names
    // that lives somewhere else since, a mail, an EverQuest class inventory, a bag, keeps its item_instance row; its row here goes, logged):
    // AppendCarriedSetItemsPurge.  MW-DEV chunk W3b phase B (O-162, PHASEB-PLAN 15.2): the reset no longer comes here (it deletes the progress rows
    // only: DeleteIdentityProgressRows), so this is the character delete's alone
    bool const isCut = IsIdentityCarriedSetCut(guid);
    AppendCarriedSetItemsPurge(guid, characterGUID, isCut, trans);
    if (isCut == true)
    {
        trans->Append("DELETE FROM `mod_rowow_identity_stowed_item` WHERE `guid` = {}", guid); // Rows only: never their items (above)
        trans->Append("DELETE FROM `mod_rowow_identity_carried_migration` WHERE `identity` = {}", guid);
    }
    DeleteIdentityProgressRows(guid, trans);
    trans->Append("DELETE FROM `mod_rowow_identity_equipment` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_cart` WHERE `guid` = {}", guid);
    ClearIdentityFamily(guid, trans); // Its partner, child and parents (mod_rowow_identity_family), and their links to it (ROWOW_Family.cpp)
}

void ROWOWMod::DeleteIdentityProgressRows(ObjectGuid::LowType guid, CharacterDatabaseTransaction trans)
{
    // MW-DEV chunk W3b phase B (O-162, PHASEB-PLAN 15.1 and 15.2): the identity's progress, which .ro identity reset takes away: its row (job, levels, exp,
    // stats, points, positions, fame, options), hotbar, skills, NPC and quest state, statuses, warp memos, return tether, homunculus and mercenary.
    // Anything that is an item or holds one stays: the bags (class inventory rows), the pending set, the put away record, the marker, the worn set and
    // its legacy rows (mod_rowow_identity_equipment), the cart (mod_rowow_identity_cart), the pet (its egg), and the family (Nathan O-162, O-223..O-227)
    trans->Append("DELETE FROM `mod_rowow_identity` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_action` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_skill` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_variable` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_status` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_memo` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_tether` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_quest` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_homunculus` WHERE `CharacterGUID` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_mercenary` WHERE `CharacterGUID` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_mercenary_owner` WHERE `CharacterGUID` = {}", guid);
}

void ROWOWMod::SaveIdentity(Player* player, CharacterDatabaseTransaction trans, bool isInventorySaved)
{
    ROWOWIdentity* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (identity == nullptr)
        return;
    if (identity->Exists == false || identity->IdentityID == 0) // (MW-DEV chunk R3, K1: no row is ever keyed by the empty identity's 0)
    {
        // MW-DEV chunk W4 (W4-PLAN S6, R3; W4-DESIGN-CHECK S2, S3): the character's zeny, whatever identity is in use.  A mail's zeny taken out of the form
        // (CreditMailZeny) or a script's zeny change there (ModifyZeny, memory only) is written by every save, here, inside the save's own transaction (the
        // gold save's and the character save's): a failed take commit is healed by the next save together with the mail's money 0, and a script's zeny goes
        // with the items it paid for.  Only once shared (no row is made for a character with no zeny of its own), never in the form (the form never runs
        // with this identity, R3; AppendCharacterZeny reads the money field there anyway), never for a character refused at login
        if (identity->IsZenyShared == true && identity->IsInForm == false && IsLoginRefused(player) == false)
            AppendCharacterZeny(player, *identity, trans);
        return;
    }
    // MW-DEV chunk W3b (fix batch S0): a character refused at login writes no identity row (its rows stay exactly as they were: the next start's cut reads
    // them)
    if (IsLoginRefused(player) == true)
        return;

    // In the form, the player's fields are the form's
    if (identity->IsInForm == true)
    {
        identity->Zeny = player->GetMoney();
        // Dead, or about to die again after its login: it logs in dead (the SP a respawn keeps stays as it was)
        if (player->IsAlive() == false)
            identity->HP = 0;
        else if (identity->LoginDeathTimer == 0)
        {
            identity->HP = player->GetHealth();
            SyncIdentitySP(player, *identity);
        }
    }

    // The identity's rows are its own (keyed by its ID); the zeny goes to the character's row, which the other identities share
    uint32 guid = identity->IdentityID;
    // ... with the head, the job sprite picked and the options, which they share too.  MW-DEV chunk R2 (D527, K9): never the slot picked: an upsert of
    // every other column, so an old row keeps its slot byte for byte and a first row takes the column's default (1).  MW-DEV chunk R3 (R3-PLAN P9, Q2):
    // nothing writes the slot tables; only the character delete removes a deleted character's rows (DeleteCharacterIdentityRows)
    // MW-DEV4 66g-2 (66g2-PLAN 7): `hidden_looks` is left out (never written again; its DEFAULT 0 for a first row, an old row keeps its unread bits)
    trans->Append("INSERT INTO `mod_rowow_identity_character` (`guid`, `zeny`, `hair_style`, `hair_color`, `sprite_job`, `peco_mount_look`, `autoloot`, `hp_regen_type`, `sp_regen_rule`"
        ") VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}) ON DUPLICATE KEY UPDATE `zeny` = VALUES(`zeny`), `hair_style` = VALUES(`hair_style`), `hair_color` = "
        "VALUES(`hair_color`), `sprite_job` = VALUES(`sprite_job`), `peco_mount_look` = VALUES(`peco_mount_look`), `autoloot` = VALUES(`autoloot`), `hp_regen_type` = "
        "VALUES(`hp_regen_type`), `sp_regen_rule` = VALUES(`sp_regen_rule`)",
        player->GetGUID().GetCounter(), identity->Zeny, identity->HairStyle, identity->HairColor, identity->SpriteJobID, identity->IsPecoMountLookEnabled == true ? 1 : 0,
        identity->IsAutolootEnabled == true ? 1 : 0, identity->IsWarcraftHPRegen == true ? 0 : 1, identity->IsFiveSecondRuleSPRegen == true ? 1 : 0);
    identity->IsZenyShared = true;
    identity->IsHairShared = identity->HairStyle != 0;
    ROWOWPosition const& savePoint = identity->SavePoint;
    ROWOWPosition const& lastPosition = identity->LastPosition;
    ROWOWPosition const& returnPosition = identity->ReturnPosition;
    trans->Append("REPLACE INTO `mod_rowow_identity` (`guid`, `job`, `base_level`, `base_exp`, `job_level`, `job_exp`, `status_points`, `skill_points`, `str`, `agi`, `vit`, "
        "`int`, `dex`, `luk`, `hp`, `sp`, `zeny`, `save_map`, `save_x`, `save_y`, `save_z`, `save_o`, `last_map`, `last_x`, `last_y`, `last_z`, `last_o`, `return_map`, "
        "`return_x`, `return_y`, `return_z`, `return_o`, `hair_style`, `hair_color`, `in_form`, `option`, `fame`, `carried_set`, `updated`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, "
        "{}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {})",
        guid, identity->JobID, identity->BaseLevel, identity->BaseExp, identity->JobLevel, identity->JobExp, identity->StatusPoints, identity->SkillPoints,
        identity->Stats[0], identity->Stats[1], identity->Stats[2], identity->Stats[3], identity->Stats[4], identity->Stats[5], identity->HP, identity->SP, identity->Zeny,
        GetPositionMapValue(savePoint), savePoint.X, savePoint.Y, savePoint.Z, savePoint.O, GetPositionMapValue(lastPosition), lastPosition.X, lastPosition.Y,
        lastPosition.Z, lastPosition.O, GetPositionMapValue(returnPosition), returnPosition.X, returnPosition.Y, returnPosition.Z, returnPosition.O,
        identity->HairStyle, identity->HairColor, identity->IsInForm == true ? 1 : 0, identity->Option, identity->Fame,
        identity->RecordedCarriedSet, // MW-DEV chunk W3b (review M4): a record for every identity, written back as the load read it
        uint32(GameTime::GetGameTime().count()));
    // MW-DEV chunk W3b (plan 5.2, review S1 and M3): a new identity's marker, outcome 4 (made after the cut), in the same transaction as its row (its first
    // INSERT included), so the row never exists without it.  INSERT IGNORE: a reused ID keeps its own marker as it was; written again with each save of
    // the session (a failed transaction is no loss), and the cached marker state is told at once (else a database with no marker before this one would
    // keep every gate off until the next start).  state_found 0 (plan 5.2; fix batch N6: the identity's old carried_set stays in its own row).
    // MW-DEV chunk W3b phase B (O-162): a reset keeps the marker as it is (class_id and adopted_at too: its class rows stay adopted), which this INSERT
    // IGNORE keeps
    if (identity->IsCarriedSetCutMarkerPending == true && AreCarriedSetCutTablesReady() == true)
    {
        trans->Append("INSERT IGNORE INTO `mod_rowow_identity_carried_migration` (`identity`, `guid`, `state_found`, `outcome`, `migrated_at`) VALUES ({}, {}, {}, {}, {})",
            guid, player->GetGUID().GetCounter(), uint32(ROWOW_CARRIED_SET_NONE), uint32(ROWOW_CARRIED_CUT_OUTCOME_MADE_AFTER_CUT),
            uint32(GameTime::GetGameTime().count()));
        NoteCarriedSetCutMarkerWritten();
    }
    // MW-DEV chunk W3b phase B fix batch (review S2, B-2): the first save of an identity made again after a reset deletes the rows that are written only
    // when something is there (the script variables, the homunculus, the mercenary), before this save writes any of them: if the reset's unwaited commit
    // failed, the old ones would come back at the next login.  Progress rows only, keyed by the identity's ID (never 0); nothing item-side.  The other
    // progress rows are written whole by this save (InitNewIdentity marks them changed)
    if (identity->IsResetCleanupPending == true)
    {
        if (guid != 0)
        {
            trans->Append("DELETE FROM `mod_rowow_identity_variable` WHERE `guid` = {}", guid);
            trans->Append("DELETE FROM `mod_rowow_homunculus` WHERE `CharacterGUID` = {}", guid);
            trans->Append("DELETE FROM `mod_rowow_mercenary` WHERE `CharacterGUID` = {}", guid);
        }
        identity->IsResetCleanupPending = false;
    }

    if (identity->AreActionsChanged == true)
    {
        trans->Append("DELETE FROM `mod_rowow_identity_action` WHERE `guid` = {}", guid);
        for (auto const& actionByButton : identity->ActionsByButton)
            trans->Append("INSERT INTO `mod_rowow_identity_action` (`guid`, `button`, `action`) VALUES ({}, {}, {})", guid, actionByButton.first, actionByButton.second);
        identity->AreActionsChanged = false;
    }
    // What's worn is world equipment, saved by the core with the inventory (character_world_item).  The rows from before it go once their items
    // were moved in, with the save of the inventory that writes where those are now
    identity->IsEquipmentChanged = false;
    if (identity->IsLegacyEquipmentDeletePending == true && isInventorySaved == true)
    {
        trans->Append("DELETE FROM `mod_rowow_identity_equipment` WHERE `guid` = {}", guid);
        identity->IsLegacyEquipmentDeletePending = false;
    }
    if (identity->AreSkillsChanged == true)
    {
        trans->Append("DELETE FROM `mod_rowow_identity_skill` WHERE `guid` = {}", guid);
        for (auto const& levelBySkillID : identity->SkillLevelsByID)
            trans->Append("INSERT INTO `mod_rowow_identity_skill` (`guid`, `skill_id`, `level`) VALUES ({}, {}, {})", guid, levelBySkillID.first, levelBySkillID.second);
        identity->AreSkillsChanged = false;
    }
    SaveIdentityScriptVariables(player, *identity, trans);
    SaveIdentityStatusChanges(player, *identity, trans);
    if (isInventorySaved == true) // The cart holds what left the bags: its rows go with theirs
        SaveIdentityCart(player, *identity, trans);
    SaveIdentityMemo(player, *identity, trans);
    SaveIdentityReturnTether(*identity, trans);
    SaveIdentityQuests(player, *identity, trans);
    SaveIdentityPet(player, *identity, trans);
    SaveIdentityFollowers(player, *identity, trans);
}

bool ROWOWMod::IsSpellKeptInROForm(SpellInfo const* spellInfo) const
{
    // The fixed RO spells (the world travel spell), auto attack, languages (so chat still works) and the RO companion pets.  The RO skill
    // spells a character learned as itself (from before the identity) are the character's, not the form's: the form knows the spells of
    // the skills the identity learned (IsIdentitySkillSpell)
    if (spellInfo == nullptr)
        return false;
    if (spellInfo->Id >= ROWOW_SPELL_ID_RO_START && spellInfo->Id <= ROWOW_SPELL_ID_FIXED_END)
        return true;
    if (MWMetaMechanics::IsMechanicSpell(spellInfo->Id) == true)
        return true; // MW-DEV4 36-X10 (D1708): a Meta mechanic's spell (Unstable Companion's blast, the carriers) works in the form
    if (spellInfo->Id == ROWOW_SPELL_AUTO_ATTACK)
        return true;
    // MW-DEV chunk G6 (Nathan D10, Lane Core classset31 step D): the class switch request's cast, so the in-place change can be asked for in the form
    if (spellInfo->Id == sMWClassMgr->GetPlayerRequestSpell())
        return true;
    if (IsROCompanionPetSpell(spellInfo) == true)
        return true;
    if (MWWorldTeleport::IsTeleportSpell(spellInfo->Id) == true)
        return true; // MW-DEV 18.26: the per-world teleports, the ways out of Midgard to a chosen world
    return spellInfo->HasEffect(SPELL_EFFECT_LANGUAGE);
}

bool ROWOWMod::IsROCompanionPetSpell(SpellInfo const* spellInfo) const
{
    // An RO companion pet's summon (the converter's RoCompanionPetsMap.csv): an RO spell summoning a minipet
    if (spellInfo == nullptr || spellInfo->World != MW_WORLD_MIDGARD)
        return false;
    return IsCompanionPetSpell(spellInfo);
}

bool ROWOWMod::IsCompanionPetSpell(SpellInfo const* spellInfo) const
{
    // Any companion pet's summon, RO's or not: a spell summoning a minipet
    if (spellInfo == nullptr)
        return false;
    for (uint8 effectIndex = 0; effectIndex < MAX_SPELL_EFFECTS; effectIndex++)
    {
        if (spellInfo->Effects[effectIndex].Effect != SPELL_EFFECT_SUMMON)
            continue;
        SummonPropertiesEntry const* properties = sSummonPropertiesStore.LookupEntry(spellInfo->Effects[effectIndex].MiscValueB);
        if (properties != nullptr && properties->Type == SUMMON_TYPE_MINIPET)
            return true;
    }
    return false;
}

bool ROWOWMod::IsROCompanionPetCarrier(ItemTemplate const* itemTemplate) const
{
    // A carrier casts the learning spell with the spell it teaches as its second (Player::CastItemUseSpell's learning case)
    if (itemTemplate == nullptr || (itemTemplate->Spells[0].SpellId != 483 && itemTemplate->Spells[0].SpellId != 55884))
        return false;
    return IsROCompanionPetSpell(sSpellMgr->GetSpellInfo(itemTemplate->Spells[1].SpellId));
}

bool ROWOWMod::IsSoldForZeny(uint32 itemTemplateID) const
{
    // The RO items (mod_rowow_item), and the converter's RO companion carriers in the RO item range, which have no RO item row: their price is zeny
    // (RO_ITEM_COMPANION_PET_SELL_PRICE_IN_ZENY, Nathan 2026-11-27), so they sell where RO items do.  MW-DEV4 round 33 (IsRagnarokWorldItem, Integrator ruling: Pet Carriers are RO items): the
    // same two tests as G4's gates, so the lists can't drift
    return IsRagnarokWorldItem(itemTemplateID);
}

bool ROWOWMod::IsRagnarokWorldItem(uint32 itemTemplateID) const
{
    // MW-DEV4 round 33 (IsRagnarokWorldItem, Integrator ruling: Pet Carriers are RO items).  An RO item (mod_rowow_item), or one of the converter's RO
    // companion pet carriers ("Pet Carrier (<RO monster>)", in the RO item range with no RO item row).  Every G4 gate (RO items stay in Midgard) and C4's
    // CanInventoryHoldWorldItem ask this.  Not the Adventurer's Bag (StartBagItemTemplateID: in the range, neither test), which the Ragnarok tab's bag
    // slots hold; its own rules are IsAdventurersBagRefusedInBank and MayBagLeaveCarriedBagPlace
    if (IsROItemTemplate(itemTemplateID) == true)
        return true;
    if (MWWorlds::GetItemWorld(itemTemplateID) != MW_WORLD_MIDGARD)
        return false;
    return IsROCompanionPetCarrier(sObjectMgr->GetItemTemplate(itemTemplateID));
}

bool ROWOWMod::IsRagnarokWorldItem(ItemTemplate const* itemTemplate) const
{
    // MW-DEV4 round 33 (IsRagnarokWorldItem, Integrator ruling: Pet Carriers are RO items): the same test, for a template already at hand
    if (itemTemplate == nullptr)
        return false;
    if (IsROItemTemplate(itemTemplate->ItemId) == true)
        return true;
    if (MWWorlds::GetItemWorld(itemTemplate->ItemId) != MW_WORLD_MIDGARD)
        return false;
    return IsROCompanionPetCarrier(itemTemplate);
}

// T1317: the way out of Midgard on the form's action bars: the travel spell of the world the character came from (Azeroth when that isn't known), else the
// first it can use.  As mod-cityofheroes' GetWayOutSpellID
static uint32 GetWayOutSpellID(Player const* player, ROWOWIdentity const& identity)
{
    static constexpr uint32 WAY_OUT_SPELL_IDS[] = { ROWOW_SPELL_TRAVEL_AZEROTH, ROWOW_SPELL_TRAVEL_NORRATH, ROWOW_SPELL_TRAVEL_PARAGON_CITY, ROWOW_SPELL_TRAVEL_ROGUE_ISLES };
    uint8 const cameFrom = identity.ReturnPosition.IsSet == true ? MapWorlds::GetWorldOfMap(identity.ReturnPosition.MapID) : uint8(MW_WORLD_AZEROTH);
    uint32 firstUsable = 0;
    for (uint32 spellID : WAY_OUT_SPELL_IDS)
        if (MWWorldTeleportRow const* row = MWWorldTeleport::Find(spellID); row != nullptr && MWWorldTeleport::GetTravelState(player, row->world) == MW_WORLD_TRAVEL_USABLE &&
            (row->world != MW_WORLD_PRIMAL_EARTH || player->HasSpell(spellID) == true)) // (Primal Earth's go by the side)
        {
            if (row->world == cameFrom)
                return spellID;
            if (firstUsable == 0)
                firstUsable = spellID;
        }
    return firstUsable != 0 ? firstUsable : ROWOW_SPELL_TRAVEL_AZEROTH;
}

void ROWOWMod::EnterROForm(Player* player)
{
    if (IsEnabled == false || player == nullptr || IsLoginRefused(player) == true) // (W3b fix batch S0: a refused login gets no form)
        return;
    // MW-DEV4 T845 (2): GM .ro form off's test hold on this map: no entry attempt at all (the core logs a declined BeginGameForm as an error), so the
    // module's entry retry and the arrivals stay quiet while it holds.  .ro form on clears the hold before it calls this
    if (ROWOWGMFormOffHold const* hold = player->CustomData.Get<ROWOWGMFormOffHold>("ROWOWGMFormOffHold"))
        if (hold->IsSet == true && hold->MapID == player->GetMapId())
            return;
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->IsInForm == true)
        return;
    // MW-DEV chunk R3 (R3-PLAN C5 b, N5; research 15e D541): the form plays the Primary's identity.  With the Primary a Midgard class whose link is not the
    // identity in use (the core's arrival repair seated it on the map thread: EnterGameFormNow; the arrival could not swap), the form waits: the session
    // update swaps the link in and enters the form (UpdateClassIdentity, IsFormEntryPending).  Asked before anything changes (no spell interrupted, no
    // BeginGameForm).  Logged once per wait.  A Primary with no link (its commit failed) stays without the form until the next login's repair links it
    MWActiveClass const& primary = player->GetPrimaryClass();
    if (primary.IsSet() && primary.cls.world == MW_WORLD_MIDGARD)
    {
        // MW-DEV chunk R3's fix batch (R3-REVIEW N1): the links from memory only (this also runs on the map thread, EnterGameFormNow: never a database
        // read).  They are always read by now (GetIdentity with a class active, else OnPlayerLogin, both on the world thread first); if not, no form now
        // and no log (the core's next EnterGameFormNow or the next arrival asks again)
        ROWOWClassLinks* links = GetClassLinksInMemory(player);
        if (links == nullptr)
            return;
        auto linkIter = links->LinksByClassID.find(primary.cls.id);
        if (linkIter == links->LinksByClassID.end())
        {
            if (links->IsFormEntryPending == false)
                LOG_ERROR("module.ROWOW", "EnterROForm refused: {} ({}) on map {}: its Primary {} {} has no link at the arrival (the next login's repair links it)",
                    player->GetName(), player->GetGUID().GetCounter(), player->GetMapId(), primary.cls.id, sMWClassMgr->GetClassName(MWClassId(MW_WORLD_MIDGARD, primary.cls.id)));
            if (links->IsFormEntryPending == false) // MW-DEV chunk 35-R1b fix batch (REVIEW N-2): a mark only when the flag changes (retries call this)
                MarkROProgression(player); // MW-DEV chunk 35-R1b (M10): CanSpendROSkillsNow reads it
            links->IsFormEntryPending = true; // (Logged once; the session update finds no link and leaves it)
            return;
        }
        if (linkIter->second.IdentityID != identity->IdentityID)
        {
            // MW-DEV chunk RO-H1b (R3-PROOF F-2): an INFO line holds none of errgate's problem words ("refused" was one)
            if (links->IsFormEntryPending == false)
                LOG_INFO("module.ROWOW", "EnterROForm waits: {} ({}) on map {}: the form is for the identity of its Primary {} {} ({}; identity {} is in use): the "
                    "session update puts it in use", player->GetName(), player->GetGUID().GetCounter(), player->GetMapId(), primary.cls.id, sMWClassMgr->GetClassName(MWClassId(MW_WORLD_MIDGARD, primary.cls.id)),
                    linkIter->second.IdentityID, identity->IdentityID);
            if (links->IsIdentitySelectPending == false || links->IsFormEntryPending == false) // MW-DEV chunk 35-R1b fix batch (REVIEW N-2)
                MarkROProgression(player); // MW-DEV chunk 35-R1b (M10)
            links->IsIdentitySelectPending = true;
            links->IsFormEntryPending = true;
            return;
        }
    }
    // MW-DEV chunk R3 (R3-PLAN N3; research 15e K12): never the empty identity (its rows would be made and saved under ID 0) nor an unlinked one.  With a
    // Midgard Primary the test above has put its link in use, so this is a guard: a character standing on a Ragnarok map with no Midgard Primary (the core
    // refuses the form then too, and its arrival repair seats one)
    // (R3-REVIEW N2: logged once per ROWOW_FORM_REFUSAL_LOG_TIME_IN_MS per identity object: a character with no seatable class is refused at every
    // CompleteROFormChange)
    if (identity->IdentityID == 0 || identity->ClassID == 0)
    {
        uint64 const now = GetTick();
        if (identity->FormRefusalLogTick == 0 || now - identity->FormRefusalLogTick >= ROWOW_FORM_REFUSAL_LOG_TIME_IN_MS)
        {
            identity->FormRefusalLogTick = std::max<uint64>(now, 1);
            // MW-DEV chunk RO-H1b (R3-PROOF F-2): "holds", not "refused" (errgate's problem words); the meaning is the same: no form for this identity.
            // MW-DEV chunk RO-H1b fix batch (H1B-REVIEW N4): "holds", not "waits" (a repeating refusal, not the transitional wait above)
            LOG_INFO("module.ROWOW", "EnterROForm holds: {} ({}) on map {}: the identity in use is {} (the form plays a Ragnarok class's identity)", player->GetName(),
                player->GetGUID().GetCounter(), player->GetMapId(), identity->IdentityID == 0 ? std::string("the empty one") : fmt::format("{}, linked to no class",
                identity->IdentityID));
        }
        return;
    }
    // MW-DEV stage 10 chunk 10.2 (T24): the character's own values (level, experience, money, health, powers, power type) are the core's: it takes
    // them from the unit here, once, before anything of the identity changes, and refuses the form while another world's is on, during a transfer
    // to another world, or off a Ragnarok map (a form that must end at once loses the character's action bar)
    player->InterruptNonMeleeSpells(false);
    if (player->BeginGameForm(MW_WORLD_MIDGARD) == false)
    {
        // MW-DEV chunk R3's fix batch (R3-REVIEW S4): the core refused with the Primary's identity in use (the arrival's swap, or the session update's):
        // the session update tries again (UpdateClassIdentity, every ROWOW_FORM_ENTRY_RETRY_TIME_IN_MS), beside the core's own EnterGameFormNow.  The
        // core logs the refusal; no line here.  Memory only
        if (IsROMap(player->GetMapId()) == true && primary.IsSet() && primary.cls.world == MW_WORLD_MIDGARD)
            if (ROWOWClassLinks* links = GetClassLinksInMemory(player))
            {
                if (links->IsFormEntryPending == false) // MW-DEV chunk 35-R1b fix batch (REVIEW N-2): a mark only when the flag changes (retries)
                    MarkROProgression(player); // MW-DEV chunk 35-R1b (M10)
                links->IsFormEntryPending = true;
            }
        return;
    }

    // An arrival with no identity makes one (the Ragnarok page makes them, but a GM's teleport may come first).  The start items are given once the
    // character is in the world
    bool isNewIdentity = identity->Exists == false;
    if (isNewIdentity == true)
    {
        MakeNewIdentity(player, *identity); // MW-DEV chunk W3b phase B: InitNewIdentity, IsNewIdentityPending, a reset's kept things (O-162)
        RecordJobHistory(player, *identity, identity->JobID);
        SendSpriteJobsToClient(player);
        ReportClassProgress(player, *identity, identity->IsRemadeByReset); // MW-DEV stage 10 chunk 10.3: a Ragnarok class's identity made (again, after a reset): its record follows (MW-DEV4 F1: lowered only by a reset)
    }

    // T1317: Midgard's own travel spell (a new identity's button, InitNewIdentity) and the old World Return become the way out on the form's action bars
    for (auto& actionByButton : identity->ActionsByButton)
    {
        if (actionByButton.second == ROWOW_SPELL_WORLD_TRAVEL || actionByButton.second == ROWOW_SPELL_WORLD_RETURN)
        {
            actionByButton.second = GetWayOutSpellID(player, *identity);
            identity->AreActionsChanged = true;
        }
    }

    // The character's own attack times, put back on leaving (its other own values were taken by the core above)
    for (uint8 attackType = 0; attackType < MAX_ATTACK; attackType++)
        identity->WoWAttackTimes[attackType] = player->GetAttackTime(WeaponAttackType(attackType));
    // Its stance or form, from one of its own spells: the arrival takes it off with the buffs, and leaving puts it back (RestoreWoWShapeshift)
    identity->WoWShapeshiftSpellID = 0;
    for (AuraEffect const* shapeshift : player->GetAuraEffectsByType(SPELL_AURA_MOD_SHAPESHIFT))
    {
        if (player->HasSpell(shapeshift->GetId()) == true)
        {
            identity->WoWShapeshiftSpellID = shapeshift->GetId();
            break;
        }
    }
    identity->IsInForm = true;
    ClearFormEntryPending(player, "the form is on"); // MW-DEV chunk R3 (R3-DESIGN-CHECK S5)
    MarkROProgression(player); // MW-DEV chunk 35-R1b (M5): kind 5's flags go from 2 to 1|8 (or 0) with the form
    // (MW-DEV chunk W3b, D665: no bags change at the form's start: the selected carried inventory stays selected, and a Ragnarok class's bags are its
    // class inventory, picked in the bag selector)

    // The client forgets the character's spells (the server keeps them, and refuses them while in the form), keeping the form's.  For every
    // character (18.24c, D622, D747: Midgard Worldwalker opens nothing any more)
    identity->HiddenSpellIDs.clear();
    uint8 activeSpec = player->GetActiveSpec();
    for (auto const& spellByID : player->GetSpellMap())
    {
        if (spellByID.second->State == PLAYERSPELL_REMOVED || spellByID.second->Active == false || spellByID.second->IsInSpec(activeSpec) == false)
            continue;
        if (IsSpellKeptInROForm(sSpellMgr->GetSpellInfo(spellByID.first)) == true)
            continue;
        identity->HiddenSpellIDs.push_back(spellByID.first);
    }
    // A talent's rank IN EFFECT (MW-DEV stage 6 chunk 6.4b: PlayerTalent::effectSpell, a lower rank while the core holds its last points, none
    // while all are held), which is the one the client knows and whose passive aura is on
    for (auto const& talentBySpellID : player->GetTalentMap())
    {
        if (talentBySpellID.second->State == PLAYERSPELL_REMOVED || (talentBySpellID.second->specMask & player->GetActiveSpecMask()) == 0 || talentBySpellID.second->inSpellBook == true)
            continue;
        if (talentBySpellID.second->effectSpell == 0)
            continue;
        identity->HiddenSpellIDs.push_back(talentBySpellID.second->effectSpell);
    }

    // MW-DEV4 chunk R8b-3 (R8b-PLAN 3.6): the worn index from the class's groups before the form's status is worked out (a baseline build: what is
    // worn already runs no script).  Leaving the form moves nothing (the items are stock items with no WoW stats)
    if (IsWornIndexFromClass() == true)
        RebuildWornEquipment(player, *identity);

    // The learned skills' spells, before the action bars that hold them
    RefreshIdentitySkills(player, *identity);
    SendROFormClientSpellsAndActions(player, *identity);

    // Zeny, the identity's level and maximums, and its HP and SP.  The form is the whole character: its pool, SP (its own power index,
    // POWER_RO_SP), is its only power and the one shown, so the character's own have maximum 0 in it (the core's form power mask) and come back
    // on leaving at the values saved above
    player->SetMoney(identity->Zeny);
    player->SetFormPowerMask(GetROFormPowerMask(), POWER_RO_SP);
    player->setPowerType(POWER_RO_SP);
    RefreshROFormValues(player, *identity);
    if (player->IsAlive() == true)
    {
        // The SP it left with (a new identity's full).  It is the identity's own, kept between trips (MWDevNotes TODO T50)
        player->SetHealth(identity->HP == 0 ? player->GetMaxHealth() : std::min(identity->HP, player->GetMaxHealth()));
        player->SetPower(POWER_RO_SP, (isNewIdentity == true || identity->SP > player->GetMaxPower(POWER_RO_SP)) ? player->GetMaxPower(POWER_RO_SP) : identity->SP);

        // An identity saved dead (0 HP) logs in dead where it lay, as rAthena keeps its 0 HP: once in the world (UpdateLoginDeath)
        if (isNewIdentity == false && identity->HP == 0)
            identity->LoginDeathTimer = ROWOW_LOGIN_DEATH_TIME_IN_MS;
    }
    identity->RegenHPTimer = 0;
    identity->RegenSPTimer = 0;

    identity->IsFormArrivalPending = true;
    identity->IsFormDeparturePending = false;
    if (player->IsInWorld() == true)
        CompleteROFormChange(player);
}

void ROWOWMod::CompleteROFormChange(Player* player)
{
    // A safety net for an arrival that didn't come through OnPlayerSendInitialPacketsBeforeAddToMap.  (W3b fix batch S0: never for a refused login)
    if (IsLoginRefused(player) == true)
        return;
    ROWOWIdentity* identity = GetIdentity(player);
    MarkROProgression(player); // MW-DEV chunk 35-R1b (M5): the form's arrival or departure finished (its flags)
    bool isROMap = IsROMap(player->GetMapId());
    if (isROMap == false)
        ClearFormEntryPending(player, "an arrival off the Ragnarok Online world"); // MW-DEV chunk R3 (R3-DESIGN-CHECK S5)
    // (MW-DEV stage 10 chunk 10.2: nor under the core's hold, the forced leave on this map before a transfer to another world, which goes on to
    // the departure below)
    if (isROMap == true && identity->IsInForm == false && identity->IsLeavingForReset == false && player->IsGameFormHeld() == false)
    {
        EnterROForm(player);
        if (identity->IsInForm == true)
            return;
        // MW-DEV stage 10 chunk 10.11's fix batch (N3): the core refused the form (Player::BeginGameForm: the Primary is no Midgard class, as for a
        // character saved in the form before chunk 10.11, or one whose border switch could not run).  The character stays itself, so it goes on below as
        // one saved in the form off the RO world (the form's leftovers off).  The core's arrival repair (Player::_UpdateBorderArrival) then seats a
        // Midgard class and enters the form (EnterGameFormNow).  (MW-DEV chunk W3b: no carried set is swapped, so none waits to come back)
        LOG_INFO("module.ROWOW", "CompleteROFormChange: {} on RO map {}: the form waits for the core (its class set)", player->GetName(), player->GetMapId());
    }
    if (isROMap == false && identity->IsInForm == true)
    {
        LeaveROForm(player);
        return;
    }
    if (identity->IsInForm == true)
    {
        if (identity->IsFormArrivalPending == true)
        {
            // Leave the character's things behind: its pets and totems, its buffs, mount and shapeshift, and the passive auras of its
            // hidden spells and talents (no stat, regen or proc of the character's acts on the form).  Taking off an aura that raised
            // max health also takes that much health, so the form's HP and SP are put back after.  So are any stock powers live in the form (the
            // form power mask's: none since 18.24c, D622, but kept for a form that has them; taking off a Warrior's stance would empty its rage)
            uint32 formHealth = player->GetHealth();
            uint32 formSP = player->GetPower(POWER_RO_SP);
            uint32 livePowerMask = player->GetFormPowerMask();
            uint32 livePowers[MAX_STOCK_POWERS] = { };
            for (uint8 powerIndex = 0; powerIndex < MAX_STOCK_POWERS; powerIndex++)
                livePowers[powerIndex] = player->GetPower(Powers(powerIndex));
            StowCharacterPet(player, *identity);
            player->UnsummonAllTotems();
            // (An identity's look is client hidden, which this leaves on; its sprite's head and headgear are kept too: RefreshROFormLook below
            // takes off what the form doesn't show)
            RemovePositiveAuras(player, [this](uint32 spellID) { return HeadSpellIDs.find(spellID) != HeadSpellIDs.end() || HeadgearSpellIDs.find(spellID) != HeadgearSpellIDs.end(); });
            identity->SuspendedPassiveSpellIDs.clear();
            for (uint32 spellID : identity->HiddenSpellIDs)
            {
                SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellID);
                if (spellInfo == nullptr || spellInfo->IsPassive() == false || player->HasAura(spellID) == false)
                    continue;
                player->RemoveAurasDueToSpell(spellID);
                identity->SuspendedPassiveSpellIDs.push_back(spellID);
            }
            // Taking off a stance or form puts the class's own power back (Player::InitDataForForm), so the form's SP is the power shown again
            player->setPowerType(POWER_RO_SP);
            // ... and taking off a Druid form puts the weapon's attack speed back, so the RO identity's attack delay is set again
            player->SetAttackTime(BASE_ATTACK, uint32(identity->Status.AttackDelay));
            if (player->IsAlive() == true)
            {
                player->SetHealth(std::min(formHealth, player->GetMaxHealth()));
                player->SetPower(POWER_RO_SP, std::min(formSP, player->GetMaxPower(POWER_RO_SP)));
                for (uint8 powerIndex = 0; powerIndex < MAX_STOCK_POWERS; powerIndex++)
                    if ((livePowerMask & (1u << powerIndex)) != 0)
                        player->SetPower(Powers(powerIndex), std::min(livePowers[powerIndex], player->GetMaxPower(Powers(powerIndex))));
            }

            // A new identity gets its start items worn in their RO equipment positions, and is saved with them (MW-DEV chunk W3b phase B, delta 1: its
            // general bags and its unworn start items are the session update's start store, RunStartStore; one made again after a reset gets none)
            if (identity->IsNewIdentityPending == true)
            {
                GiveNewIdentityStartItems(player, *identity);
                RefreshROFormValues(player, *identity); // The start weapon and armor count from now
                player->SaveToDB(false, false);
            }

            ROWOWJob const* job = GetJob(identity->JobID);
            ChatHandler(player->GetSession()).PSendSysMessage("You are a Ragnarok Online {}, base level {} and job level {}.", job != nullptr ? GetJobDisplayName(identity->JobID) : "?",
                identity->BaseLevel, identity->JobLevel);

            // The Midgard achievements of an identity already past their levels (any save slot's)
            CheckMidgardAchievements(player);

            // The statuses kept from the last time in the RO world (RO's login), once the character's own buffs are gone
            RestoreStatusChanges(player, *identity);
            // MW-DEV chunk 31-B23 (design check S1): the safety net of every path that saved the body while a lent part was detached (a logout during a
            // border's wait): what the merged skills do not allow comes off now that the saved statuses are back.  Not while a lent load is pending (the
            // part it may bring could allow it): the session update's resolution runs the same check (UpdateLentIdentity)
            if (ROWOWClassLinks const* lentLinks = GetClassLinksInMemory(player); lentLinks == nullptr || lentLinks->IsLentSelectPending == false)
                CheckLentOnlyCompanions(player, *identity);
        }
        else
            StatusChangeClearOnChangeMap(player); // From one RO map to another
        RefreshROFormLook(player);
    }
    else if (identity->IsFormDeparturePending == true || identity->WasInFormAtLoad == true)
    {
        // Off with the form's buffs and the job's look.  Saved in the form but not in the RO world (the server stopped before the
        // character left it), only the look is left over, since the character row never stops having the character's own values
        // The character's own health and powers are put back after, as the auras coming and going change them (leaving the form,
        // the values it entered with: setting them before its passive auras were back held them under the lower maximums)
        MWGameFormOwnValues const& ownValues = player->GetGameFormOwnValues();
        uint32 health = identity->IsFormDeparturePending == true ? std::max<uint32>(1, ownValues.health) : player->GetHealth();
        uint32 powers[MAX_STOCK_POWERS];
        for (uint8 powerIndex = 0; powerIndex < MAX_STOCK_POWERS; powerIndex++)
            powers[powerIndex] = identity->IsFormDeparturePending == true ? ownValues.powers[powerIndex] : player->GetPower(Powers(powerIndex));
        if (identity->IsFormDeparturePending == true)
            RemovePositiveAuras(player, [this](uint32 spellID) { return HeadSpellIDs.find(spellID) != HeadSpellIDs.end() || HeadgearSpellIDs.find(spellID) != HeadgearSpellIDs.end(); });
        RemoveROFormAuras(player);
        if (identity->IsFormDeparturePending == true)
        {
            // The character's passive auras back, as learning the spells casts them
            for (uint32 spellID : identity->SuspendedPassiveSpellIDs)
            {
                SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellID);
                if (spellInfo != nullptr && (player->HasSpell(spellID) == true || player->HasTalentInEffect(spellID, player->GetActiveSpec()) == true) &&
                    player->IsNeedCastPassiveSpellAtLearn(spellInfo) == true && player->HasAura(spellID) == false)
                    player->CastSpell(player, spellID, true);
            }
            RestoreCharacterPet(player, *identity);
            player->ResummonPetTemporaryUnSummonedIfAny();
        }
        identity->SuspendedPassiveSpellIDs.clear();
        RestoreWoWShapeshift(player, *identity);
        if (player->IsAlive() == true)
        {
            player->SetHealth(std::min(health, player->GetMaxHealth()));
            for (uint8 powerIndex = 0; powerIndex < MAX_STOCK_POWERS; powerIndex++)
                player->SetPower(Powers(powerIndex), std::min(powers[powerIndex], player->GetMaxPower(Powers(powerIndex))));
        }
    }
    bool isFormChanged = identity->IsFormArrivalPending == true || identity->IsFormDeparturePending == true || identity->WasInFormAtLoad == true;
    identity->IsFormArrivalPending = false;
    identity->IsFormDeparturePending = false;
    identity->WasInFormAtLoad = false;
    if (isFormChanged == true)
        SendFormActionButtons(player, *identity); // In the world now, so the client takes every button (the arrival's left the other side's on the empty ones)
    // The identity for the world arrived in (out of the form too: the Ragnarok or EverQuest identity in Azeroth and Norrath), and the client told of it
    RefreshWorldIdentityLook(player);
    SendWorldIdentityToClient(player, true);
    SendSpriteJobsToClient(player); // With the identities: an interface that loaded while the character was between maps wasn't told (ROWOW_IdentityServerScript)
    SendROFormStateToClient(player);
    SendWorldTravelSpellsToClient(player);
    SendROStatusToClient(player);
    RefreshReturnTether(player); // Its aura in the RO world with the time it has left; out of it, hidden with its time held (ROWOW_ReturnTether.cpp)
    if (identity->IsInForm == true)
    {
        SendSkillsToClient(player, *identity, true);
        SendLentTreesToClient(player, *identity, true); // MW-DEV chunk 31-B23 (B23-PLAN 8.1; design check MUST-1): after the grant, at form entry
        SendCartToClient(player, *identity, true);
        // clif_parse_LoadEndAck: arriving on a map makes the player invincible for a moment (pc_setinvincibletimer), and its pet arrives with it
        PCSetInvincibleTimer(player);
        identity->AreCompanionsAwayForTeleport = false; // MW-DEV stage 10 chunk 10.11's fix batch (N4): they arrive here, once
        PetArrive(player);
        FollowerArrive(player);
    }
    else
        identity->AreCompanionsAwayForTeleport = false;
}

void ROWOWMod::InitNewIdentity(ROWOWIdentity& identity) const
{
    // rAthena's new character: a level 1 Novice with no exp, zeny to start, and its save point at the start point.  Its HP and SP are full on its
    // first arrival: past any maximum, which EnterROForm holds them under (0 HP would be a death).  MW-DEV chunk W3b phase B (O-162, PHASEB-PLAN 15.1):
    // made again after a reset (its marker kept, no row: the test is read here, before this sets IsCarriedSetCut for every new identity) it keeps its
    // cart: not cleared, not marked changed (its rows stay as they are)
    bool const isRemadeByReset = identity.Exists == false && identity.IsCarriedSetCut == true;
    identity.IsRemadeByReset = isRemadeByReset;
    identity.Exists = true;
    identity.JobID = ROWOW_JOB_NOVICE;
    identity.BaseLevel = 1;
    identity.JobLevel = 1;
    identity.BaseExp = 0;
    identity.JobExp = 0;
    auto statusPointsIter = StatusPointsByBaseLevel.find(1);
    identity.StatusPoints = statusPointsIter != StatusPointsByBaseLevel.end() ? statusPointsIter->second : 0;
    identity.SkillPoints = 0;
    for (uint8 statIndex = 0; statIndex < ROWOW_STAT_COUNT; statIndex++)
        identity.Stats[statIndex] = 1;
    // The character's first identity starts with zeny; one in another save slot shares what the others have
    if (identity.IsZenyShared == false)
        identity.Zeny = StartZeny;
    identity.HP = ROWOW_IDENTITY_NEW_HP_SP;
    identity.SP = ROWOW_IDENTITY_NEW_HP_SP;
    identity.SavePoint = ROWOWPosition();
    GetCellPosition(StartMapID, StartCellX, StartCellY, identity.SavePoint);
    identity.LastPosition = ROWOWPosition();
    identity.ActionsByButton.clear();
    identity.ActionsByButton[0] = ROWOW_SPELL_AUTO_ATTACK;
    identity.ActionsByButton[1] = ROWOW_SPELL_WORLD_TRAVEL; // The way out: EnterROForm puts the right world's there (T1317)
    identity.AreActionsChanged = true;
    identity.ItemGUIDsByEquipPosition.clear();
    identity.IsEquipmentChanged = true;
    identity.SkillLevelsByID.clear();
    identity.AreSkillsChanged = true;
    identity.Variables.Clear();
    identity.SavedStatusChanges.clear();
    identity.AreStatusChangesChanged = true;
    if (isRemadeByReset == false)
    {
        identity.CartItems.fill(ROWOWCartItem());
        identity.CartNum = 0;
        identity.CartWeight = 0;
        identity.AreCartItemsChanged = true;
    }
    identity.MemoPoints.fill(ROWOWMemoPoint());
    identity.AreMemoPointsChanged = true;
    identity.Quests.clear();
    identity.AreQuestsChanged = true;
    identity.Option = 0;
    // MW-DEV chunk W3b (plan 5.2, D-W3a-11): made after the cut, it is cut from the start (no old carried rows of it exist: a reused ID's are a record,
    // and a reset's kept marker stays as it is: INSERT IGNORE), and its saves write its marker (SaveIdentity).  Only when the cut's tables are there
    // (else no gate reads markers).  RecordedCarriedSet is left as it is: NONE, or the reset identity's record (its saves write it back).  Never for an
    // identity that was loaded made
    if (AreCarriedSetCutTablesReady() == true)
    {
        identity.IsCarriedSetCut = true;
        identity.IsCarriedSetCutMarkerPending = true;
    }
}

void ROWOWMod::MakeNewIdentity(Player* player, ROWOWIdentity& identity)
{
    player->MarkCurrenciesChanged(); // MW-DEV 77: a made identity gives the character its zeny pool (Midgard's currency row)
    // MW-DEV chunk W3b phase B (O-162, PHASEB-PLAN 15.1, 15.2, 15.6 N-1/N-2; Nathan O-223..O-227): the one place an identity is made (EnterROForm's first
    // arrival, .ro create), so a reset's kept things are handled the same at both
    InitNewIdentity(identity);
    identity.IsNewIdentityPending = true;
    MarkROProgression(player); // MW-DEV chunk 35-R1b (M6): a row's identity made (not made: count 0 -> its job level 1, skill points 0)
    MarkClassBook(player); // MW-DEV 68b: an identity made (its linked class's stage: a reset's or a new class's identity, not made, had stage 0)
    // An identity made is an adoption trigger for its class (PHASEB-PLAN 5.2): a class whose login attempt found it not made waits for nothing else
    if (identity.ClassID != 0)
        GetClassLinks(player)->RequestAdoption(identity.ClassID);
    if (identity.IsRemadeByReset == true)
    {
        identity.IsResetCleanupPending = true; // MW-DEV chunk W3b phase B fix batch (review S2): SaveIdentity's first save deletes the old progress rows
        // The cart: copied by the reset in this session (the reset's commit is queued, unwaited: a read now could see the rows from before it), else read
        // now (a relog since: the commit has run).  Only its weight is worked out for the copy
        if (identity.IsCartKeptByReset == true)
            StatusCalcCartWeight(player, identity);
        else
            LoadIdentityCart(player, identity);
        identity.IsCartKeptByReset = false;
        // The family stays (O-223): a child (a parent named) starts again as a Baby Novice, not a Novice
        ROWOWFamily const family = GetFamily(identity.IdentityID);
        if (family.FatherID != 0 || family.MotherID != 0)
            identity.JobID = ROWOW_JOB_BABY;
        LOG_INFO("module.ROWOW", "{} ({}): Ragnarok identity {} is made again after its reset: a level 1 {}; its bags, items, worn set, cart ({} slots used) and family "
            "are kept, and it gets no start items", player->GetName(), player->GetGUID().GetCounter(), identity.IdentityID, identity.JobID == ROWOW_JOB_BABY ?
            "Baby Novice (its family names a parent)" : "Novice", identity.CartNum);
    }
}

bool ROWOWMod::AppendLinkMadeIdentityRows(Player* player, ROWOWIdentity const& body, ROWOWIdentity& made, CharacterDatabaseTransaction trans) const
{
    // MW-DEV4 round 32 (Lane RO, SECMAKE): a Secondary's new identity made at its link (MakeSecondaryLinkedIdentity) with what a first entry writes to the
    // identity's own rows: EnterROForm -> MakeNewIdentity -> InitNewIdentity (a level 1 Novice, base 1, job 1, no exp, the start status points, stats 1,
    // HP and SP full, the start point as its save point, the hotbar's Auto Attack and way out), then SaveIdentity's first save: its row, its
    // carried-set marker (outcome 4, so the row never exists without it) and its two action rows.  The first save's other identity tables get only
    // DELETEs of nothing for a new ID (skills, variables, statuses, cart, memo, tether, quests): none is written.  Not the character's rows
    // (mod_rowow_identity_character, the job history), no item, no start store.  Two columns differ, because this identity is not in the form: in_form 0
    // and no return position.  The head is the body's shared one, as a first entry's.  Zeny 0 (the lane review's rule): a link-made identity never
    // mints zeny.  Shared zeny lives in the character's row, never read from an identity row; with none shared yet this row's 0 is what a later
    // fallback could take, never StartZeny (the Primary's own first entry still gives StartZeny, InitNewIdentity on the body).  INSERT IGNORE
    // throughout: never over a row there
    made.CharacterGUID = player->GetGUID().GetCounter();
    made.HairStyle = body.HairStyle;
    made.HairColor = body.HairColor;
    InitNewIdentity(made);
    made.Zeny = 0;
    uint32 const guid = made.IdentityID;
    uint32 const now = uint32(GameTime::GetGameTime().count());
    ROWOWPosition const& savePoint = made.SavePoint;
    ROWOWPosition const& lastPosition = made.LastPosition;
    ROWOWPosition const& returnPosition = made.ReturnPosition;
    trans->Append("INSERT IGNORE INTO `mod_rowow_identity` (`guid`, `job`, `base_level`, `base_exp`, `job_level`, `job_exp`, `status_points`, `skill_points`, `str`, `agi`, `vit`, "
        "`int`, `dex`, `luk`, `hp`, `sp`, `zeny`, `save_map`, `save_x`, `save_y`, `save_z`, `save_o`, `last_map`, `last_x`, `last_y`, `last_z`, `last_o`, `return_map`, "
        "`return_x`, `return_y`, `return_z`, `return_o`, `hair_style`, `hair_color`, `in_form`, `option`, `fame`, `carried_set`, `updated`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, "
        "{}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {})",
        guid, made.JobID, made.BaseLevel, made.BaseExp, made.JobLevel, made.JobExp, made.StatusPoints, made.SkillPoints,
        made.Stats[0], made.Stats[1], made.Stats[2], made.Stats[3], made.Stats[4], made.Stats[5], made.HP, made.SP, made.Zeny,
        GetPositionMapValue(savePoint), savePoint.X, savePoint.Y, savePoint.Z, savePoint.O, GetPositionMapValue(lastPosition), lastPosition.X, lastPosition.Y,
        lastPosition.Z, lastPosition.O, GetPositionMapValue(returnPosition), returnPosition.X, returnPosition.Y, returnPosition.Z, returnPosition.O,
        made.HairStyle, made.HairColor, made.IsInForm == true ? 1 : 0, made.Option, made.Fame, made.RecordedCarriedSet, now);
    bool isMarkerAppended = false;
    if (made.IsCarriedSetCutMarkerPending == true && AreCarriedSetCutTablesReady() == true)
    {
        trans->Append("INSERT IGNORE INTO `mod_rowow_identity_carried_migration` (`identity`, `guid`, `state_found`, `outcome`, `migrated_at`) VALUES ({}, {}, {}, {}, {})",
            guid, player->GetGUID().GetCounter(), uint32(ROWOW_CARRIED_SET_NONE), uint32(ROWOW_CARRIED_CUT_OUTCOME_MADE_AFTER_CUT), now);
        isMarkerAppended = true;
    }
    for (auto const& actionByButton : made.ActionsByButton)
        trans->Append("INSERT IGNORE INTO `mod_rowow_identity_action` (`guid`, `button`, `action`) VALUES ({}, {}, {})", guid, actionByButton.first, actionByButton.second);
    return isMarkerAppended;
}

void ROWOWMod::GiveNewIdentityStartItems(Player* player, ROWOWIdentity& identity)
{
    // A new identity's start items, each to be worn put on in its RO equipment position.  Once.  MW-DEV chunk W3b (research 19 3.3 point 7, D666): no
    // carried set is put on the character for it any more, so this no longer waits for one.  MW-DEV chunk W3b phase B (delta 1, PHASEB-PLAN 6, A1/A2;
    // W2a note 9): this runs at the arrival (at a login: inside AddPlayerToMap, while the session is still loading) and from .ro create, where W2.3 is not
    // asked.  So only the worn items are given here (made in no inventory and put on); the general bags and the unworn items are the START STORE, done
    // by the session update once the class's set is adopted and its inventory is loaded (RunStartStore), else mailed (no class, 30 s, a logout, the
    // identity in use changing first)
    if (identity.IsNewIdentityPending == false || IsLoginRefused(player) == true) // (W3b fix batch S0)
        return;
    // MW-DEV chunk W3b phase B (O-162, PHASEB-PLAN 15.2, N-4): one made again after a reset keeps its gear: its kept set goes back on (what a Novice can't
    // wear comes off at the form's next equipment check, PCCheckItem: to the bags, else by mail, O-227), and it gets no start items and no bags (the
    // refill fills only empty bag places).  A repeated reset farms nothing
    if (identity.IsRemadeByReset == true)
    {
        ActivateIdentityEquipment(player, identity);
        identity.IsEquipmentChanged = true;
        identity.IsNewIdentityPending = false;
        identity.IsRemadeByReset = false;
        return;
    }
    // The new identity's own world equipment set, for what it starts wearing (an empty one)
    ActivateIdentityEquipment(player, identity);
    identity.StartStoreItems.clear();
    for (ROWOWStartItem const& startItem : StartItems)
    {
        // MW-DEV4 chunk R8b-4 (R8b-PLAN 3.5): with the class's equipment a start item to be worn is stored in the class inventory by the start store
        // and worn from there (RunStartStore: the class's group through the core, so the stock slot when the class is the group's choice), never put
        // in world equipment; the amount start_items_pre gives is stored as one stack (it lists no ammunition today)
        if (startItem.EquipPosition == 0 || IsWornIndexFromClass() == true)
        {
            identity.StartStoreItems.push_back(startItem);
            continue;
        }
        // W3b review S3: an item to be worn is made in no inventory and put straight on (Player::PutWorldEquipmentItem takes an item in no slot).  Stored
        // first, it could land in a held inventory (a Ragnarok class inventory while Shared is selected), which the wear cannot take it from
        uint8 slot = GetWornSlot(startItem.EquipPosition);
        Item* item = Item::CreateItem(startItem.ItemTemplateID, startItem.Amount, player);
        InventoryResult result = item != nullptr ? player->PutWorldEquipmentItem(ROWOW_MAP_WORLD, slot, item) : EQUIP_ERR_ITEM_NOT_FOUND;
        if (result == EQUIP_ERR_OK)
        {
            identity.ItemGUIDsByEquipPosition[startItem.EquipPosition] = item->GetGUID().GetCounter();
            SendNewROItem(player, item, item->GetCount()); // Item::CreateItem clamps the count to the stack size
            player->ItemAddedQuestCheck(item->GetEntry(), item->GetCount()); // (W3b fix batch N8: as a stored one counts)
            continue;
        }
        // Never saved (ITEM_NEW, in no slot or queue; PutWorldEquipmentSetItem's refusals touch only its owner field): gone with the object.  The start
        // store (the class inventory, else the mail) gets one in its place
        delete item;
        LOG_ERROR("module.ROWOW", "GiveNewIdentityStartItems: {}'s start item {} couldn't be worn in slot {} ({}): given by the start store instead", player->GetName(),
            startItem.ItemTemplateID, slot, uint32(result));
        identity.StartStoreItems.push_back({ startItem.ItemTemplateID, startItem.Amount, 0 });
    }
    identity.IsEquipmentChanged = true;
    identity.IsNewIdentityPending = false;
    // The start store (the bags are always part of it).  Integrator I-5: a crash before the store or the mail loses these (no set item); this line is what
    // a Game Master gives them back from
    identity.IsStartStorePending = true;
    identity.StartStoreWaitStartMS = 0;
    GetClassLinks(player)->IsStartStorePending = true;
    std::string itemsText;
    for (ROWOWStartItem const& startItem : identity.StartStoreItems)
        itemsText += Acore::StringFormat("{}{} x{}{}", itemsText.empty() == true ? "" : ", ", startItem.ItemTemplateID, startItem.Amount,
            startItem.EquipPosition != 0 ? Acore::StringFormat(" (worn in position {})", startItem.EquipPosition) : std::string());
    LOG_INFO("module.ROWOW", "{} ({}): new Ragnarok identity {} (class {}): its start store waits for the session update: {} Adventurer's Bags (entry {}) and the start "
        "items it stores: {} (if they are lost, a Game Master gives them back from this line)", player->GetName(), player->GetGUID().GetCounter(), identity.IdentityID,
        identity.ClassID, ROWOW_START_BAG_COUNT, StartBagItemTemplateID, itemsText.empty() == true ? std::string("none") : itemsText);
}

void ROWOWMod::RunStartStore(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links)
{
    // MW-DEV chunk W3b phase B (delta 1, PHASEB-PLAN 6, D666; W2.3).  The session update, after the adoption pass, the player settled.  The invariant: no
    // W2.3 into a class inventory whose identity is not adopted.  So it waits, with no time limit, while the class's marker is not adopted (the identity's
    // making is an adoption trigger), then up to 30 s (counted from then) while its inventory is not loaded (the arrival repair seats the class).  Then
    // the bags into the empty bag places (GiveStartBags) and each unworn item into the class inventory (W2.3, bagPlace -1): no room, by mail; another
    // refusal, tried again at the next update.  No class (ClassID 0: since R3 a page-made identity is always linked, so this is a fail-safe only;
    // R3-REBASE-CHECK N4) or the 30 s passed: the unworn items by mail, no bags (the refill gives them once the class is adopted and loaded)
    links.IsStartStorePending = identity.IsStartStorePending;
    if (identity.IsStartStorePending == false)
        return;
    if (identity.ClassID == 0)
    {
        MailStartStoreItems(player, identity, "it has no Ragnarok class");
        return;
    }
    if (links.AdoptedClassIDs.count(identity.ClassID) == 0)
        return;
    MWClassId const cls(MW_WORLD_MIDGARD, identity.ClassID);
    uint8 const inventory = player->GetCarriedInventoryOfClass(cls);
    if (inventory == MW_CARRIED_INVENTORY_COUNT)
    {
        if (identity.StartStoreWaitStartMS == 0)
            identity.StartStoreWaitStartMS = std::max<uint32>(1, getMSTime());
        if (getMSTimeDiff(identity.StartStoreWaitStartMS, getMSTime()) < 30000)
            return;
        MailStartStoreItems(player, identity, "its class inventory was not loaded within 30 s");
        return;
    }
    // MW-DEV4 R8b-4 fix 1 (proof round1 S1b-d; the lane's decision: as in WoW, a new character starts with its gear on).  The core wears nothing from a
    // held inventory, so with start gear to wear the new identity's class inventory is selected here, unless the player has already chosen another class
    // for every group that gear goes in.  The selection's own refusals each send a line, so the ones that can be seen are waited out first (a later
    // update, within the store's 30 s); after that the gear is stored unselected and stays in the bags (logged by WearStartItem)
    if (IsWornIndexFromClass() == true && player->GetSelectedCarriedInventory() != inventory)
    {
        uint8 const classSlot = GetWornClassSlot(player, identity);
        bool isGearForThisClass = false;
        for (ROWOWStartItem const& startItem : identity.StartStoreItems)
        {
            uint8 const group = startItem.EquipPosition != 0 ? GetROEquipGroupOfLocations(startItem.EquipPosition) : ROWOW_EQUIP_GROUP_NONE;
            uint8 const choice = group != ROWOW_EQUIP_GROUP_NONE && classSlot < MAX_MW_CLASS_SLOTS ? player->GetEquipmentChoice(group) : uint8(0xFF);
            if (choice == 0 || choice == classSlot + 1)
                isGearForThisClass = true;
        }
        if (isGearForThisClass == true)
        {
            char const* waitWhy = nullptr;
            if (player->IsInWorld() == false || player->IsBeingTeleported() == true || player->GetSession() == nullptr || player->GetSession()->PlayerLoading() == true)
                waitWhy = "the character is entering or leaving the world";
            else if (player->IsClassSwitchPending() == true || player->IsProfileSwapReloading() == true)
                waitWhy = "a class switch is waiting or running";
            else if (player->GetTradeData() != nullptr)
                waitWhy = "a trade is open";
            else if (player->AreCarriedSlotsBorrowed() == true)
                waitWhy = "the inventories are frozen";
            else if (player->GetLootGUID().IsItem() == true)
                waitWhy = "an item is being looted";
            if (waitWhy != nullptr)
            {
                if (identity.StartStoreWaitStartMS == 0)
                    identity.StartStoreWaitStartMS = std::max<uint32>(1, getMSTime());
                if (getMSTimeDiff(identity.StartStoreWaitStartMS, getMSTime()) < 30000)
                    return;
                LOG_INFO("module.ROWOW", "{} ({}): identity {}'s class inventory {} not selected for its start gear ({} for 30 s): the gear stays in the bags",
                    player->GetName(), player->GetGUID().GetCounter(), identity.IdentityID, uint32(inventory), waitWhy);
            }
            else
            {
                uint8 const selectedBefore = player->GetSelectedCarriedInventory();
                std::string refusal;
                bool const isSelected = player->SelectCarriedInventory(inventory, &refusal);
                LOG_INFO("module.ROWOW", "{} ({}): identity {}'s class inventory {} {} for its start gear (in place of inventory {}){}", player->GetName(),
                    player->GetGUID().GetCounter(), identity.IdentityID, uint32(inventory), isSelected == true ? "selected" : "not selected", uint32(selectedBefore),
                    isSelected == true ? std::string() : ": " + refusal);
            }
        }
    }
    GiveStartBags(player, identity);
    while (identity.StartStoreItems.empty() == false)
    {
        ROWOWStartItem const startItem = identity.StartStoreItems.front();
        Item* stored = nullptr;
        std::string refusal;
        InventoryResult const result = player->StoreNewItemInCarriedInventory(inventory, startItem.ItemTemplateID, startItem.Amount, -1, &stored, &refusal);
        if (result == EQUIP_ERR_OK)
        {
            if (stored != nullptr)
                SendNewROItem(player, stored, startItem.Amount);
            if (stored != nullptr && startItem.EquipPosition != 0)
                WearStartItem(player, identity, stored, startItem.EquipPosition, inventory);
        }
        else if (result == EQUIP_ERR_CANT_DO_RIGHT_NOW)
        {
            // W2.3's passing states (a switch, frozen inventories, entering, leaving, teleporting, the inventory not loaded): a later update
            LOG_INFO("module.ROWOW", "{} ({}): identity {}'s start item {} x{} waits for a later update ({})", player->GetName(), player->GetGUID().GetCounter(),
                identity.IdentityID, startItem.ItemTemplateID, startItem.Amount, refusal);
            return;
        }
        else
        {
            // No room (EQUIP_ERR_INVENTORY_FULL), or a lasting refusal (the world rule, the unique count, no template): by mail, never tried every update
            LOG_INFO("module.ROWOW", "{} ({}): identity {}'s start item {} x{}: not stored in its class inventory ({}: {}): sent by mail", player->GetName(),
                player->GetGUID().GetCounter(), identity.IdentityID, startItem.ItemTemplateID, startItem.Amount, uint32(result), refusal);
            MailStartItem(player, startItem.ItemTemplateID, startItem.Amount, "your Ragnarok bags could not take it");
        }
        identity.StartStoreItems.erase(identity.StartStoreItems.begin());
    }
    identity.IsStartStorePending = false;
    links.IsStartStorePending = false;
    LOG_INFO("module.ROWOW", "{} ({}): identity {}'s start store is done (class {} inventory {})", player->GetName(), player->GetGUID().GetCounter(), identity.IdentityID,
        identity.ClassID, uint32(inventory));
    player->SaveToDB(false, false);
}

void ROWOWMod::MailStartStoreItems(Player* player, ROWOWIdentity& identity, char const* why)
{
    // MW-DEV chunk W3b phase B (delta 1, PHASEB-PLAN 6): the start store given up: its unworn items by mail, never a bag (S2: the refill gives the bags)
    for (ROWOWStartItem const& startItem : identity.StartStoreItems)
        MailStartItem(player, startItem.ItemTemplateID, startItem.Amount, why);
    LOG_INFO("module.ROWOW", "{} ({}): identity {}'s start store is given up ({}): {} start items sent by mail, no bag (the refill gives them later)", player->GetName(),
        player->GetGUID().GetCounter(), identity.IdentityID, why, identity.StartStoreItems.size());
    identity.StartStoreItems.clear();
    identity.IsStartStorePending = false;
    if (ROWOWClassLinks* links = player->CustomData.Get<ROWOWClassLinks>("ROWOWClassLinks"))
        links->IsStartStorePending = false;
}

void ROWOWMod::WearStartItem(Player* player, ROWOWIdentity& identity, Item* item, uint32 equipPosition, uint8 inventory)
{
    // MW-DEV4 chunk R8b-4 (R8b-PLAN 3.5; R8b-3-BUILD deferred "start gear not worn"): a start item to be worn, just stored in the class inventory, is
    // worn by RO's own path (PCEquipItem: the identity's class's group for the position, through the core's WearClassEquipmentItem, then the index and
    // its consequences).  Only from a stock bag place (the class inventory selected: the core wears nothing from a held inventory; RunStartStore selects it
    // for start gear (fix 1), and an item left in a held one is not kept owed: it stays in the bags) and only when RO's rules let this identity wear it
    // (PCIsEquip, judged first so that a start item it may not wear, such as ammunition with no bow, stays in the bags with no refusal line).  A group
    // whose choice is another class's puts it in the class's container place, not worn (the core's rule).  Anything else leaves it in the bags, logged
    // MW-DEV4 R8b-4 fix 1 (review S2): quiet.  PCEquipItem sends a line for each of its refusals (and the core's stock swap its red error), which the
    // player never asked for here, so its class path is followed with every refusal judged first and only logged: the stock rules by CanEquipItem
    // (swap allowed) for a stock group of this class, then the core's WearClassEquipmentItem and the index (UpdateWornIndexFromClass)
    char const* why = nullptr;
    InventoryResult wearResult = EQUIP_ERR_OK;
    std::string wearReason;
    ROWOWItem const* roItem = GetROItem(item);
    uint32 wearPosition = roItem != nullptr ? uint32(PCEquipPoint(player, identity, *roItem)) & equipPosition : 0;
    if (wearPosition == ROWOW_EQUIP_POSITION_ACC)
        wearPosition = GetIdentityEquippedItem(player, ROWOW_EQUIP_POSITION_ACC_R) != nullptr ? ROWOW_EQUIP_POSITION_ACC_L : ROWOW_EQUIP_POSITION_ACC_R;
    else if (wearPosition == ROWOW_EQUIP_POSITION_ARMS && roItem->Locations == ROWOW_EQUIP_POSITION_HAND_R)
        wearPosition = GetIdentityEquippedItem(player, ROWOW_EQUIP_POSITION_HAND_R) != nullptr ? ROWOW_EQUIP_POSITION_HAND_L : ROWOW_EQUIP_POSITION_HAND_R;
    uint8 const group = GetROEquipGroupOfLocations(wearPosition);
    uint8 const classSlot = GetWornClassSlot(player, identity);
    if (player->GetSelectedCarriedInventory() != inventory || player->GetItemByPos(item->GetBagSlot(), item->GetSlot()) != item)
        why = "it is in a class inventory that is not selected";
    else if (roItem == nullptr || IsROGearWearable(player) == false || PCIsEquip(player, identity, item) != ROWOW_EQUIP_ACK_OK)
        why = "the identity may not wear it";
    else if (wearPosition == 0 || group == ROWOW_EQUIP_GROUP_NONE || classSlot >= MAX_MW_CLASS_SLOTS)
        why = "it has no place in the class's equipment";
    else if ((identity.IsInForm == true && (identity.ChatRoomID != 0 || PCCantAct(player) == true)) || identity.CanEquipTick > GetTick() ||
        IsROEquipStripped(player, *roItem) == true)
        why = "the identity cannot put it on now";
    else
    {
        ROWOWForcedEquipScope forcedScope(player);
        uint16 dest = 0;
        if (group < EQUIPMENT_SLOT_END && player->GetEquipmentChoice(group) == classSlot + 1)
            wearResult = player->CanEquipItem(group, dest, item, true);
        if (wearResult != EQUIP_ERR_OK)
            why = "the stock rules refuse it now";
        else
        {
            bool isErrorSent = false;
            wearResult = player->WearClassEquipmentItem(classSlot, group, item, &wearReason, &isErrorSent);
            if (wearResult != EQUIP_ERR_OK)
                why = isErrorSent == true ? "the wear was refused (the core sent its error)" : "the wear was refused";
            else
                UpdateWornIndexFromClass(player, identity);
        }
    }
    if (why == nullptr)
    {
        bool const isWorn = GetIdentityEquipPosition(identity, item->GetGUID().GetCounter()) != 0;
        LOG_INFO("module.ROWOW", "{} ({}): identity {}'s start item {} (entry {}, x{}) {} position {}", player->GetName(), player->GetGUID().GetCounter(),
            identity.IdentityID, item->GetGUID().GetCounter(), item->GetEntry(), item->GetCount(), isWorn == true ? "is worn in" :
            "is in its class's container place (another class is the group's choice), not worn, for", equipPosition);
        return;
    }
    LOG_INFO("module.ROWOW", "{} ({}): identity {}'s start item {} (entry {}, x{}) stays in the bags, not worn in position {}: {} ({}{})", player->GetName(),
        player->GetGUID().GetCounter(), identity.IdentityID, item->GetGUID().GetCounter(), item->GetEntry(), item->GetCount(), equipPosition, why, uint32(wearResult), wearReason.empty() == true ? std::string() : ": " + wearReason);
}

void ROWOWMod::MailStartItem(Player* player, uint32 itemTemplateID, uint32 amount, char const* why)
{
    // A start item by mail (the mail is the character's, taken out of the form), in a transaction of its own.  MW-DEV chunk W3b phase B fix batch (review
    // N5): the body says why (the store's own words: no room, no class, 30 s, a logout, a reset, the identity in use changing)
    CharacterDatabaseTransaction mailTrans = CharacterDatabase.BeginTransaction();
    MailDraft draft("Ragnarok Online", Acore::StringFormat("A start item of your Ragnarok identity was sent to you here ({}).", why));
    if (Item* mailItem = Item::CreateItem(itemTemplateID, amount, player))
    {
        mailItem->SaveToDB(mailTrans);
        draft.AddItem(mailItem);
    }
    draft.SendMailTo(mailTrans, MailReceiver(player), MailSender(MAIL_NORMAL, 0, MAIL_STATIONERY_GM));
    CharacterDatabase.CommitTransaction(mailTrans);
}

void ROWOWMod::GiveStartBags(Player* player, ROWOWIdentity& identity)
{
    // RO has 100 inventory entries of up to 30,000, a new Warcraft character a 16 slot backpack, so a Ragnarok identity's class bags hold a few general
    // bags (Nathan 2026-11-02, D666: the Adventurer's Bags, ROWOW_START_BAG_COUNT of StartBagItemTemplateID).  MW-DEV chunk W3b: they go only into the
    // EMPTY bag places of the identity's class inventory, and are never mailed (review S2: a mailed or stored bag would be an extra bag once the refill
    // fills the places).  A place that is taken, or no class inventory loaded, gets none now: the refill gives it later.  MW-DEV chunk W3b phase B: from
    // the start store only (the session update), into the loaded inventory of the identity's class (FillEmptyBagPlaces)
    if (identity.ClassID == 0)
        return;
    uint8 const inventory = player->GetCarriedInventoryOfClass(MWClassId(MW_WORLD_MIDGARD, identity.ClassID));
    if (inventory != MW_CARRIED_INVENTORY_COUNT)
        FillEmptyBagPlaces(player, inventory, "a new identity's start bags");
}

uint32 ROWOWMod::FillEmptyBagPlaces(Player* player, uint8 inventory, char const* why)
{
    // MW-DEV chunk W3b phase B (D666, PHASEB-PLAN 6; W2.3 with bagPlace 0-3).  Each EMPTY bag place of a loaded class inventory gets an Adventurer's Bag.
    // Empty: selected, its stock bag place holds nothing; held, no held bag is at that place.  A place reserved by the loader is not visible here: W2.3
    // refuses it (logged; the next trigger tries again).  Never mailed, never into Shared.  One line per bag.  The session update only (W2.3 is asked in
    // the world, never from a load or logout hook).  The bags given
    if (StartBagItemTemplateID == 0 || inventory == MW_CARRIED_INVENTORY_SHARED || inventory >= MW_CARRIED_INVENTORY_COUNT ||
        player->IsCarriedInventoryLoaded(inventory) == false)
        return 0;
    bool const isSelected = player->GetSelectedCarriedInventory() == inventory;
    uint32 givenCount = 0;
    for (uint8 bagPlace = 0; bagPlace < std::min<uint8>(ROWOW_START_BAG_COUNT, INVENTORY_SLOT_BAG_END - INVENTORY_SLOT_BAG_START); bagPlace++)
    {
        bool isTaken = false;
        if (isSelected == true)
            isTaken = player->GetItemByPos(INVENTORY_SLOT_BAG_0, uint8(INVENTORY_SLOT_BAG_START + bagPlace)) != nullptr;
        else
            player->ForEachCarriedItem(uint8(1u << inventory), [player, bagPlace, &isTaken](Item* item, uint8 /*itemInventory*/)
            {
                uint8 heldInventory = MW_CARRIED_INVENTORY_COUNT;
                uint8 heldPlace = 0;
                if (player->IsHeldCarriedBag(item, &heldInventory, &heldPlace) == false || heldPlace != bagPlace)
                    return true;
                isTaken = true;
                return false;
            });
        if (isTaken == true)
            continue;
        Item* stored = nullptr;
        std::string refusal;
        InventoryResult const result = player->StoreNewItemInCarriedInventory(inventory, StartBagItemTemplateID, 1, int8(bagPlace), &stored, &refusal);
        if (result != EQUIP_ERR_OK)
        {
            LOG_INFO("module.ROWOW", "{} ({}): {}: no Adventurer's Bag into inventory {}'s bag place {} ({}: {})", player->GetName(), player->GetGUID().GetCounter(), why,
                uint32(inventory), uint32(bagPlace), uint32(result), refusal);
            continue;
        }
        givenCount++;
        if (stored != nullptr)
            SendNewROItem(player, stored, 1);
        LOG_INFO("module.ROWOW", "{} ({}): {}: an Adventurer's Bag (entry {}) into inventory {}'s bag place {} ({})", player->GetName(), player->GetGUID().GetCounter(), why,
            StartBagItemTemplateID, uint32(inventory), uint32(bagPlace), isSelected == true ? "selected" : "held");
    }
    return givenCount;
}

void ROWOWMod::RunBagRefill(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links)
{
    // MW-DEV chunk W3b phase B (D666, O-106 yes: older characters' classes get their Adventurer's Bags too; PHASEB-PLAN 6; Integrator I-1).  The session
    // update, after the adoption pass and the start store; asked by the login, a class switch's end and an adoption.  Every linked class whose set is
    // adopted (AdoptedClassIDs: never before, so no W2.3 goes into an inventory whose identity is not adopted), whose identity is made, whose inventory is
    // loaded, and whose identity has no start store waiting (that store gives its bags): its empty bag places filled.  State 0 identities included.  One
    // pass per request; a refusal waits for the next request
    if (links.IsRefillPending == false)
        return;
    links.IsRefillPending = false;
    if (StartBagItemTemplateID == 0)
        return;
    for (auto const& linkPair : links.LinksByClassID)
    {
        uint16 const classID = linkPair.first;
        if (links.AdoptedClassIDs.count(classID) == 0 || IsLinkedIdentityMade(player, identity, linkPair.second.IdentityID) == false)
            continue;
        if (linkPair.second.IdentityID == identity.IdentityID && identity.IsStartStorePending == true)
            continue;
        uint8 const inventory = player->GetCarriedInventoryOfClass(MWClassId(MW_WORLD_MIDGARD, classID));
        if (inventory == MW_CARRIED_INVENTORY_COUNT)
            continue;
        FillEmptyBagPlaces(player, inventory, Acore::StringFormat("the refill of Ragnarok class {}", classID).c_str());
    }
}

bool ROWOWMod::IsROGearWearable(Player const* player) const
{
    // MW-DEV chunk W3b (D587, RE2): the identity in use is loaded and made, and linked to a Ragnarok class that is in a class slot.  In the form the
    // Primary is a Midgard class and the identity in use is its class's; out of it, the class needs to be in a slot.  Its bags are no longer a question
    // (the carried sets are gone): the gear comes from wherever the bags in the stock slots hold it
    if (player == nullptr)
        return false;
    ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (identity == nullptr || identity->IsLoaded == false || identity->Exists == false || identity->ClassID == 0)
        return false;
    MWClassId const cls(MW_WORLD_MIDGARD, identity->ClassID);
    for (MWActiveClass const* slot : { &player->GetPrimaryClass(), &player->GetSecondaryClass(), &player->GetBonusClass() })
        if (slot->IsSet() && slot->cls == cls)
            return true;
    return false;
}

bool ROWOWMod::IsMidgardClassInventorySelected(Player const* player) const
{
    // The selected carried inventory (the stock slots) is a class inventory loaded for a Midgard class.  Shared (0) is no class's
    uint8 world = 0;
    uint32 key = 0;
    return player != nullptr && player->GetSelectedCarriedInventory() != MW_CARRIED_INVENTORY_SHARED &&
        player->GetCarriedInventoryClass(player->GetSelectedCarriedInventory(), world, key) == true && world == MW_WORLD_MIDGARD;
}

bool ROWOWMod::IsStartBagMoveRefused(Player* player, uint8 sourceBag, uint8 sourceSlot, uint8 destinationBag, uint8 destinationSlot) const
{
    // MW-DEV chunk W3b (RB3 re-expressed, D586): with a Midgard class inventory selected, its Adventurer's Bags can't be taken off: one only changes places
    // with another bag place.  A move puts each of its two places' items in the other, so a bag place holding one may only meet another bag place (a
    // destroy, or a move to anywhere in the bags, has no bag place on its other side).  Any character, in the form or out of it.  MW-DEV chunk W3b phase
    // B (W2.6, W2a note 7, plan A5): the class inventory's held bag places (not selected) are the core's carried moves, which ask the class handler's
    // MayBagLeaveCarriedBagPlace and MayCarriedBagPlaceHold (ROWOW_ClassHandler.cpp); a selected stock bag place leaving by the core's move is refused by
    // the core before any destination, so the 0x549 move needs nothing here.  This packet filter stays for the stock item opcodes (the sale included)
    if (StartBagItemTemplateID == 0 || IsMidgardClassInventorySelected(player) == false)
        return false;
    auto isStartBagAt = [player, this](uint8 bag, uint8 slot)
    {
        Item* item = IsCarriedBagSlot(bag, slot) == true ? player->GetItemByPos(bag, slot) : nullptr;
        return item != nullptr && item->GetEntry() == StartBagItemTemplateID;
    };
    if (isStartBagAt(sourceBag, sourceSlot) == true && IsCarriedBagSlot(destinationBag, destinationSlot) == false)
        return true;
    return isStartBagAt(destinationBag, destinationSlot) == true && IsCarriedBagSlot(sourceBag, sourceSlot) == false;
}

bool ROWOWMod::CreateIdentity(Player* player, uint32 hairStyle, uint32 hairColor)
{
    // The character creation (.ro create; a GM and debug command since T786 row C removed the Ragnarok page): a new Novice with the hair picked, given its start items (GiveNewIdentityStartItems: the worn
    // ones now; MW-DEV chunk W3b phase B, A2: its bags and unworn items by the session update's start store, one code path with the arrival's), and saved.  It goes into the RO world by .ro enter, to the training ground
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false || IsLoginRefused(player) == true || identity->Exists == true || identity->IsInForm == true || IsROMap(player->GetMapId()) == true)
        return false;
    // MW-DEV chunk R3 (R3-PLAN N7; K1): never for the empty identity (its rows would be made and saved under ID 0).  An identity is a Ragnarok class's
    if (identity->IdentityID == 0)
    {
        ChatHandler(player->GetSession()).SendNotification("Take a Ragnarok Online class to play one of your Ragnarok Online characters.");
        return false;
    }
    // One head for every save slot (Nathan 2026-11-09): the hair is picked for the character's first identity only, and one made beside others has theirs.
    // MW-DEV chunk 18.6 (18.6-PLAN 2.4): a stored head (mod_rowow_identity_character's, written at character creation: IsHairShared) wins too, and the
    // arguments are ignored
    bool isHairPicked = HasOtherIdentity(player, *identity) == false && identity->IsHairShared == false;
    if (isHairPicked == true && HeadSpellIDsByKey.find(GetHeadKey(hairStyle, hairColor, ROWOWGetOwnGender(player) == GENDER_MALE)) == HeadSpellIDsByKey.end())
        return false;
    if (player->IsInCombat() == true || player->IsAlive() == false || player->IsBeingTeleported() == true)
        return false;
    MakeNewIdentity(player, *identity); // MW-DEV chunk W3b phase B: InitNewIdentity, IsNewIdentityPending, a reset's kept things (O-162)
    ReportClassProgress(player, *identity, identity->IsRemadeByReset); // MW-DEV stage 10 chunk 10.3: a Ragnarok class's identity made (again): its record follows (MW-DEV4 F1: lowered only by a reset)
    if (isHairPicked == true)
    {
        identity->HairStyle = uint8(hairStyle);
        identity->HairColor = uint8(hairColor);
    }
    RecordJobHistory(player, *identity, identity->JobID);
    GiveNewIdentityStartItems(player, *identity);
    player->SaveToDB(false, false);
    LOG_INFO("module.ROWOW", "{} made a Ragnarok Online character on the Ragnarok page (hair {} {}, {})", player->GetName(), identity->HairStyle, identity->HairColor,
        isHairPicked == true ? "picked" : "the character's stored head");
    SendSpriteJobsToClient(player);
    SendItemCardsToClient(player, *identity, true);
    SendHairToClient(player);
    SendROStatusToClient(player); // MW-DEV chunk R7a (the R7a-PLAN 2.3 writer list): made out of the form (the Ragnarok page), its first status with its start gear
    return true;
}

bool ROWOWMod::CheckCreateSections(MWCreateBlock const& block, std::string const& name, std::string& reason) const
{
    // MW-DEV chunk 18.6 (18.6-PLAN 2.1, V0-V8): character creation with a Ragnarok class (the core's 18.4a create block; research 18 screen 4: the
    // Midgard gender, the head, one job line).  The core checked sections 1, 4 and 5 first and dropped a not-offered world's class and section 4 entry
    // (section 2's raw bytes stay); it refuses section 2 without world 1 set up, a set-up world without its class, a section 2 under 2 bytes, a gender
    // past female and a Midgard class in a slot other than 3, so V2, V4, V5 and V8 are guards.  The reasons are a player's creation's log line (the
    // core's INFO "Character creation stopped by a module"): no errgate words.  The world thread; startup data only (the head table, the registry)
    MWCreateClass const* cls = block.GetClass(MW_WORLD_MIDGARD);
    MWCreateIdentity const* midgard = block.GetIdentity(MW_WORLD_MIDGARD);
    std::vector<uint8> const* head = block.GetSection(MW_CREATE_SECTION_RAGNAROK);
    // V0: the module is off.  The core ignored world 1 already (not offered: no record, no identity row)
    if (IsEnabled == false)
    {
        if (cls != nullptr || midgard != nullptr || head != nullptr)
            LOG_INFO("module.ROWOW", "creation of {}: the Ragnarok sections are ignored (mod-rowow is off)", name);
        return true;
    }
    // V1: world 1 is not set up.  With section 2 still there, the core dropped the class as not offered (with section 2 and no world 1 sent, its shape
    // check would have stopped the creation): the head is ignored and nothing is written (AppendCreateRows keys on the same entry)
    if (cls == nullptr)
    {
        if (head != nullptr)
            LOG_INFO("module.ROWOW", "creation of {}: the Ragnarok sections are ignored (Midgard is not set up: its class is not offered)", name);
        return true;
    }
    // V2 (a guard: the core drops a class that is not offered before this hook)
    MWClassId const midgardClass(MW_WORLD_MIDGARD, cls->classId);
    if (sMWClassMgr->IsClassOffered(midgardClass) == false)
    {
        LOG_INFO("module.ROWOW", "creation of {}: the Ragnarok sections are ignored (Ragnarok class {} is not offered: {})", name, cls->classId,
            sMWClassMgr->GetClassNotOfferedReason(midgardClass));
        return true;
    }
    // V3: world 1 set up with its class needs the head (the core does not check this direction)
    if (head == nullptr)
    {
        reason = Acore::StringFormat("Midgard is set up with class {} but no Ragnarok head (section 2)", cls->classId);
        return false;
    }
    // V4 (a guard: the core's reader stops a section 2 under 2 bytes).  A longer one is fine: its tail is a later version's (the append rule)
    if (head->size() < 2)
    {
        reason = Acore::StringFormat("the Ragnarok head section has {} bytes, 2 needed", head->size());
        return false;
    }
    // V5 (a guard: the core's shape check stops a gender past female, and a class of a world it does not set up)
    if (midgard == nullptr || (midgard->gender != GENDER_MALE && midgard->gender != GENDER_FEMALE))
    {
        reason = Acore::StringFormat("Midgard gender {} is not male or female", midgard != nullptr ? std::to_string(midgard->gender) : std::string("none"));
        return false;
    }
    // V6: the head, in the Midgard gender (mod_rowow_head: styles 1-42, colors 0-8; style 0 is "no head" to LoadIdentityCharacter, never in the table)
    uint32 const hairStyle = (*head)[0];
    uint32 const hairColor = (*head)[1];
    bool const isMale = midgard->gender == GENDER_MALE;
    if (HeadSpellIDsByKey.find(GetHeadKey(hairStyle, hairColor, isMale)) == HeadSpellIDsByKey.end())
    {
        reason = Acore::StringFormat("no Ragnarok head {}/{} for a {} Midgard character", hairStyle, hairColor, isMale == true ? "male" : "female");
        return false;
    }
    // V7: the class has a line (LinkClassIdentity's own guard)
    if (sMWClassMgr->GetClassInfo(midgardClass) == nullptr || sMWClassMgr->GetClassStages(midgardClass).empty() == true)
    {
        reason = Acore::StringFormat("Ragnarok class {} has no line", cls->classId);
        return false;
    }
    // V8 (a guard: the core's shape check allows only slot 3, the world's held Primary, for world 1)
    if (cls->slot != MW_CREATE_SLOT_HELD)
    {
        reason = Acore::StringFormat("Ragnarok class {} is in slot {}; Midgard takes only slot 3", cls->classId, uint32(cls->slot));
        return false;
    }
    return true;
}

namespace
{
    constexpr uint8 ROWOW_STATE_SECTION_ID = 17;          // SHARED: the character service's module state sections (the Integrator's Q-D5)
    constexpr uint8 ROWOW_STATE_SECTION_VERSION = 1;
    constexpr uint8 ROWOW_STATE_FLAG_ROW = 0x01;          // The character has a mod_rowow_identity_character row
    CharacterDatabaseStatements StateHeadStatement = MW_MODULE_STATEMENT_NONE; // CORE-MODSTMT: section 17's read (RegisterCharacterStatements)
    constexpr uint8 ROWOW_STATE_OLD_JOB_TAG = 1;          // MW-DEV 18.27 old profiles: its key among the module's queries of the state read (no section id)
    constexpr uint8 ROWOW_STATE_LOOK_JOB_TAG = 2;         // MW-DEV4 T1316: StateLookJobStatement's key (no section id)
    CharacterDatabaseStatements StateOldJobStatement = MW_MODULE_STATEMENT_NONE;
    CharacterDatabaseStatements StateLookJobStatement = MW_MODULE_STATEMENT_NONE; // MW-DEV4 T1316
    // The character's identities (GetCharacterIdentityIDs(guid, false)'s set), as a subquery for one UPDATE in the service's transaction
    std::string GetCharacterIdentitySetSQL(ObjectGuid::LowType guid)
    {
        return fmt::format("(`guid` = {0} OR `guid` IN (SELECT `identity` FROM `mod_rowow_identity_slot` WHERE `guid` = {0} UNION SELECT `identity` "
            "FROM `mod_rowow_class_identity` WHERE `guid` = {0} UNION SELECT `identity` FROM `mod_rowow_identity_placement` WHERE `guid` = {0}))", guid);
    }
}

void ROWOWMod::RegisterCharacterServiceState() const
{
    // MW-DEV 18.27b (Lane Core M-B1, C4): Midgard's section is registered for op 1's guard in the commit that ships it, and only while the module is
    // on (off: no section, so no guard: Q-B2).  A .reload that turns the module off leaves it registered until the restart (C2: the safe direction)
    if (IsEnabled == true)
        RegisterMWStateSection(MW_WORLD_MIDGARD, ROWOW_STATE_SECTION_ID, "mod-rowow");
}

void ROWOWMod::RegisterCharacterStatements()
{
    // CORE-MODSTMT (PLAN-MODSTMT Rev 1): the module's own prepared statements, before the configuration is read, so whether the module is on or not
    // (its tables exist either way: its SQL updates run anyway)
    StateHeadStatement = RegisterMWModuleStatement("mod-rowow", "state head", "SELECT `hair_style`, `hair_color`, (SELECT n.`gender` FROM "
        "`mw_character_identity` n WHERE n.`guid` = `mod_rowow_identity_character`.`guid` AND n.`world` = 1) FROM `mod_rowow_identity_character` WHERE `guid` = ?",
        CONNECTION_ASYNC);
    // MW-DEV 18.27 old profiles: the identity a character without a class link plays, as the login finds it (LoadIdentitySlotRecord: the old pick's save slot,
    // else the character's GUID), with the Valkyrie's memo
    StateOldJobStatement = RegisterMWModuleStatement("mod-rowow", "state old job", "SELECT i.`job`, i.`base_level`, v.`value` FROM `mod_rowow_identity` i LEFT JOIN "
        "`mod_rowow_identity_variable` v ON v.`guid` = i.`guid` AND LOWER(v.`name`) = 'advjob' AND v.`index` = 0 WHERE i.`guid` = COALESCE((SELECT s.`identity` FROM "
        "`mod_rowow_identity_slot` s WHERE s.`guid` = ? AND s.`slot` = COALESCE((SELECT c.`slot` FROM `mod_rowow_identity_character` c WHERE c.`guid` = ?), 1)), ?) "
        "AND NOT EXISTS (SELECT 1 FROM `mod_rowow_class_identity` l WHERE l.`guid` = ?)", CONNECTION_ASYNC);
    // MW-DEV4 T1316: the jobs a service's look may show (AppendCharacterServiceLook): each linked class's made identity's, and as class 0 the job picked
    // to be shown, while the character has been it (GetIdentityLookJob's rule)
    StateLookJobStatement = RegisterMWModuleStatement("mod-rowow", "state look job", "SELECT CAST(l.`class_id` AS UNSIGNED), CAST(i.`job` AS UNSIGNED) FROM "
        "`mod_rowow_class_identity` l JOIN `mod_rowow_identity` i ON i.`guid` = l.`identity` WHERE l.`guid` = ? UNION ALL SELECT CAST(0 AS UNSIGNED), CAST(c.`sprite_job` AS UNSIGNED) "
        "FROM `mod_rowow_identity_character` c JOIN `mod_rowow_identity_job_history` h ON h.`guid` = c.`guid` AND h.`job` = c.`sprite_job` WHERE c.`guid` = ? AND "
        "c.`sprite_job` >= 0", CONNECTION_ASYNC);
}

void ROWOWMod::AddCharacterServiceStateQuery(MWCharacterServiceStateHolder& holder, ObjectGuid guid) const
{
    // CORE-MODSTMT: section 17's read, in the service's one async read (it was a blocking one on the world thread)
    if (IsEnabled == false || IsMWModuleStatementReady(StateHeadStatement) == false)
        return;
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(StateHeadStatement);
    stmt->SetData(0, guid.GetCounter());
    holder.AddModuleQuery(MW_WORLD_MIDGARD, ROWOW_STATE_SECTION_ID, stmt);
    if (IsMWModuleStatementReady(StateLookJobStatement) == true) // MW-DEV4 T1316
    {
        stmt = CharacterDatabase.GetPreparedStatement(StateLookJobStatement);
        stmt->SetData(0, guid.GetCounter());
        stmt->SetData(1, guid.GetCounter());
        holder.AddModuleQuery(MW_WORLD_MIDGARD, ROWOW_STATE_LOOK_JOB_TAG, stmt);
    }
    if (IsMWModuleStatementReady(StateOldJobStatement) == false)
        return;
    stmt = CharacterDatabase.GetPreparedStatement(StateOldJobStatement);
    for (uint8 index = 0; index < 4; ++index)
        stmt->SetData(index, guid.GetCounter());
    holder.AddModuleQuery(MW_WORLD_MIDGARD, ROWOW_STATE_OLD_JOB_TAG, stmt);
}

void ROWOWMod::AppendCharacterServiceOldClasses(MWCharacterServiceStateHolder const& holder, std::vector<MWOldWorldClasses>& oldClasses) const
{
    // MW-DEV 18.27 old profiles (PLAN-1827-OLD part B): Midgard's class of a character whose identity has no class yet: the class lines its job is on
    // (GetIdentityClassLines, as the first login places it).  One line: the pick; several (a Swordman): held only, so the page asks; a Novice with no memo
    // is on every line, which says nothing, so nothing is sent.  The world thread: the read's rows and startup data only
    if (IsEnabled == false)
        return;
    PreparedQueryResult result = holder.GetModuleResult(MW_WORLD_MIDGARD, ROWOW_STATE_OLD_JOB_TAG);
    if (!result)
        return;
    Field* fields = result->Fetch();
    ROWOWIdentityFacts facts;
    facts.IsMade = true;
    facts.JobID = fields[0].Get<uint16>();
    facts.BaseLevel = fields[1].Get<uint8>();
    facts.AdvJobID = fields[2].IsNull() == true ? 0 : uint32(std::clamp<int64>(fields[2].Get<int64>(), 0, int64(0xFFFFFFFF)));
    int32 step = -1;
    uint16 memoClassID = 0;
    bool isMemoContradicted = false;
    std::vector<uint16> lines = GetIdentityClassLines(facts, step, memoClassID, isMemoContradicted);
    std::erase_if(lines, [](uint16 classID) { return sMWClassMgr->IsClassOffered(MWClassId(MW_WORLD_MIDGARD, classID)) == false; });
    if (lines.empty() == true || (step == 0 && memoClassID == 0))
        return;
    MWOldWorldClasses midgard;
    midgard.world = MW_WORLD_MIDGARD;
    for (uint16 classID : lines)
        midgard.held.push_back({ classID, uint8(std::clamp<uint32>(facts.BaseLevel, 1, 255)) });
    if (lines.size() == 1)
    {
        midgard.pickSlot = MW_CREATE_SLOT_HELD;
        midgard.pickClassId = lines.front();
    }
    oldClasses.push_back(std::move(midgard));
}

void ROWOWMod::AppendCharacterServiceState(MWCharacterServiceStateHolder const& holder, ObjectGuid guid, std::vector<MWStateSection>& sections) const
{
    // MW-DEV 18.27b (PLAN-1827b 3.1): section 17, 4 bytes: u8 version, u8 flags, u8 hairStyle, u8 hairColor (the ids create section 2 writes).  With its
    // statement not ready there is no section, so op 1's guard refuses rather than let defaults be written over what is stored
    if (IsEnabled == false || IsMWModuleStatementReady(StateHeadStatement) == false)
        return;
    // The rig's guard case (B4): the section left out, only with MW.TestTools.Enable
    if (sMWSelfTest->IsTestToolsEnabled() == true && sConfigMgr->GetOption<bool>("ROWOW.Test.DropStateSection", false, false) == true)
    {
        LOG_INFO("module.ROWOW", "ROWOWMod character {} state answer: section {} left out (ROWOW.Test.DropStateSection)", guid.GetCounter(),
            uint32(ROWOW_STATE_SECTION_ID));
        return;
    }
    MWStateSection section;
    section.id = ROWOW_STATE_SECTION_ID;
    section.bytes.assign(4, 0);
    section.bytes[0] = ROWOW_STATE_SECTION_VERSION;
    uint32 rows = 0;
    if (PreparedQueryResult result = holder.GetModuleResult(MW_WORLD_MIDGARD, ROWOW_STATE_SECTION_ID))
    {
        rows = 1;
        Field* fields = result->Fetch();
        uint8 const hairStyle = fields[0].Get<uint8>();
        uint8 const hairColor = fields[1].Get<uint8>();
        // MW-DEV 18.27 old profiles (PLAN-1827-OLD C1): a head op 1 would refuse (CheckCreateSections V6; style 0 is no head yet) is answered as none stored,
        // so the page opens at its default head and the player can finish.  What is stored stays until they do.  Midgard's gender as op 0 answers it
        uint8 gender = GENDER_MALE;
        if (PreparedQueryResult info = holder.GetPreparedResult(MWCharacterServiceStateHolder::QUERY_INFO))
            gender = info->Fetch()[2].Get<uint8>();
        if (fields[2].IsNull() == false)
            gender = fields[2].Get<uint8>(); // (In the module's own row: a holder's result is one cursor, and the core walks QUERY_IDENTITY itself)
        if (HeadSpellIDsByKey.find(GetHeadKey(hairStyle, hairColor, gender == GENDER_MALE)) != HeadSpellIDsByKey.end())
        {
            section.bytes[1] = ROWOW_STATE_FLAG_ROW;
            section.bytes[2] = hairStyle;
            section.bytes[3] = hairColor;
        }
        else if (hairStyle != 0)
            LOG_INFO("module.ROWOW", "ROWOWMod character {} state answer: the stored head {}/{} is not in the table for a {} Midgard character; answered as none stored",
                guid.GetCounter(), uint32(hairStyle), uint32(hairColor), gender == GENDER_MALE ? "male" : "female");
    }
    sections.push_back(std::move(section));
    LOG_DEBUG("module.ROWOW", "ROWOWMod character {} state answer: section {} from {} character rows", guid.GetCounter(), uint32(ROWOW_STATE_SECTION_ID), rows);
}

bool ROWOWMod::CheckCharacterServiceSections(ObjectGuid guid, MWCreateBlock const& block, char const* serviceName, std::string& reason) const
{
    // MW-DEV 18.27b (PLAN-1827b 3.2): the reset's Midgard part as a creation's (V0-V8: off or not set up ignored, the head needed and in the table
    // in the Midgard gender, the class's line, slot 3).  Startup data only.  The Race change (type 2, 18.27 piece 2) the same way: its Midgard gender and
    // class are the stored ones (the core's check), so only the head is new, and the job remap finds no change
    return CheckCreateSections(block, fmt::format("character {} (a {})", guid.GetCounter(), serviceName), reason);
}

void ROWOWMod::AppendCharacterServiceRows(ObjectGuid guid, MWCreateBlock const& block, char const* serviceName, CharacterDatabaseTransaction trans) const
{
    // MW-DEV 18.27b (PLAN-1827b 3.2; Lane Core M1, N2): the head, with Midgard set up and offered (the keys CheckCreateSections ignores on).  A new
    // character row carries AppendCreateRows' columns (guid, zeny, hair_style, hair_color); an existing one gets the head only.  Every identity's
    // copy by one UPDATE on the character's identity set.  No memory: the character is offline; its next login reads the rows
    if (IsEnabled == false)
        return;
    MWCreateClass const* cls = block.GetClass(MW_WORLD_MIDGARD);
    std::vector<uint8> const* head = block.GetSection(MW_CREATE_SECTION_RAGNAROK);
    if (cls == nullptr || head == nullptr || head->size() < 2 || sMWClassMgr->IsClassOffered(MWClassId(MW_WORLD_MIDGARD, cls->classId)) == false)
        return;
    ObjectGuid::LowType const lowGuid = guid.GetCounter();
    uint32 const hairStyle = (*head)[0];
    uint32 const hairColor = (*head)[1];
    trans->Append("INSERT INTO `mod_rowow_identity_character` (`guid`, `zeny`, `hair_style`, `hair_color`) VALUES ({}, {}, {}, {}) "
        "ON DUPLICATE KEY UPDATE `hair_style` = VALUES(`hair_style`), `hair_color` = VALUES(`hair_color`)", lowGuid, StartZeny, hairStyle, hairColor);
    trans->Append("UPDATE `mod_rowow_identity` SET `hair_style` = {}, `hair_color` = {} WHERE {}", hairStyle, hairColor, GetCharacterIdentitySetSQL(lowGuid));
    LOG_INFO("module.ROWOW", "ROWOWMod character {} {}: the head {}/{} written to the character row and its identities", lowGuid, serviceName, hairStyle, hairColor);
}

void ROWOWMod::AppendCharacterServiceJobRemap(ObjectGuid guid, MWCreateBlock const& block, MWCharacterServiceStateHolder const& holder,
    CharacterDatabaseTransaction trans) const
{
    // MW-DEV 18.27b 32-K5 (research 32 D1511; the Integrator 2026-12-21: kept, inside 18.27b): a Full reset that changes Midgard's gender moves the
    // character's identities in a gendered job to the job of the new gender (Bard 19 / Dancer 20, Clown 4020 / Gypsy 4021, Baby Bard 4042 / Baby
    // Dancer 4043), as rAthena's sex change does.  The stored gender is the state read's world-1 identity row; no row, no change
    if (IsEnabled == false)
        return;
    MWCreateIdentity const* midgard = block.GetIdentity(MW_WORLD_MIDGARD);
    if (midgard == nullptr || (midgard->gender != GENDER_MALE && midgard->gender != GENDER_FEMALE))
        return;
    int32 storedGender = -1;
    if (PreparedQueryResult identities = holder.GetPreparedResult(MWCharacterServiceStateHolder::QUERY_IDENTITY))
    {
        do
        {
            Field* row = identities->Fetch();
            if (row[0].Get<uint8>() == MW_WORLD_MIDGARD)
                storedGender = row[1].Get<uint8>();
        } while (identities->NextRow());
    }
    if (storedGender < 0 || storedGender == midgard->gender)
        return;
    bool const toFemale = midgard->gender == GENDER_FEMALE;
    std::string const remap = toFemale == true ? "CASE `job` WHEN 19 THEN 20 WHEN 4020 THEN 4021 WHEN 4042 THEN 4043 ELSE `job` END" :
        "CASE `job` WHEN 20 THEN 19 WHEN 4021 THEN 4020 WHEN 4043 THEN 4042 ELSE `job` END";
    std::string const from = toFemale == true ? "19, 4020, 4042" : "20, 4021, 4043";
    trans->Append("UPDATE `mod_rowow_identity` SET `job` = {} WHERE `job` IN ({}) AND {}", remap, from, GetCharacterIdentitySetSQL(guid.GetCounter()));
    LOG_INFO("module.ROWOW", "ROWOWMod character {} Full reset: Midgard gender {} to {}: the gendered jobs ({}) remapped", guid.GetCounter(),
        storedGender == GENDER_MALE ? "m" : "f", toFemale == true ? "f" : "m", from);
}

void ROWOWMod::AppendCharacterServiceLook(ObjectGuid guid, MWCreateBlock const& block, MWCharacterServiceStateHolder const& holder,
    CharacterDatabaseTransaction trans) const
{
    // MW-DEV4 T1316 B2: a Full reset or Race change with Midgard set up and offered (AppendCharacterServiceRows' keys).  The job shown next: the one picked
    // to be shown, else the picked class's linked identity's, else that of the identity from before the links when it is on the class's line (the class
    // adopts it), else a new Novice.  A gendered job without a body in the new gender is the other gender's (AppendCharacterServiceJobRemap)
    if (IsEnabled == false || IsLookSnapshotReady == false)
        return;
    MWCreateClass const* cls = block.GetClass(MW_WORLD_MIDGARD);
    MWCreateIdentity const* midgard = block.GetIdentity(MW_WORLD_MIDGARD);
    std::vector<uint8> const* head = block.GetSection(MW_CREATE_SECTION_RAGNAROK);
    if (cls == nullptr || midgard == nullptr || head == nullptr || head->size() < 2 || sMWClassMgr->IsClassOffered(MWClassId(MW_WORLD_MIDGARD, cls->classId)) == false)
        return;
    bool const isMale = midgard->gender == GENDER_MALE;
    auto toShown = [this, isMale](uint16 jobID) -> int32
    {
        for (uint16 candidate : { jobID, uint16(jobID == 19 || jobID == 4020 || jobID == 4042 ? jobID + 1 : (jobID == 20 || jobID == 4021 || jobID == 4043 ? jobID - 1 : jobID)) })
            if (HasJobIllusion(GetJob(candidate), isMale) == true)
                return candidate;
        return -1;
    };
    int32 pickedJobID = -1;
    int32 classJobID = -1;
    if (PreparedQueryResult rows = holder.GetModuleResult(MW_WORLD_MIDGARD, ROWOW_STATE_LOOK_JOB_TAG))
    {
        do
        {
            Field* row = rows->Fetch();
            uint32 const classID = uint32(row[0].Get<uint64>());
            if (classID == 0)
                pickedJobID = toShown(uint16(row[1].Get<uint64>()));
            else if (classID == cls->classId)
                classJobID = toShown(uint16(row[1].Get<uint64>()));
        } while (rows->NextRow());
    }
    if (classJobID < 0)
    {
        if (PreparedQueryResult old = holder.GetModuleResult(MW_WORLD_MIDGARD, ROWOW_STATE_OLD_JOB_TAG))
        {
            Field* row = old->Fetch();
            ROWOWIdentityFacts facts;
            facts.IsMade = true;
            facts.JobID = row[0].Get<uint16>();
            facts.BaseLevel = row[1].Get<uint8>();
            facts.AdvJobID = row[2].IsNull() == true ? 0 : uint32(std::clamp<int64>(row[2].Get<int64>(), 0, int64(0xFFFFFFFF)));
            int32 step = -1;
            uint16 memoClassID = 0;
            bool isMemoContradicted = false;
            std::vector<uint16> const lines = GetIdentityClassLines(facts, step, memoClassID, isMemoContradicted);
            if (std::find(lines.begin(), lines.end(), cls->classId) != lines.end())
                classJobID = toShown(facts.JobID);
        }
    }
    int32 const jobID = pickedJobID >= 0 ? pickedJobID : classJobID;
    AppendOfflineLookSnapshot(guid.GetCounter(), jobID >= 0 ? uint16(jobID) : uint16(ROWOW_JOB_NOVICE), jobID < 0, midgard->gender, (*head)[0], (*head)[1], trans);
}

void ROWOWMod::AppendCreateRows(Player* newChar, CharacterDatabaseTransaction trans)
{
    // MW-DEV chunk 18.6 (18.6-PLAN 2.2): a creation that passed CheckCreateSections with world 1 set up, right after the new character's SaveToDB and
    // before the creation's commit (the world thread).  Three rows, appended to the creation's transaction, from the block (Player::Create's copy,
    // after the core's drop of a not-offered class) and the new GUID only: the head and the start zeny (mod_rowow_identity_character: the row makes the
    // zeny shared, so InitNewIdentity skips StartZeny and the column's default is 0), the class's link to a new identity ID and its placement row
    // (AppendCreationClassLink).  The held class record and the identity rows (flags 5) are the core's (InitClassSetAtCreate, _SaveClassSet,
    // _SaveIdentities); no mw_* row here.  No identity row, job history, item or memory state: the Novice is made at its first arrival in Midgard
    // (EnterROForm -> MakeNewIdentity), wearing this head in the Midgard gender.  The same keys as CheckCreateSections: nothing when the module is off,
    // or world 1 is not set up (its class dropped: section 2's raw bytes left alone)
    if (IsEnabled == false || newChar == nullptr)
        return;
    MWCreateBlock const& block = newChar->GetMWCreateBlock();
    MWCreateClass const* cls = block.GetClass(MW_WORLD_MIDGARD);
    MWCreateIdentity const* midgard = block.GetIdentity(MW_WORLD_MIDGARD);
    std::vector<uint8> const* head = block.GetSection(MW_CREATE_SECTION_RAGNAROK);
    if (cls == nullptr || midgard == nullptr || head == nullptr || head->size() < 2 || cls->slot != MW_CREATE_SLOT_HELD ||
        sMWClassMgr->IsClassOffered(MWClassId(MW_WORLD_MIDGARD, cls->classId)) == false)
        return;
    ObjectGuid::LowType const guid = newChar->GetGUID().GetCounter();
    // The core's held record (InitClassSetAtCreate: level 1, progressMarked, so the save above wrote it).  This catches a MISSING record only: after the
    // save the mark is cleared either way, so an unwritten one is the proof's to catch (18.6-CASES C1's hard gate).  A link with no record is the one
    // path to a doubled class (184-A5-CHECK N2): nothing is written, and the class stays the core's alone (a record with no link is safe)
    if (newChar->GetClassRecord(MW_WORLD_MIDGARD, cls->classId) == nullptr)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): no held Midgard record for class {} at creation: no Ragnarok rows written; the first arrival seats the first usable "
            "Midgard class by list order, which may be another class", newChar->GetName(), guid, cls->classId);
        return;
    }
    uint32 const hairStyle = (*head)[0];
    uint32 const hairColor = (*head)[1];
    // A plain INSERT: a row left by an earlier character on this GUID stops the creation (CHAR_CREATE_ERROR), never hidden
    trans->Append("INSERT INTO `mod_rowow_identity_character` (`guid`, `zeny`, `hair_style`, `hair_color`) VALUES ({}, {}, {}, {})", guid, StartZeny, hairStyle,
        hairColor);
    uint32 const linkedAt = uint32(GameTime::GetGameTime().count());
    ObjectGuid::LowType const identityID = AppendCreationClassLink(guid, cls->classId, linkedAt, trans);
    AppendOfflineLookSnapshot(guid, ROWOW_JOB_NOVICE, true, midgard->gender, uint8(hairStyle), uint8(hairColor), trans); // MW-DEV4 T1316 B2: its sprite in the character list from now on
    // Logged before the commit: "written with" the creation, which may still not commit (then nothing exists)
    LOG_INFO("module.ROWOW", "{} ({}): Ragnarok rows written with the creation: class {} {}, identity {} (head {}/{}, Midgard {}, zeny {}); made at its first arrival",
        newChar->GetName(), guid, cls->classId, sMWClassMgr->GetClassName(MWClassId(MW_WORLD_MIDGARD, cls->classId)), identityID, hairStyle, hairColor,
        midgard->gender == GENDER_MALE ? "male" : "female", StartZeny);
}

char const* ROWOWMod::GetIdentityChangeBlockedText(Player* player, ROWOWIdentity const& identity) const
{
    // Out of the RO world only (the Ragnarok page), with nothing under way that the identity's things or the character's bags are in
    if (identity.IsInForm == true || IsROMap(player->GetMapId()) == true)
        return "You can't change your Ragnarok Online character in the Ragnarok Online world.";
    return GetIdentityBusyBlockedText(player, identity);
}

char const* ROWOWMod::GetIdentityBusyBlockedText(Player* player, ROWOWIdentity const& identity) const
{
    // GetIdentityChangeBlockedText's tests after the place (MW-DEV chunk R3: split out for the Midgard entry's swap, GetMidgardEntryBlockedText)
    if (player->IsInCombat() == true)
        return "You can't change your Ragnarok Online character in combat.";
    if (player->IsAlive() == false)
        return "You can't change your Ragnarok Online character while dead.";
    if (player->IsBeingTeleported() == true || player->GetTradeData() != nullptr || player->GetLootGUID() || player->IsNonMeleeSpellCast(false) == true ||
        IsWorldTravelRequested(player) == true || identity.IsLeavingForReset == true)
        return "You can't change your Ragnarok Online character right now.";
    return GetIdentityNpcRunBlockedText(player, identity);
}

char const* ROWOWMod::GetIdentityNpcRunBlockedText(Player* player, ROWOWIdentity const& identity) const
{
    // MW-DEV stage 10 chunk 10.3: nor while an NPC run holds this identity: its own dialog's run (NpcRun), or a run with no player of its own sleeping with
    // this player attached (attachrid), whose context keeps pointers to the identity and its variables (SwapIdentityInUse erases the object: they would
    // dangle).  SleepingNpcRuns is the world update's, and every caller of this is on the world thread (the session update, a command, the arrival)
    if (identity.NpcRun != nullptr)
        return "You can't change your Ragnarok Online character while talking to someone.";
    for (std::unique_ptr<ROWOWScriptContext> const& sleepingRun : SleepingNpcRuns)
        if (sleepingRun != nullptr && (sleepingRun->AttachedPlayer == player || sleepingRun->Identity == &identity))
            return "You can't change your Ragnarok Online character right now.";
    return nullptr;
}

char const* ROWOWMod::GetMidgardEntryBlockedText(Player* player, ROWOWIdentity const& identity) const
{
    // MW-DEV chunk R3 (R3-PLAN C5; R3-DESIGN-CHECK S3, S4, S8): the one exception to "out of the Ragnarok world only": the Primary's identity coming into use
    // on a Ragnarok map, out of the form, so the form can start (the arrival, or the session update after it).  From the empty identity nothing is saved
    // and no item moves, so only an NPC run holding it refuses (S4: a character that arrives in combat or dies is not left without the form for it).  From
    // a made identity (a stale one, S8: its exit swap was still waiting; or an astral Secondary's) the swap saves it: every other guard stays.  (R3-REVIEW
    // N3: so such a character waits out of the form while its WoW body is in combat with Ragnarok monsters or dead; not stuck, it ends with the combat
    // or the death, and the session update swaps then)
    if (identity.IsInForm == true)
        return "You can't change your Ragnarok Online character in the Ragnarok Online world.";
    if (identity.IdentityID == 0)
        return GetIdentityNpcRunBlockedText(player, identity);
    return GetIdentityBusyBlockedText(player, identity);
}

ROWOWIdentity* ROWOWMod::SwapIdentityInUse(Player* player, ObjectGuid::LowType identityID, std::function<void(CharacterDatabaseTransaction, ROWOWIdentity&)> const& appendRows)
{
    // MW-DEV stage 10 chunk 10.3: the old save slot change's steps, for a Ragnarok class's identity (UseClassIdentity).  MW-DEV chunk W3b (research 19 3.6): no
    // bags are put away or set apart any more (a Ragnarok class's bags are its class inventory): an identity change touches no item.  MW-DEV chunk R3
    // (R3-PLAN P14): the save-slot picker is gone, so no slot is written or carried over.  R3 (R3-PLAN C3, research 15e D531): either side may be the empty
    // identity (ID 0).  From the empty one nothing is saved (nothing of it exists; every R3 caller's appendRows is empty), so this also runs on the world
    // thread at a Midgard arrival before the character is added to its map (ROWOW_IdentityScripts.cpp, C5 a).  To it, no row is read (LoadIdentityRows)
    ROWOWIdentity* identity = GetIdentity(player);
    // MW-DEV chunk W3b phase B (delta 1, PHASEB-PLAN 6): the identity put away has a start store waiting: its unworn items by mail first (the flag is the
    // identity in use's, and this object goes)
    if (identity->IsStartStorePending == true)
        MailStartStoreItems(player, *identity, "the identity in use changed first");

    // The summary of the identity put away, by its ID, in a save slot or not (MW-DEV chunk R2, R2-PLAN A13; before, only a save slot's line was kept):
    // upserted when made, erased when not.  What PickAdoptedClassIdentity reads from memory on the map thread (this save is queued; R1's fix batch).
    // (The empty identity has none: UpdateIdentitySummary skips 0)
    ObjectGuid::LowType guid = player->GetGUID().GetCounter();
    // MW-DEV chunk 31-B23 (B23-PLAN 5.6 step 0 and 1; design check S1, S5): the body's lent part lends nothing from here on, and what only it allowed comes
    // off the body put away (before its save below, so the row is saved without it).  The part stays on the body until the erase, so the save's hook
    // writes it in the same transaction (AppendLentIdentityRows), counted under its own ID too.  The swap's L2 load below reads the new body's part
    ObjectGuid::LowType lentPutAwayID = 0;
    // MW-DEV chunk 31-B23-F fix batch (B23F-REVIEW N-1): a kept lent report of the body put away (shed, then made the body by an arrival swap, then put
    // away by another with no settled session update between) takes the body's facts now, so ReportShedLentParts never writes older ones over a
    // record its own reports moved since
    if (identity->Exists == true && identity->IdentityID != 0)
        if (ROWOWClassLinks* links = GetClassLinksInMemory(player))
            for (auto& reportPair : links->LentReportsByClassID)
                if (reportPair.second.IdentityID == identity->IdentityID)
                {
                    reportPair.second.BaseLevel = identity->BaseLevel;
                    reportPair.second.BaseExp = identity->BaseExp;
                }
    if (identity->Lent != nullptr)
    {
        ShedLentPart(player, *identity, "the swap");
        UpdateLentSummary(player, *identity->Lent);
        lentPutAwayID = identity->Lent->Exists == true ? identity->Lent->IdentityID : 0;
    }
    UpdateIdentitySummary(player, *identity);

    // One transaction saves the character as it is now (this identity's rows and the bags') and the caller's rows.  It's queued (a save can't be
    // committed directly), so the next identity is read from its own rows after a flush (below), and gets the account's variables and the zeny from
    // this one.  MW-DEV chunk R3: none from the empty identity
    bool const isFromEmpty = identity->IdentityID == 0;
    if (isFromEmpty == false)
    {
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        player->SaveToDB(trans, false, false);
        if (appendRows)
            appendRows(trans, *identity);
        // MW-DEV chunk 35-R1b (35R1b-DESIGN-CHECK MUST-1; Lane Core Q4 b): the same queue and order as CommitTransaction (Enqueue either way; the flush
        // below is unaffected), but with an AfterComplete, so a read-only view of the identity put away (.ro skills <classKey>) waits for this commit
        // instead of relying on the queue's order.  Counted by the PUT AWAY identity's ID (identity->IdentityID now, before the object goes), never
        // by identityID (the one coming into use).  The callback holds the session (its owner: it never outlives it), the GUID and the shared view
        // state only, never the Player or the identity; a callback that comes after a logout only lowers that state's count.  No session (never on
        // the swap's paths, the world thread inside the session's update): the old commit, uncounted, and a view read of it does not wait.  The
        // AfterComplete is always set before the session's next callback pass (this thread is the session's).  MW-DEV chunk 31-B23 (B23-PLAN 4.3): the
        // lent part put away with the body is counted by its own ID as well (CountedCommit: one callback, each ID lowered once)
        CountedCommit(player, trans, { identity->IdentityID, lentPutAwayID }, "SwapIdentityInUse");
    }

    // The identity in this one's place, with what the identities share: the head (the identity's own rows keep only a copy), the job history, the job
    // sprite picked and the options
    bool isHairShared = identity->IsHairShared == true || (identity->Exists == true && identity->HairStyle != 0);
    uint8 hairStyle = identity->HairStyle;
    uint8 hairColor = identity->HairColor;
    ROWOWScriptVariables accountVariables = identity->AccountVariables;
    bool const isAccountDeleted = identity->IsAccountDeleted; // MW-DEV chunk RO-H1b fix batch (H1B-REVIEW Q1): kept with the account's variables
    uint32 zeny = identity->Zeny;
    bool isZenyShared = identity->IsZenyShared;
    // MW-DEV chunk R3 (R3-DESIGN-CHECK M1): the way back of this trip.  Into Midgard the departure (OnPlayerBeforeTeleport) wrote it to the identity in
    // use then, the empty one; the Primary's identity comes into use only at the arrival or the next session update (C5), so it takes it over here,
    // on a Ragnarok map only (a refused trip's leftover is never given to an identity coming into use elsewhere).  Its next save writes it.  MW-DEV
    // chunk R3's fix batch (R3-REVIEW S1 a): from any identity out of the form, made or not (was the empty one only, R3-BUILD L5).  A stale made
    // identity in use at the departure (its exit swap still waiting; an astral Secondary's) had the trip's return point written to it then, as the
    // empty one would: we are on a Ragnarok map, so the trip happened.  It is saved above with it, and the new identity takes it too
    ROWOWPosition const tripReturnPosition = identity->IsInForm == false && IsROMap(player->GetMapId()) == true ? identity->ReturnPosition : ROWOWPosition();
    uint32 mapKey = identity->MapKey;
    std::set<uint16> jobHistoryJobIDs = identity->JobHistoryJobIDs;
    int32 spriteJobID = identity->SpriteJobID;
    bool isPecoMountLookEnabled = identity->IsPecoMountLookEnabled;
    bool isAutolootEnabled = identity->IsAutolootEnabled;
    bool isWarcraftHPRegen = identity->IsWarcraftHPRegen;
    bool isFiveSecondRuleSPRegen = identity->IsFiveSecondRuleSPRegen;
    player->CustomData.Erase("ROWOWIdentity");
    identity = player->CustomData.GetDefault<ROWOWIdentity>("ROWOWIdentity");
    identity->IsLoaded = true;
    identity->CharacterGUID = guid;
    identity->IdentityID = identityID;
    identity->Zeny = zeny;
    identity->IsZenyShared = isZenyShared;
    player->MarkCurrenciesChanged(); // MW-DEV 77: the zeny carried into the identity in use
    identity->MapKey = mapKey;
    if (isHairShared == true)
    {
        identity->HairStyle = hairStyle;
        identity->HairColor = hairColor;
        identity->IsHairShared = true;
    }
    identity->JobHistoryJobIDs = jobHistoryJobIDs;
    identity->SpriteJobID = spriteJobID;
    identity->IsPecoMountLookEnabled = isPecoMountLookEnabled;
    identity->IsAutolootEnabled = isAutolootEnabled;
    identity->IsWarcraftHPRegen = isWarcraftHPRegen;
    identity->IsFiveSecondRuleSPRegen = isFiveSecondRuleSPRegen;
    // MW-DEV chunk R3 (R3-PLAN N13; R3-DESIGN-CHECK M2, S1): before a made identity's rows are read, everything queued for the character is written (the
    // save above when this identity was just put away, a shared head's UPDATE, a GM placement commit): one waited commit (FlushCharacterWrites, not a
    // drain of the whole queue).  A Midgard round trip puts the same identity away and reads it back within seconds
    if (identityID != 0)
        FlushCharacterWrites(guid);
    LoadIdentityRows(player, *identity); // (Its Ragnarok class, and the check of its record: LoadIdentityRows)
    identity->AccountVariables = accountVariables; // Its rows may not have the save above yet
    identity->IsAccountDeleted = isAccountDeleted;
    if (tripReturnPosition.IsSet == true && identityID != 0)
        identity->ReturnPosition = tripReturnPosition;
    // A character that never had a made identity in use: the zeny its first one starts with is the identities' from now.  MW-DEV chunk R3
    // (R3-DESIGN-CHECK S7, a lane decision): only after the new identity's rows are read, so one from before the shared zeny with no character row (a
    // converter import) keeps its own zeny (LoadIdentityRows' fallback, as a login with its class active read it before R3); StartZeny otherwise
    if (identity->IsZenyShared == false)
    {
        identity->Zeny = StartZeny;
        identity->IsZenyShared = true;
    }
    // MW-DEV chunk 31-B23 (B23-PLAN 5.1 L2, C4, C15): the new body's lent part, read after the flush above (a Primary change that keeps the lent Secondary
    // gets no core callback: the part is read again here).  Derived only; the caller's flow sends (UseClassIdentity's tail, the arrival's form entry)
    UpdateLentIdentity(player, *identity, "the swap", ROWOW_LENT_LOAD_SWAP);
    MarkROProgression(player); // MW-DEV chunk 35-R1b (M6): the rows' sources changed (the identity put away reads its summary now, the other its memory)
    MarkClassBook(player); // MW-DEV 68b (PLAN-68b S1): the put away (the identity in use changed)
    return identity;
}

void ROWOWMod::AppendPendingTripReturnPosition(Player* player, CharacterDatabaseTransaction trans)
{
    // MW-DEV chunk R3's fix batch (R3-REVIEW S1 b): the trip's return point is carried in memory at the swap (SwapIdentityInUse).  When the swap is
    // deferred (an NPC run held the empty identity, a stale made identity was in use, the core seated the Primary on the map thread) and the character
    // logs out before the session update runs it, the empty identity is never saved and a stale one's row is not the one the next login loads (the
    // active class's link).  So every save in that state (the logout's included: it runs before OnPlayerLogout) writes the trip's return point to the
    // waited-for identity's row too.  Only its return_* columns; nothing when that identity is not made yet (no row: the UPDATE changes nothing, and
    // the form makes it with no return point, the travel spell cast in Midgard then goes to the bind point); never keyed by 0 (linkID is not 0).  Memory only (the map
    // thread saves too).  The swap later flushes and reads that row back with the same value, and still carries it in memory as well
    ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (IsEnabled == false || identity == nullptr || identity->IsInForm == true || identity->ReturnPosition.IsSet == false || IsROMap(player->GetMapId()) == false ||
        IsLoginRefused(player) == true)
        return;
    ROWOWClassLinks const* links = GetClassLinksInMemory(player);
    MWActiveClass const& primary = player->GetPrimaryClass();
    if (links == nullptr || links->IsFormEntryPending == false || primary.IsSet() == false || primary.cls.world != MW_WORLD_MIDGARD)
        return;
    ObjectGuid::LowType const linkID = GetClassLinkInMemory(player, primary.cls.id);
    if (linkID == 0 || linkID == identity->IdentityID)
        return;
    ROWOWPosition const& returnPosition = identity->ReturnPosition;
    trans->Append("UPDATE `mod_rowow_identity` SET `return_map` = {}, `return_x` = {}, `return_y` = {}, `return_z` = {}, `return_o` = {} WHERE `guid` = {}",
        GetPositionMapValue(returnPosition), returnPosition.X, returnPosition.Y, returnPosition.Z, returnPosition.O, linkID);
}

// MW-DEV chunk 31-B23 (B23-PLAN Revision 1 sections 2-5 and 7; B23-REV1-DESIGN-CHECK S1, S3, N1, N2, N5): the lent part.  A Ragnarok Primary and a
// Ragnarok Secondary the core lends (Player::IsClassLent, 31-B22) are one Ragnarok character: the identity in use (the Primary's link) is the body, the
// Secondary's link is loaded beside it (ROWOWIdentity::Lent) and lends its job tree, its learned levels and its free skill points.  No link row
// changes; no row is made, moved or merged; nothing writes the lent identity's other columns.  Loads and drops run only here (UpdateLentIdentity), on
// the world thread: the arrival (L1), the body swap (L2) and the session update (L3); never in GetIdentity, EnterROForm or the core's callback
namespace
{
    // From memory only (IsLoginRefused may read the database at its first call): true when decided and not refused
    bool IsLentLoginAcceptedInMemory(Player const* player)
    {
        ROWOWLoginRefusal const* refusal = player != nullptr ? player->CustomData.Get<ROWOWLoginRefusal>("ROWOWLoginRefusal") : nullptr;
        return refusal != nullptr && refusal->IsChecked == true && refusal->IsRefused == false;
    }
}

ObjectGuid::LowType ROWOWMod::GetWantedLentID(Player* player, ROWOWIdentity const& body) const
{
    // B23-PLAN 2.2 (C1, C15): memory only (the links by CustomData.Get).  Made is not asked: a body not made yet is made by EnterROForm after the arrival's
    // load, and nothing would load the part then (its tree is tested at the body's base level, 1 for a new Novice).  Only the spend guards ask made
    if (IsEnabled == false || player == nullptr || body.IdentityID == 0 || player->IsClassLent(MW_CLASS_SLOT_SECONDARY) == false)
        return 0;
    MWClassId const lentClass = player->GetLentClass();
    MWActiveClass const& primary = player->GetPrimaryClass();
    if (lentClass.world != MW_WORLD_MIDGARD || primary.IsSet() == false || primary.cls.world != MW_WORLD_MIDGARD)
        return 0;
    ROWOWClassLinks const* links = GetClassLinksInMemory(player);
    if (links == nullptr)
        return 0;
    auto bodyIter = links->LinksByClassID.find(primary.cls.id);
    auto lentIter = links->LinksByClassID.find(lentClass.id);
    if (bodyIter == links->LinksByClassID.end() || bodyIter->second.IdentityID != body.IdentityID || lentIter == links->LinksByClassID.end())
        return 0;
    ObjectGuid::LowType const lentID = lentIter->second.IdentityID;
    return lentID != 0 && lentID != body.IdentityID ? lentID : 0;
}

bool ROWOWMod::LoadLentIdentity(Player* player, ROWOWIdentity& body, ObjectGuid::LowType lentID)
{
    // B23-PLAN 3 (N3): the world thread, after the caller's flush.  Never id 0, never the body's, never for a refused login.  Its own row's job, levels,
    // exp and points; its skill rows; its own variables that the tree reads (35-R1b's set: never its account's, never LIKE).  Nothing else: no stats, HP,
    // SP, zeny, positions, look, options, gear, statuses, cart, memo, tether, quests, pet, followers, family or markers.  No row: not made, lends nothing
    // (no row is ever made for a lent part: 3.1).  MW-DEV4 round 32 (SECMAKE): a Secondary's NEW identity is made at its link instead
    // (MakeSecondaryLinkedIdentity: at the link, before this load; or by UpdateLentIdentity after a load here found it not made); this load makes nothing.
    // MW-DEV chunk 31-B23 fix batch (B23-REVIEW-SERVER S1): every read is anchored, so a null result is a failed read and never "nothing there": the
    // row through a one-row LEFT JOIN (a null guid is "not made"), the skills and the variables through 35-R1b's LEFT JOIN from the identity's row
    // (IssueSkillViewRead, its S-4).  A failed read attaches nothing (a made part with a half-read tree would have its skills wiped by its next
    // spend's DELETE + INSERT): an ERROR line, and the load stays pending with LentRetryTick stamped, so L3 tries again
    if (lentID == 0 || lentID == body.IdentityID || IsLentLoginAcceptedInMemory(player) == false)
        return false;
    auto failRead = [this, player, lentID](char const* what) -> bool
    {
        LOG_ERROR("module.ROWOW", "{} ({}): the read of lent identity {}'s {} failed: nothing attached, tried again from the session update", player->GetName(),
            player->GetGUID().GetCounter(), lentID, what);
        if (ROWOWClassLinks* links = GetClassLinksInMemory(player))
        {
            links->IsLentSelectPending = true;
            links->LentRetryTick = std::max<uint64>(GetTick(), 1);
        }
        return false;
    };
    std::unique_ptr<ROWOWIdentity> lent = std::make_unique<ROWOWIdentity>();
    lent->IsLoaded = true;
    lent->IsLent = true;
    lent->CharacterGUID = player->GetGUID().GetCounter(); // PCIsTaekwonRanker reads the character's (fame's lists name the character)
    lent->IdentityID = lentID;
    if (ROWOWClassLinks const* links = GetClassLinksInMemory(player))
        for (auto const& linkPair : links->LinksByClassID)
            if (linkPair.second.IdentityID == lentID)
                lent->ClassID = linkPair.first;
    QueryResult result = CharacterDatabase.Query("SELECT i.`guid`, i.`job`, i.`base_level`, i.`base_exp`, i.`job_level`, i.`job_exp`, i.`status_points`, i.`skill_points` "
        "FROM (SELECT 1 AS `one`) AS a LEFT JOIN `mod_rowow_identity` i ON i.`guid` = {}", lentID);
    if (result == nullptr)
        return failRead("row");
    if (Field* fields = result->Fetch(); fields[0].IsNull() == false)
    {
        lent->Exists = true;
        lent->JobID = fields[1].Get<uint16>();
        lent->BaseLevel = fields[2].Get<uint8>();
        lent->BaseExp = fields[3].Get<uint32>();
        lent->JobLevel = fields[4].Get<uint8>();
        lent->JobExp = fields[5].Get<uint32>();
        lent->StatusPoints = fields[6].Get<uint16>();
        lent->SkillPoints = fields[7].Get<uint16>();
        QueryResult skillResult = CharacterDatabase.Query("SELECT i.`guid`, s.`skill_id`, s.`level` FROM `mod_rowow_identity` i LEFT JOIN `mod_rowow_identity_skill` s "
            "ON s.`guid` = i.`guid` AND s.`level` > 0 WHERE i.`guid` = {}", lentID);
        if (skillResult == nullptr)
            return failRead("skills");
        do
        {
            Field* skillFields = skillResult->Fetch();
            if (skillFields[1].IsNull() == false)
                lent->SkillLevelsByID[skillFields[1].Get<uint16>()] = skillFields[2].Get<uint16>();
        } while (skillResult->NextRow());
        QueryResult variableResult = CharacterDatabase.Query("SELECT i.`guid`, v.`name`, v.`value` FROM `mod_rowow_identity` i LEFT JOIN `mod_rowow_identity_variable` v "
            "ON v.`guid` = i.`guid` AND v.`index` = 0 AND (LOWER(v.`name`) IN ('jobchange_level', 'clone_skill', 'clone_skill_lv') OR LOWER(LEFT(v.`name`, 14)) = "
            "'granted_skill_') WHERE i.`guid` = {}", lentID);
        if (variableResult == nullptr)
            return failRead("variables");
        do
        {
            Field* variableFields = variableResult->Fetch();
            if (variableFields[1].IsNull() == true)
                continue;
            std::string const name = ToLower(variableFields[1].Get<std::string>());
            if (IsSkillTreeVariableName(name) == true)
                lent->Variables.Set(name, 0, ROWOWScriptValue::FromNumber(variableFields[2].Get<int64>()));
        } while (variableResult->NextRow());
    }
    lent->AreRowsLoaded = true;
    PCCalcSkillTree(*lent, body.BaseLevel); // Q3: at the body's base level
    // MW-DEV chunk 31-B23-F (TODO T547; B23-PROOF F-6): a made part's class record is compared with it (the body's IsCheckPending, for the lent part) by
    // the session update, never here: the arrival (L1) and its swap run with the character in no map, and a class switch may be pending
    if (lent->Exists == true)
        if (ROWOWClassLinks* links = GetClassLinksInMemory(player))
            links->IsLentCheckPending = true;
    body.Lent = std::move(lent);
    return true;
}

void ROWOWMod::AppendLentRows(Player* player, ROWOWIdentity const& body, ROWOWIdentity& lent, CharacterDatabaseTransaction trans) const
{
    // B23-PLAN 4.1 and 12b: memory only, any thread.  Skipped for a part not made, id 0 or the body's, and a refused login (from memory).  A detached part
    // is written too (N4).  The flags are cleared here (N8: a failed transaction loses the change whole, as the body's)
    if (lent.Exists == false || lent.IdentityID == 0 || lent.IdentityID == body.IdentityID || IsLentLoginAcceptedInMemory(player) == false)
        return;
    ObjectGuid::LowType const guid = lent.IdentityID;
    if (lent.IsLentJobChanged == true)
    {
        trans->Append("UPDATE `mod_rowow_identity` SET `job_level` = {}, `job_exp` = {}, `skill_points` = {} WHERE `guid` = {}", lent.JobLevel, lent.JobExp, lent.SkillPoints,
            guid);
        lent.IsLentJobChanged = false;
    }
    if (lent.IsLentBaseChanged == true)
    {
        trans->Append("UPDATE `mod_rowow_identity` SET `base_level` = {}, `base_exp` = {}, `status_points` = {} WHERE `guid` = {}", lent.BaseLevel, lent.BaseExp,
            lent.StatusPoints, guid);
        lent.IsLentBaseChanged = false;
    }
    if (lent.AreSkillsChanged == true)
    {
        // INSERT ... SELECT from its identity row: nothing when that row is gone (no orphan skill rows)
        trans->Append("DELETE FROM `mod_rowow_identity_skill` WHERE `guid` = {}", guid);
        for (auto const& levelBySkillID : lent.SkillLevelsByID)
            trans->Append("INSERT INTO `mod_rowow_identity_skill` (`guid`, `skill_id`, `level`) SELECT `guid`, {}, {} FROM `mod_rowow_identity` WHERE `guid` = {}",
                levelBySkillID.first, levelBySkillID.second, guid);
        lent.AreSkillsChanged = false;
    }
}

void ROWOWMod::AppendLentIdentityRows(Player* player, CharacterDatabaseTransaction trans) const
{
    // B23-PLAN 4.2: the character's save hook (OnPlayerSaveCharacterValues), after SaveIdentity: every save writes the lent part in the body's transaction
    // (autosave, logout, .save, a class switch's, the swap's, the reset's)
    if (IsEnabled == false || player == nullptr)
        return;
    ROWOWIdentity* body = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (body != nullptr && body->Lent != nullptr)
        AppendLentRows(player, *body, *body->Lent, trans);
}

void ROWOWMod::UpdateLentSummary(Player* player, ROWOWIdentity const& lent) const
{
    // B23-PLAN 7: memory only, the player's own thread.  Only an existing entry (a part not made has none); its job, memo and positions are left alone
    ROWOWIdentitySummaries* summaries = player != nullptr ? player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries") : nullptr;
    if (summaries == nullptr || lent.Exists == false)
        return;
    auto summaryIter = summaries->ByID.find(lent.IdentityID);
    if (summaryIter == summaries->ByID.end())
        return;
    ROWOWIdentitySummary& summary = summaryIter->second;
    summary.Facts.BaseLevel = lent.BaseLevel;
    summary.Facts.BaseExp = lent.BaseExp;
    summary.Facts.JobLevel = lent.JobLevel;
    summary.JobExp = lent.JobExp;
    summary.SkillPoints = lent.SkillPoints;
    // Fix batch (B23-REVIEW-SERVER N5): the part's tree is built at the body's base level (Q3), not its own; Riding has no base-level need, so this
    // equals the identity's own summary.  A future base-level-gated summary fact must rebuild the tree at lent.BaseLevel first
    summary.HasRiding = PCCheckOwnSkill(lent, ROWOW_SKILL_KN_RIDING) > 0;
    MarkROProgression(player);
}

void ROWOWMod::CountedCommit(Player* player, CharacterDatabaseTransaction trans, std::vector<ObjectGuid::LowType> const& countedIDs, char const* why)
{
    // 35-R1b's put away count (Lane Core Q4 b), for every identity whose rows this transaction writes: a read-only view of one of them (.ro skills
    // <classKey>, step 3) waits for this commit's AfterComplete, never the queue's order.  The callback holds the session, the GUID and the shared view
    // state only.  No session, or nothing to count: the plain commit (same queue, same order).  The world thread (the state may be made here)
    std::vector<ObjectGuid::LowType> ids;
    for (ObjectGuid::LowType id : countedIDs)
        if (id != 0 && std::find(ids.begin(), ids.end(), id) == ids.end())
            ids.push_back(id);
    WorldSession* session = player != nullptr ? player->GetSession() : nullptr;
    if (session == nullptr || ids.empty() == true)
    {
        CharacterDatabase.CommitTransaction(trans);
        return;
    }
    std::shared_ptr<ROWOWSkillViewShared> viewShared = GetROSkillViewShared(player);
    for (ObjectGuid::LowType id : ids)
        ++viewShared->PendingPutAwayCommits[id];
    ObjectGuid const playerGUID = player->GetGUID();
    std::string const whyText = why != nullptr ? why : "SwapIdentityInUse";
    session->AddTransactionCallback(CharacterDatabase.AsyncCommitTransaction(trans)).AfterComplete([session, playerGUID, viewShared, ids, whyText](bool isCommitted)
    {
        for (ObjectGuid::LowType id : ids)
            ROWOW->NoteROPutAwayCommitDone(session, playerGUID, viewShared, id, isCommitted, whyText.c_str());
    });
}

void ROWOWMod::ShedLentPart(Player* player, ROWOWIdentity& body, char const* why, bool isCompanionCheck)
{
    // B23-PLAN 5.6 step 0 and 5.2 step 4 (design check S1: one routine for both drops): the part lends nothing from here on (detached, its derived
    // levels cleared).  The part itself stays on the body until the caller's save has written it (the swap's save; the drop saved before this).
    // MW-DEV chunk 31-B23 fix batch (B23-REVIEW-SERVER S4): isCompanionCheck false when another part is loaded next (UpdateLentIdentity's replace): the
    // Peco, falcon and cart check then waits for the merged set with the new part, so a cart the new part also allows is not taken off for nothing
    if (body.Lent == nullptr)
        return;
    // MW-DEV chunk 31-B23-F (TODO T547; B23-PROOF F-6): a made part's facts are kept for its class record before the part goes (both drops: here for
    // UpdateLentIdentity and the swap).  A report deferred by a class switch that also ended the lend is so never lost.  Never reported here: the
    // swap may run at an arrival (no map) and a switch may be pending; the session update reports it (ReportShedLentParts), and a later shed of the
    // same class replaces the entry (newer facts).  Memory only
    if (body.Lent->Exists == true && body.Lent->ClassID != 0 && body.Lent->IdentityID != 0)
        if (ROWOWClassLinks* links = GetClassLinksInMemory(player))
        {
            // MW-DEV4 F1 follow-up: a deferred report's opt-out (a drop of its level) goes into the kept entry, ORed with an older entry of the same identity
            ROWOWLentReport report{ body.Lent->IdentityID, body.Lent->BaseLevel, body.Lent->BaseExp };
            auto oldIter = links->LentReportsByClassID.find(body.Lent->ClassID);
            bool const wasDrop = oldIter != links->LentReportsByClassID.end() && oldIter->second.IdentityID == report.IdentityID && oldIter->second.IsLevelDropAllowed == true;
            report.IsLevelDropAllowed = links->ReportLevelDropIdentityIDs.erase(report.IdentityID) != 0 || wasDrop == true;
            links->LentReportsByClassID[body.Lent->ClassID] = report;
        }
    body.Lent->IsLentDetached = true;
    body.LentSkillLevelsByID.clear();
    LOG_INFO("module.ROWOW", "{} ({}): the lent identity {} lends nothing from now on, for {}", player->GetName(), player->GetGUID().GetCounter(), body.Lent->IdentityID,
        why != nullptr ? why : "?");
    // The M1 shed (B23-PLAN 6.6; design check S1): tested with the merged reads, which have no lent part now
    if (isCompanionCheck == true)
        CheckLentOnlyCompanions(player, body);
}

void ROWOWMod::CheckLentOnlyCompanions(Player* player, ROWOWIdentity& body)
{
    // PCJobChange's tail block, for what a lent tree allowed.  In the form: the live setters (their sends are the form's).  Out of it (design check S1):
    // the setters would not do it (PCSetCart reads the live status, which is off out of the form) or would send (PCSetFalcon's chat line, inside a
    // swap), so the saved state is edited: the Option bits, and SC_PUSH_CART in SavedStatusChanges (RestoreStatusChanges would put it back).  The
    // homunculus is never lent (O-222): only its body's own Call Homunculus keeps it out
    if (body.IsInForm == true)
    {
        if (PCCheckSkill(body, ROWOW_SKILL_KN_RIDING) == 0)
            PCSetRiding(player, false);
        if (PCCheckSkill(body, ROWOW_SKILL_HT_FALCON) == 0)
            PCSetFalcon(player, false);
        if (PCIsCartOn(player) == true && PCCheckSkill(body, ROWOW_SKILL_MC_PUSHCART) == 0)
            PCSetCart(player, 0);
        if (HomIsActive(GetHomunculus(player)) == true && PCCheckOwnSkill(body, ROWOW_SKILL_AM_CALLHOMUN) == 0)
            HomVaporize(player, ROWOW_HOM_ST_ACTIVE);
        return;
    }
    if (PCCheckSkill(body, ROWOW_SKILL_KN_RIDING) == 0)
        body.Option &= ~uint32(ROWOW_OPTION_RIDING);
    if (PCCheckSkill(body, ROWOW_SKILL_HT_FALCON) == 0)
        body.Option &= ~uint32(ROWOW_OPTION_FALCON);
    if (PCCheckSkill(body, ROWOW_SKILL_MC_PUSHCART) == 0)
    {
        size_t const savedCount = body.SavedStatusChanges.size();
        body.SavedStatusChanges.erase(std::remove_if(body.SavedStatusChanges.begin(), body.SavedStatusChanges.end(),
            [](ROWOWSavedStatusChange const& saved) { return saved.Type == ROWOW_SC_PUSH_CART; }), body.SavedStatusChanges.end());
        if (body.SavedStatusChanges.size() != savedCount)
            body.AreStatusChangesChanged = true;
    }
}

bool ROWOWMod::IsLentOnlyHomunculusSkillRefused(Player* player, uint16 skillID) const
{
    // O-222 (B23-PLAN 6.6): Call Homunculus, Homunculus Resurrection and Vaporize only from the body's own tree.  QI5's line, verbatim
    if (skillID != ROWOW_SKILL_AM_CALLHOMUN && skillID != ROWOW_SKILL_AM_RESURRECTHOMUN && skillID != ROWOW_SKILL_AM_REST)
        return false;
    ROWOWIdentity const* body = player != nullptr ? player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") : nullptr;
    if (body == nullptr || PCCheckOwnSkill(*body, skillID) != 0 || GetLentSkillLevel(*body, skillID) == 0)
        return false;
    ChatHandler(player->GetSession()).PSendSysMessage("That skill is lent; the homunculus belongs to {} only.",
        sMWClassMgr->GetClassName(MWClassId(MW_WORLD_MIDGARD, body->Lent->ClassID)));
    return true;
}

void ROWOWMod::UpdateLentIdentity(Player* player, ROWOWIdentity& body, char const* why, uint8 loadPoint)
{
    // B23-PLAN 5.2 with the design check's S2, S3, N1: the one place a lent part is loaded or dropped.  The world thread with the maps idle (the arrival,
    // the swap, the session update), so no map-thread reader of LentSkillLevelsByID runs meanwhile
    if (IsEnabled == false || player == nullptr || body.IsLoaded == false || body.AreRowsLoaded == false || IsLentLoginAcceptedInMemory(player) == false)
        return;
    ROWOWClassLinks* links = GetClassLinksInMemory(player);
    // Step 1
    ObjectGuid::LowType const wantedID = GetWantedLentID(player, body);
    ObjectGuid::LowType const currentID = body.Lent != nullptr ? body.Lent->IdentityID : 0;
    // Step 2: nothing to do (the same part, attached; or none wanted and none there)
    if ((wantedID != 0 && wantedID == currentID && body.Lent->IsLentDetached == false) || (wantedID == 0 && body.Lent == nullptr))
    {
        bool const wasPending = links != nullptr && links->IsLentSelectPending == true;
        if (links != nullptr)
            links->IsLentSelectPending = false;
        // The form-entry check waits while a load is pending (CompleteROFormChange): it runs here when that wait ends with nothing to load or drop
        if (wasPending == true && loadPoint == ROWOW_LENT_LOAD_SESSION && body.IsInForm == true)
            CheckLentOnlyCompanions(player, body);
        return;
    }
    // Step 3 (S6 a): not while casting or being teleported, in the world (the arrival and the swap run with the player in no map)
    if (player->IsInWorld() == true && (player->IsNonMeleeSpellCast(false) == true || player->IsBeingTeleported() == true))
    {
        if (links != nullptr)
        {
            links->IsLentSelectPending = true;
            links->LentRetryTick = std::max<uint64>(GetTick(), 1);
        }
        return;
    }
    // Step 4: the old part.  Its own save when dirty (counted, design check N2/N5), its summary, then it lends nothing (the shed) and goes
    bool isCompanionCheckDue = false;
    if (body.Lent != nullptr)
    {
        ROWOWIdentity& oldLent = *body.Lent;
        if (oldLent.IsLentJobChanged == true || oldLent.IsLentBaseChanged == true || oldLent.AreSkillsChanged == true)
        {
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            AppendLentRows(player, body, oldLent, trans);
            CountedCommit(player, trans, { oldLent.IdentityID }, "UpdateLentIdentity");
        }
        UpdateLentSummary(player, oldLent);
        // Fix batch S4: a pure drop sheds and checks at once; a replace checks after step 5's load (below), with the new part's levels merged
        ShedLentPart(player, body, why, wantedID == 0);
        isCompanionCheckDue = wantedID != 0;
        body.Lent.reset();
    }
    // N1: done now, not one update later.  Cleared before the load: a failed read sets it again, with LentRetryTick (fix batch S1)
    if (links != nullptr)
        links->IsLentSelectPending = false;
    // Step 5: the new part, after everything queued for the character is written (the swap flushed already)
    if (wantedID != 0)
    {
        if (loadPoint != ROWOW_LENT_LOAD_SWAP)
            FlushCharacterWrites(player->GetGUID().GetCounter());
        // MW-DEV4 round 32 (SECMAKE): a part loaded not made (a Secondary seated at login, linked before round 32, or by the login's repair) is made now;
        // the next session update reloads it made (MakeSecondaryLinkedIdentity detaches it and asks the load again)
        if (LoadLentIdentity(player, body, wantedID) == true && body.Lent != nullptr && body.Lent->IdentityID == wantedID && body.Lent->Exists == false)
            MakeSecondaryLinkedIdentity(player, body, body.Lent->ClassID, wantedID, why != nullptr ? why : "the lent load", true);
    }
    MarkROProgression(player);
    // Step 7: one line
    ROWOWIdentity const* lent = body.Lent.get();
    MWClassId const lentClass = player->GetLentClass();
    if (lent != nullptr)
        LOG_INFO("module.ROWOW", "{} ({}): the lent identity is {} ({}) for its Secondary {} {}, in place of {}, for {}", player->GetName(), player->GetGUID().GetCounter(),
            lent->IdentityID, lent->Exists == true ? "made" : "not made", lentClass.id, sMWClassMgr->GetClassName(MWClassId(MW_WORLD_MIDGARD, lentClass.id)),
            currentID == 0 ? std::string("none") : std::to_string(currentID), why != nullptr ? why : "?");
    else
        LOG_INFO("module.ROWOW", "{} ({}): the lent identity is none, in place of {}, for {}", player->GetName(), player->GetGUID().GetCounter(),
            currentID == 0 ? std::string("none") : std::to_string(currentID), why != nullptr ? why : "?");
    // Step 6: the arrival and the swap only derive (the caller's flow sends); the session update refreshes and sends
    RefreshLentSkills(body);
    player->MarkSpellOwnersChanged(); // MW-DEV 75e: the lent skills not usable here, out of the form
    // Fix batch S4: the replace's deferred check, on the merged set with the new part (or none, when its read failed).  In the form at the session
    // update the check below runs it; anywhere else here (the arrival, the swap, out of the form) it edits the saved state now
    if (isCompanionCheckDue == true && (loadPoint != ROWOW_LENT_LOAD_SESSION || body.IsInForm == false))
        CheckLentOnlyCompanions(player, body);
    if (loadPoint != ROWOW_LENT_LOAD_SESSION)
        return;
    RefreshROForm(player);
    SendLentTreesToClient(player, body, true); // B23-PLAN 8.1 (design check MUST-1): the lent tree, or the empty one at a drop, and ROWOWTREES
    if (body.IsInForm == true)
    {
        CheckLentOnlyCompanions(player, body); // (The form-entry check skipped while this load was pending: CompleteROFormChange)
        SendIdentityActionButtons(player, body); // The bar-order rule after a late load (C5)
        body.IsSkillSPCostsSent = false;
    }
}

void ROWOWMod::AddLentInfoLines(Player* player, std::vector<std::string>& lines, bool isFull) const
{
    // B23-PLAN 11: .mwclass info's line (no word of the regressions' filter: "slot", "dormant", "level", "roles"), and .ro lent info's (isFull)
    ROWOWIdentity const* body = player != nullptr ? player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") : nullptr;
    ROWOWIdentity const* lent = body != nullptr ? body->Lent.get() : nullptr;
    if (lent == nullptr)
        lines.push_back("Ragnarok identity lent: none");
    else
    {
        ROWOWJob const* job = GetJob(lent->JobID);
        std::string const className = sMWClassMgr->GetClassName(MWClassId(MW_WORLD_MIDGARD, lent->ClassID));
        if (lent->Exists == false)
            lines.push_back(Acore::StringFormat("Ragnarok identity lent: {}, not made: lends nothing; for class {} {}", lent->IdentityID, lent->ClassID, className));
        else
            lines.push_back(Acore::StringFormat("Ragnarok identity lent: {}, made, job {} {}, job lv {}, base lv {}, skill points {}, {} skills; for class {} {}", lent->IdentityID,
                lent->JobID, job != nullptr ? GetJobDisplayName(lent->JobID) : "?", lent->JobLevel, lent->BaseLevel, lent->SkillPoints, lent->SkillLevelsByID.size(), lent->ClassID, className));
    }
    if (isFull == false)
        return;
    if (lent != nullptr)
    {
        std::string skillsText;
        for (auto const& levelBySkillID : lent->SkillLevelsByID)
            skillsText += Acore::StringFormat("{}{}:{}", skillsText.empty() == true ? "" : ",", levelBySkillID.first, levelBySkillID.second);
        lines.push_back(Acore::StringFormat("Ragnarok lent skills: {}", skillsText.empty() == true ? std::string("none") : skillsText));
        std::string mergedText;
        for (auto const& levelBySkillID : body->LentSkillLevelsByID)
            if (body->SkillLevelsByID.count(levelBySkillID.first) != 0)
                mergedText += Acore::StringFormat("{}{}:{}", mergedText.empty() == true ? "" : ",", levelBySkillID.first, PCCheckSkill(*body, levelBySkillID.first));
        lines.push_back(Acore::StringFormat("Ragnarok merged (in both trees): {}", mergedText.empty() == true ? std::string("none") : mergedText));
        if (lent->IsLentDetached == true)
            lines.push_back("Ragnarok lent part: detached");
    }
    ROWOWClassLinks const* links = player->CustomData.Get<ROWOWClassLinks>("ROWOWClassLinks");
    if (links != nullptr && links->IsLentSelectPending == true)
        lines.push_back("Ragnarok lent part: pending");
}

void ROWOWMod::StartWorldTravel(Player* player)
{
    // The Ragnarok page's Enter button (.ro enter): the world travel spell's cast, as the spell book's was
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false || IsROMap(player->GetMapId()) == true)
        return;
    if (HasRagnarokContent(player) == false)
    {
        SendRagnarokContentMissingMessage(player); // Optional content (ROWOW_Content.cpp): no way in without it
        return;
    }
    // (R4: with no identity yet the arrival makes one, as it does for a cast from the book: EnterROForm, D579)
    identity->WorldTravelRequestTick = GetTick();
    player->CastSpell(player, ROWOW_SPELL_WORLD_TRAVEL, false);
}

bool ROWOWMod::IsWorldTravelRequested(Player* player) const
{
    // The Enter button's request, or (R4: the spell is cast from anywhere) a travel cast under way: a class or identity change waits for it.  The far
    // teleport after the cast is the callers' IsBeingTeleported
    ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (identity != nullptr && identity->WorldTravelRequestTick != 0 && GetTick() - identity->WorldTravelRequestTick < ROWOW_WORLD_TRAVEL_REQUEST_TIME_IN_MS)
        return true;
    return player->FindCurrentSpellBySpellId(ROWOW_SPELL_WORLD_TRAVEL) != nullptr;
}

void ROWOWMod::SendWorldTravelSpellsToClient(Player* player, bool isTravelSpellNew, bool isWorldReturnGone) const
{
    // MW-DEV4 (Lane UI's first real-flow create, Rigrolap): a new character is given the travel spell at its first login after the initial spell
    // list went out, so its book lacked it until a relog.  Then the client is told it quietly, as Order is
    if (isTravelSpellNew == true && player->HasSpell(ROWOW_SPELL_WORLD_TRAVEL) == true)
        SendQuietSpellChange(player, ROWOW_SPELL_WORLD_TRAVEL, true);
    // T1317: World Return was taken from the character at this login, after the initial spell list named it
    if (isWorldReturnGone == true)
        SendQuietSpellChange(player, ROWOW_SPELL_WORLD_RETURN, false);
    // Order is in the RO world's spell book only.  Nothing is sent for the travel spell (the client knows it from the spells it was sent, and leaves it
    // out of the book of its own world: T1317).  After the spells the client was sent on arriving (it was sent all it knows), so quietly
    if (player->HasSpell(ROWOW_SPELL_FOLLOWER_ORDER) == true)
        SendQuietSpellChange(player, ROWOW_SPELL_FOLLOWER_ORDER, IsInROForm(player));
}

void ROWOWMod::RestoreWoWShapeshift(Player* player, ROWOWIdentity& identity)
{
    // Leaving the form: the stance or form the character came in with, which the arrival took off with its buffs.  When that isn't known (it
    // logged in in the form), a Warrior goes back to Battle Stance, and the others to none.  Cast as the passive auras are, at no cost
    uint32 spellID = identity.WoWShapeshiftSpellID;
    identity.WoWShapeshiftSpellID = 0;
    if (spellID == 0 && player->getClass() == CLASS_WARRIOR)
        spellID = ROWOW_SPELL_WARRIOR_BATTLE_STANCE;
    if (spellID == 0 || player->IsAlive() == false || player->HasSpell(spellID) == false || player->GetShapeshiftForm() != FORM_NONE)
        return;
    player->CastSpell(player, spellID, true);
}

void ROWOWMod::RefreshROFormValues(Player* player, ROWOWIdentity& identity)
{
    // The level, the experience bar showing the base level's experience, the status, the HP and SP maximums from it (see the max
    // health and power hooks), and the time between attacks (adelay, from the ASPD)
    player->SetLevel(uint8(std::min<uint32>(identity.BaseLevel, 255)), true);
    player->SetUInt32Value(PLAYER_XP, identity.BaseExp);
    player->SetUInt32Value(PLAYER_NEXT_LEVEL_XP, uint32(std::min<uint64>(PCNextBaseExp(identity), std::numeric_limits<uint32>::max())));
    CalculateIdentityStatus(player, identity);
    PCRefreshItemSkills(player, identity);
    player->UpdateMaxHealth();
    player->UpdateMaxPower(POWER_RO_SP);
    RefreshFormRegenForMaxSP(player, identity); // MW-DEV4 30-M5: the regen amounts from the unit's (Meta 35/36) SP maximum
    player->UpdateManaRegen(); // None of Warcraft's (the client's own guess of it included)
    player->SetAttackTime(BASE_ATTACK, uint32(identity.Status.AttackDelay));
}

void ROWOWMod::RefreshROForm(Player* player)
{
    ROWOWIdentity* identity = GetIdentity(player);
    // MW-DEV chunk 35-R1b (M3): before the out-of-form return.  Every changer of skills, skill points, the job and the levels refreshes here (PCSkillUp,
    // PCJobChange, the resets, the level-ups, .ro skillpoints, .ro level, .mwclass level)
    MarkROProgression(player);
    player->MarkSpellOwnersChanged(); // MW-DEV 75e: the same changers change what 0x560 lists as not usable here, out of the form too
    if (identity->IsInForm == false)
    {
        // MW-DEV chunk R7a fix batch (R7a-REVIEW N1): the tree first (a job change or a level drop changes it; the passives' stats and field 9 read it).
        // pc_calc_skilltree is memory only and derived (the clone skill is read again from its variable); unlike RefreshIdentitySkills it grants no
        // spell.  The gear is NOT checked out of the form (PCCheckItem is the form's): declared under D2
        if (CanSendROStatusOutOfForm(player, *identity) == true)
        {
            RefreshLentSkills(*identity); // MW-DEV chunk 31-B23 (B23-PLAN 6.1, C9): the out-of-form status has the lent passives too
            PCCalcSkillTree(*identity);
        }
        SendROStatusToClient(player); // MW-DEV chunk R7a (R7a-PLAN A1): the out-of-form status with the change (memory only; nothing when not sendable)
        return;
    }
    PCCheckItem(player, *identity);
    RefreshIdentitySkills(player, *identity);
    RefreshROFormValues(player, *identity);
    if (player->IsInWorld() == true)
        RefreshROFormLook(player);
    SendROStatusToClient(player);
    SendSkillsToClient(player, *identity, false);
}

void ROWOWMod::RefreshROFormLook(Player* player)
{
    // The look's job (the job sprite picked, else the slot's own job: GetIdentityLookJob), in the character's gender: riding its Peco, the job's mounted
    // body (R9.5; the converter's job key with "_riding")
    // ... while the character's identity for the world is the Ragnarok one: with another (free for every character since 18.24c, D747) the form keeps
    // everything but the body shown.  RefreshWorldIdentityLook does all of it, as a client hidden aura (no buff icon, nothing to click off)
    RefreshWorldIdentityLook(player);
}

void ROWOWMod::RemoveROFormAuras(Player* player)
{
    // What the form alone shows comes off.  The job sprite an identity put on (a client hidden aura), its head and its headgear are left to
    // RefreshWorldIdentityLook, which CompleteROFormChange calls after this: a character that shows its Ragnarok identity in the world it has
    // arrived in already wears them (they were made right before it arrived), and taking them off here only to put them back made its model
    // load again; any other identity's refresh takes them off
    std::vector<uint32> illusionSpellIDs;
    for (auto const& illusionBySpellID : IllusionsBySpellID)
        if (player->HasAura(illusionBySpellID.first) == true && IsWorldIdentityLookAura(player, illusionBySpellID.first) == false)
            illusionSpellIDs.push_back(illusionBySpellID.first);
    for (uint32 spellID : illusionSpellIDs)
        player->RemoveAurasDueToSpell(spellID);
    RefreshIllusionOptionLooks(player, nullptr);
    RefreshIllusionGarment(player, nullptr);
    RefreshIllusionHatEffects(player, nullptr);
}

void ROWOWMod::LeaveROForm(Player* player)
{
    if (player == nullptr || IsLoginRefused(player) == true) // (W3b fix batch S0: a refused login's form is neither begun nor ended)
        return;
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->IsInForm == false)
        return;
    // MW-DEV4 chunk 18.16: the last Midgard look, while the form and its RO gear are still on (only when still on an RO map: a trip off the RO world
    // wrote it in OnPlayerBeforeTeleport, before the map changed)
    WriteLookSnapshot(player, "the form's end");

    // The form's values to keep, and its statuses (leaving the RO world is RO's logout, also to its party, and its pet stays behind).  The arrival
    // invincibility is the form's
    LeaveStatusChanges(player, *identity);
    identity->InvincibleEndTime = 0;
    PetLeaveMap(player);
    FollowerLeaveMap(player, true);
    PartyRemoveMember(player);
    ForgetNpcTouches(player); // The OnTouch_ NPC it stands on is free for the next player
    identity->Zeny = player->GetMoney();
    // What RO shops bought for zeny comes back only in the form (OnPlayerCanBuybackItem): it goes now, so the next identity in the form can't buy
    // it back with its own zeny.  The character's own sales stay
    for (uint32 slot = BUYBACK_SLOT_START; slot < BUYBACK_SLOT_END; slot++)
    {
        Item* soldItem = player->GetItemFromBuyBackSlot(slot);
        if (soldItem != nullptr && IsROItemTemplate(soldItem->GetEntry()) == true)
            player->RemoveItemFromBuyBackSlot(slot, true);
    }
    if (player->IsAlive() == true)
        identity->HP = player->GetHealth();
    SyncIdentitySP(player, *identity); // Before the form power mask comes off and the SP maximum with it
    player->InterruptNonMeleeSpells(false);
    identity->IsInForm = false;
    MarkROProgression(player); // MW-DEV chunk 35-R1b (M5): kind 5's flags go to 2 (read-only) out of the form
    ForgetWorldIdentityFight(player); // MW-DEV chunk 18.32 fix batch (1832-REVIEW N1): no RO fight stamp outlasts the form
    player->EndGameForm(MW_WORLD_MIDGARD); // MW-DEV stage 10 chunk 10.2: with the flag; the own values below are the core's
    // (MW-DEV chunk W3b, D665: no bags change at the form's end)
    GrantIdentitySkillSpells(player, *identity); // Out of the form, it knows none of them

    // The character's own values back: its own powers first (the form power mask off), so their maxima are back before the saved values go on
    MWGameFormOwnValues const& ownValues = player->GetGameFormOwnValues();
    player->SetFormPowerMask(0);
    // MW-DEV chunk W4 (W4-PLAN S7; HANDOFF-W2a section 10 point 16, review N6): the own money is back before the level, so nothing the level change runs
    // (the gold criterion among them) sees the form's zeny in the money field
    player->SetMoney(ownValues.money);
    player->SetLevel(ownValues.level, true);
    player->SetUInt32Value(PLAYER_XP, ownValues.xp);
    player->SetUInt32Value(PLAYER_NEXT_LEVEL_XP, sObjectMgr->GetXPForLevel(ownValues.level));
    // MW-DEV stage 6 chunk 6.4b: the core's talent pass waits while a form is on (the form's level is not the character's), so it runs now, with the
    // character's own level back: talents held or brought back by what changed meanwhile, before the hidden spells and passives come back below
    player->InitTalentForLevel();
    player->setPowerType(Powers(ownValues.powerType));
    for (uint8 attackType = 0; attackType < MAX_ATTACK; attackType++)
        if (identity->WoWAttackTimes[attackType] != 0)
            player->SetAttackTime(WeaponAttackType(attackType), identity->WoWAttackTimes[attackType]);
    player->UpdateMaxHealth();
    for (uint8 powerIndex = 0; powerIndex < MAX_STOCK_POWERS; powerIndex++)
        player->UpdateMaxPower(Powers(powerIndex));
    player->UpdateManaRegen();
    if (player->IsAlive() == true)
    {
        player->SetHealth(std::max<uint32>(1, ownValues.health));
        for (uint8 powerIndex = 0; powerIndex < MAX_STOCK_POWERS; powerIndex++)
            player->SetPower(Powers(powerIndex), ownValues.powers[powerIndex]);
    }

    // The character's spells and action bars back.  Arriving on a map, the client was just sent them all
    // (Player::SendInitialPacketsBeforeAddToMap)
    if (player->IsInWorld() == true)
    {
        for (uint32 spellID : identity->HiddenSpellIDs)
            if (IsHiddenSpellShownAgain(player, spellID) == true)
                SendQuietSpellChange(player, spellID, true);
        WorldPacket clearActionsPacket(SMSG_ACTION_BUTTONS, 1);
        clearActionsPacket << uint8(2);
        player->SendDirectMessage(&clearActionsPacket);
        player->SendInitialActionButtons();
    }
    identity->HiddenSpellIDs.clear();

    identity->IsFormDeparturePending = true;
    identity->IsFormArrivalPending = false;
    if (player->IsInWorld() == true)
        CompleteROFormChange(player);
}

void ROWOWMod::SendROFormStateToClient(Player* player) const
{
    std::string addonMessage = fmt::format("ROWOWFORM\t{}", IsInROForm(player) == true ? 1 : 0);
    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_ADDON, nullptr, nullptr, addonMessage);
    player->SendDirectMessage(&data);
}

uint32 ROWOWMod::GetROFormPowerMask() const
{
    // The form's pool, SP, is its only power (18.24c, D622: no achievement keeps the character's own powers live in the form)
    return 1u << POWER_RO_SP;
}

Powers ROWOWMod::SPPower(Unit const* unit)
{
    return unit != nullptr && unit->IsPlayer() == true ? POWER_RO_SP : POWER_MANA;
}

void ROWOWMod::SyncIdentitySP(Player* player, ROWOWIdentity& identity) const
{
    if (identity.IsInForm == false || player->IsAlive() == false || identity.LoginDeathTimer != 0 || player->GetMaxPower(POWER_RO_SP) == 0)
        return;
    identity.SP = player->GetPower(POWER_RO_SP);
}

bool ROWOWMod::GetWorldTravelDestination(Player* player, ROWOWPosition& destinationOut, bool& isExactOut)
{
    ROWOWIdentity* identity = GetIdentity(player);
    isExactOut = false;

    // Out of the RO world: back where the character came from (its bind point when that's unknown)
    if (IsROMap(player->GetMapId()) == true)
    {
        if (identity->ReturnPosition.IsSet == true)
        {
            destinationOut = identity->ReturnPosition;
            isExactOut = true; // A stored place (a true id)
            return true;
        }
        // MW-DEV chunk R3's fix batch (R3-REVIEW S2): with the empty identity in use and no return point of its own (a character from before the
        // switch-over standing in Midgard with no seatable class), the old pick's, from its summary, as GetContentWayOut does (ROWOW_Content.cpp).  This
        // is the spell's CheckCast on the map thread: memory only (CustomData.Get)
        if (identity->IdentityID == 0)
        {
            if (ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries"))
            {
                if (auto summaryIter = summaries->ByID.find(summaries->GetRecordedPickIdentityID()); summaryIter != summaries->ByID.end() &&
                    summaryIter->second.ReturnPosition.IsSet == true)
                {
                    destinationOut = summaryIter->second.ReturnPosition;
                    isExactOut = true;
                    return true;
                }
            }
        }
        destinationOut.IsSet = true;
        destinationOut.MapID = player->m_homebindMapId;
        destinationOut.X = player->m_homebindX;
        destinationOut.Y = player->m_homebindY;
        destinationOut.Z = player->m_homebindZ;
        destinationOut.O = player->GetOrientation();
        return true;
    }

    // Into it: where the identity last left it (its save point from a nosave map, as pc_makesavestatus), or the start point for a new one.  MW-DEV chunk
    // R3 (R3-PLAN C6, N6; research 15e D541): the identity is the one the border will seat, not the one in use (outside Midgard the empty identity): the
    // core's resolver (Player::ResolveBorderSet, memory only) for Midgard at the training ground's place, as the departure judges its destination map
    // (its world and plane: MapWorlds), then the Primary's link; that identity's positions from memory when it is in use, else from its summary (kept at
    // each put away).  This is the spell's CheckCast on the map thread: no database read.  No Midgard Primary, no link, or one not made yet: the start
    // point.  MW-DEV chunk R3's fix batch (R3-REVIEW S5, R3-BUILD L4, kept): the plane is the training ground map's (StartMapID), not the caster's.
    // Player::TeleportTo judges the border at the resolved map's world and plane.  MW-DEV4 RO-GRID (review S3): the last position is a stored true id
    // and HandleTravel sends it with TELE_TO_EXACT_MAP, so a physical one is reached on the physical plane whatever the caster's; the save point and
    // the start point are data and take the traveller's plane (Player::ResolveTravelMap).  MW-DEV4 RO-GRID-G (gap G2): so the first pick can be at
    // another plane than the arrival's (a last position on an astral twin, or an astral caster going to the save or start point).  Then the border
    // is resolved once more at the arrival map's plane (Player::ResolveTravelMap itself; its INFO line on a fold is accepted: review
    // N3).  The second pick's spot is taken when it seats another identity whose own spot arrives on that same plane; when the second
    // pick seats the same identity, or its spot would arrive back on another plane (the two picks point at each other), the first pick's spot stays
    // (one re-resolve, never a loop).  The core's own border judgement at the arrival still seats the class.  From a physical caster with a physical
    // spot the arrival is the first pick's plane, so nothing is resolved again.  (If the remembered set changes between the cast and the departure,
    // the border may seat another class: the character then lands at this identity's spot and the arrival puts the seated one's identity in use;
    // harmless)
    auto pickAt = [this, player, identity](uint32 mapID, ObjectGuid::LowType& seatedIDOut, ROWOWPosition& spotOut, bool& isExactSpotOut)
    {
        isExactSpotOut = false;
        ROWOWPosition lastPosition;
        ROWOWPosition savePoint;
        bool isMade = false;
        MWBorderResolution resolution;
        player->ResolveBorderSet(uint8(MW_WORLD_MIDGARD), MapWorlds::GetPlaneOfMap(mapID), mapID, resolution);
        seatedIDOut = resolution.step != MW_BORDER_STEP_NONE && resolution.primary.IsSet() && resolution.primary.world == MW_WORLD_MIDGARD ?
            GetClassLinkInMemory(player, resolution.primary.id) : 0;
        if (seatedIDOut != 0 && seatedIDOut == identity->IdentityID)
        {
            isMade = identity->Exists;
            lastPosition = identity->LastPosition;
            savePoint = identity->SavePoint;
        }
        else if (seatedIDOut != 0)
        {
            if (ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries"))
            {
                if (auto summaryIter = summaries->ByID.find(seatedIDOut); summaryIter != summaries->ByID.end())
                {
                    isMade = true;
                    lastPosition = summaryIter->second.LastPosition;
                    savePoint = summaryIter->second.SavePoint;
                }
            }
        }
        if (isMade == true && lastPosition.IsSet == true)
        {
            if (HasMapFlag(GetPositionMapKey(lastPosition), "nosave") == false)
            {
                spotOut = lastPosition;
                isExactSpotOut = true; // A stored place (a true id)
                return true;
            }
            if (savePoint.IsSet == true)
            {
                spotOut = savePoint;
                return true;
            }
        }
        return GetCellPosition(StartMapID, StartCellX, StartCellY, spotOut);
    };
    auto getArrivalMapID = [player](ROWOWPosition const& spot, bool isExactSpot)
    {
        // The core's rule itself (Player::ResolveTravelMap), not a copy: it logs a server.mwastral INFO line when it folds a twin spot, at
        // each CheckCast and HandleTravel (review N3: accepted, the result is unchanged; a quiet core variant would be Lane Core's)
        uint32 options = isExactSpot == true ? uint32(TELE_TO_EXACT_MAP) : 0;
        return player->ResolveTravelMap(spot.MapID, options);
    };
    ObjectGuid::LowType seatedID = 0;
    if (pickAt(StartMapID, seatedID, destinationOut, isExactOut) == false)
        return false;
    uint32 const arrivalMapID = getArrivalMapID(destinationOut, isExactOut);
    uint8 const arrivalPlane = MapWorlds::GetPlaneOfMap(arrivalMapID);
    if (arrivalPlane == MapWorlds::GetPlaneOfMap(StartMapID) || MapWorlds::GetWorldOfMap(arrivalMapID) != uint8(MW_WORLD_MIDGARD))
        return true;
    ObjectGuid::LowType secondSeatedID = 0;
    ROWOWPosition secondSpot;
    bool isSecondExact = false;
    if (pickAt(arrivalMapID, secondSeatedID, secondSpot, isSecondExact) == false || secondSeatedID == seatedID ||
        MapWorlds::GetPlaneOfMap(getArrivalMapID(secondSpot, isSecondExact)) != arrivalPlane)
        return true; // The first pick's spot
    LOG_DEBUG("module.ROWOW", "World Travel: {} ({}) arrives on map {}, a plane its first pick wasn't judged at: identity {}'s spot on map {} instead of identity {}'s on map {}",
        player->GetName(), player->GetGUID().GetCounter(), arrivalMapID, secondSeatedID, secondSpot.MapID, seatedID, destinationOut.MapID);
    destinationOut = secondSpot;
    isExactOut = isSecondExact;
    return true;
}

void ROWOWMod::RespawnAtSavePoint(Player* player)
{
    // rAthena's pc_respawn: standing again at the save point with the restart HP and SP
    ROWOWIdentity* identity = GetIdentity(player);
    ROWOWPosition savePoint = identity->SavePoint;
    if (savePoint.IsSet == false && GetCellPosition(StartMapID, StartCellX, StartCellY, savePoint) == false)
    {
        savePoint.IsSet = true;
        savePoint.MapID = player->GetMapId();
        savePoint.X = player->GetPositionX();
        savePoint.Y = player->GetPositionY();
        savePoint.Z = player->GetPositionZ();
        savePoint.O = player->GetOrientation();
    }
    PCSetRestartValue(player);
    player->TeleportTo(savePoint.MapID, savePoint.X, savePoint.Y, savePoint.Z, savePoint.O);
}

void ROWOWMod::PCSetRestartValue(Player* player)
{
    // pc_setrestartvalue's normal resurrection (type 1), from the respawn values status_calc_pc_sub works out.  With restart_hp_rate below
    // 50 a Novice comes back with half its HP and everyone else with 1, healed on top of the 1 HP a resurrection starts from, and SP stays as
    // it was unless that's below the restart SP
    ROWOWIdentity* identity = GetIdentity(player);
    uint32 maxHP = identity->Status.MaxHP;
    uint32 maxSP = FormMaxSP(player, identity->Status); // MW-DEV4 30-M5: the unit's (Meta 35/36) SP maximum while either is held
    uint32 restartHP = 0;
    if ((GetNonBabyJobID(identity->JobID) == ROWOW_JOB_NOVICE || identity->JobID == ROWOW_JOB_NOVICE_HIGH) && BattleConfig.RestartHPRate < 50)
        restartHP = maxHP / 2;
    else
        restartHP = uint32(uint64(maxHP) * BattleConfig.RestartHPRate / 100);
    restartHP = std::max<uint32>(1, restartHP);
    uint32 restartSP = std::max<uint32>(1, uint32(uint64(maxSP) * BattleConfig.RestartSPRate / 100));
    uint32 sp = std::max(identity->SP, restartSP);

    if (player->getDeathState() == DeathState::JustDied)
        player->KillPlayer();
    player->ResurrectPlayer(1.0f);
    player->SetHealth(std::min(1 + restartHP, player->GetMaxHealth()));
    player->SetPower(POWER_RO_SP, std::min(sp, player->GetMaxPower(POWER_RO_SP)));
    SendStatusChangesToClient(player); // The statuses that stay through death show again
}

void ROWOWMod::SendROFormClientSpellsAndActions(Player* player, ROWOWIdentity const& identity) const
{
    // The form's action bars first, so the client has none of the hidden spells on its bars
    WorldPacket clearActionsPacket(SMSG_ACTION_BUTTONS, 1);
    clearActionsPacket << uint8(2);
    player->SendDirectMessage(&clearActionsPacket);
    SendIdentityActionButtons(player, identity);
    for (uint32 spellID : identity.HiddenSpellIDs)
        if (std::find(identity.SkillSpellIDs.begin(), identity.SkillSpellIDs.end(), spellID) == identity.SkillSpellIDs.end())
            SendQuietSpellChange(player, spellID, false);
}

void ROWOWMod::CollectIdentitySkillSpells(ROWOWIdentity const& identity, std::vector<uint32>& own, std::vector<uint32>& lent) const
{
    own.clear();
    lent.clear();
    // Each level 1..n of a skill whose spell is in the store (a lower level can be picked, as in RO)
    auto addLevels = [this](std::vector<uint32>& out, uint16 skillID, uint16 skillLevel)
    {
        if (ROWOWSkill const* skill = GetSkill(skillID))
            for (uint16 level = 1; level <= skillLevel && level <= skill->SpellIDsByLevel.size(); level++)
                if (skill->SpellIDsByLevel[level - 1] != 0 && sSpellMgr->GetSpellInfo(skill->SpellIDsByLevel[level - 1]) != nullptr)
                    out.push_back(skill->SpellIDsByLevel[level - 1]);
    };
    // Own: every learned skill on the tree it may use; the skills it has for now (a spirit link's, its equipment's); the skill Plagiarism copied
    for (auto const& levelBySkillID : identity.SkillLevelsByID)
        if (identity.TreeSkillIDs.find(levelBySkillID.first) != identity.TreeSkillIDs.end())
            addLevels(own, levelBySkillID.first, levelBySkillID.second);
    for (std::map<uint16, uint16> const* tempSkills : { &identity.TempSkillLevelsByID, &identity.ItemSkillLevelsByID })
        for (auto const& levelBySkillID : *tempSkills)
            addLevels(own, levelBySkillID.first, levelBySkillID.second);
    if (identity.CloneSkillID != 0)
        addLevels(own, identity.CloneSkillID, identity.CloneSkillLevel);
    // MW-DEV chunk 31-B23 (B23-PLAN 6.3): the attached lent part's learned skills, each level up to its own
    if (IsLentAttached(identity) == true)
        for (auto const& levelBySkillID : identity.LentSkillLevelsByID)
            addLevels(lent, levelBySkillID.first, levelBySkillID.second);
    for (std::vector<uint32>* list : { &own, &lent })
    {
        std::sort(list->begin(), list->end());
        list->erase(std::unique(list->begin(), list->end()), list->end());
    }
}

void ROWOWMod::GrantIdentitySkillSpells(Player* player, ROWOWIdentity& identity)
{
    // In the form, the spells of every learned level of each skill (CollectIdentitySkillSpells: own and lent in one list, sorted and unique: a skill
    // in both trees gives one set of spells up to the higher level; a second call would take away the other's shared spells), learned as temporary
    // spells so they're never saved with the character's own.  Each is only learned and forgotten as that changes: forgetting a spell takes off its
    // auras.  The client is told quietly
    std::vector<uint32> spellIDs;
    std::vector<uint32> ownIDs;
    std::vector<uint32> lentIDs;
    if (identity.IsInForm == true)
    {
        CollectIdentitySkillSpells(identity, ownIDs, lentIDs);
        std::set_union(ownIDs.begin(), ownIDs.end(), lentIDs.begin(), lentIDs.end(), std::back_inserter(spellIDs));
    }
    for (uint32 spellID : identity.SkillSpellIDs)
    {
        if (std::binary_search(spellIDs.begin(), spellIDs.end(), spellID) == true)
            continue;
        player->removeSpell(spellID, SPEC_MASK_ALL, true, false);
        SendQuietSpellChange(player, spellID, false);
    }
    for (uint32 spellID : spellIDs)
    {
        if (std::binary_search(identity.SkillSpellIDs.begin(), identity.SkillSpellIDs.end(), spellID) == true)
            continue;
        player->_addSpell(spellID, SPEC_MASK_ALL, true, false, false);
        SendQuietSpellChange(player, spellID, true);
    }
    identity.SkillSpellIDs = spellIDs;
    // MW-DEV 75d (PLAN-75d 3, Lane Core M1): 0x560's owners follow the two shares.  The set's own changes mark through the core's _addSpell and
    // removeSpell; a share that changes with the same set (a lent part attaching or detaching over skills the body already has: mask 1 to 1+2, or a
    // tree change moving a skill between own and lent) is marked here.  MW-DEV 75e: every call marks, as out of the form both shares are empty while the
    // skills not usable here (GetSeatedAbilities' notUsable, on the wire since 75e) change with a learned skill; the core sends only a list that differs
    identity.OwnSkillSpellIDs = std::move(ownIDs);
    identity.LentSkillSpellIDs = std::move(lentIDs);
    player->MarkSpellOwnersChanged();
}


bool ROWOWMod::IsIdentitySkillSpell(Player* player, uint32 spellID) const
{
    ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    return identity != nullptr && identity->IsInForm == true && std::binary_search(identity->SkillSpellIDs.begin(), identity->SkillSpellIDs.end(), spellID) == true;
}

void ROWOWMod::SendIdentityActionButtons(Player* player, ROWOWIdentity const& identity) const
{
    WorldPacket data(SMSG_ACTION_BUTTONS, 1 + (ROWOW_IDENTITY_ACTION_BUTTON_COUNT * 4));
    data << uint8(1);
    for (uint8 button = 0; button < ROWOW_IDENTITY_ACTION_BUTTON_COUNT; ++button)
    {
        auto actionIter = identity.ActionsByButton.find(button);
        data << uint32(actionIter != identity.ActionsByButton.end() ? actionIter->second : 0);
    }
    player->SendDirectMessage(&data);
}

void ROWOWMod::SetIdentityActionButton(Player* player, uint8 button, uint32 packedAction)
{
    if (button >= ROWOW_IDENTITY_ACTION_BUTTON_COUNT)
        return;
    ROWOWIdentity* identity = GetIdentity(player);
    if (packedAction == 0)
        identity->ActionsByButton.erase(button);
    else
        identity->ActionsByButton[button] = packedAction;
    identity->AreActionsChanged = true;
}

void ROWOWMod::SendFormActionButtons(Player* player, ROWOWIdentity const& identity) const
{
    // With the character in the world, the client sets every button from these (a used one, or none) instead of only the used ones
    if (identity.IsInForm == true)
        SendIdentityActionButtons(player, identity);
    else
        player->SendActionButtons(1);
}

bool ROWOWMod::HasCharacterPetOut(Player* player) const
{
    // Class pets off, the core lists no pet by class: GetPet is the character's one pet.  On, a pet beside the focused one is only in the list
    return player->GetPet() != nullptr || player->HasAnyLiveClassPet() == true;
}

void ROWOWMod::StowCharacterPet(Player* player, ROWOWIdentity& identity) const
{
    // A pet the core or a module summoned again in the form (arriving, logging in) goes away again, by the core's place rule (chunk 24-P6, Q-N).  With
    // class pets on (MW.ClassPets.Enable 1), every pet whose class is not usable in the form goes into its own class's entry, and the core brings none
    // of them back while the form is on (a Ragnarok class has no pet of the core's: the homunculus is a module guardian).  With them off it is the
    // one pet, as before.  Its row stays the current pet's, so a logout in the form keeps it
    if (HasCharacterPetOut(player) == true && player->ApplyClassPetPlaceRule() != 0 && identity.Homunculus != nullptr)
    {
        // MW-DEV4 RO-QUEUE 21a (21a-PLAN 3.3 trigger 3): Player::RemovePet handed the pet frame back to the homunculus, then sent an empty bar; its poll
        // sends the bar again
        identity.Homunculus->IsBarDirty = true;
    }
    if (Player::IsClassPetsEnabled() == true)
        return; // The core's entries keep the numbers, and RestoreCharacterPet finds none here
    // Class pets off: the number is kept by the identity rather than the character, so nothing summons the pet until the form comes off
    if (player->GetTemporaryUnsummonedPetNumber() != 0)
    {
        identity.StowedPetNumber = player->GetTemporaryUnsummonedPetNumber();
        player->SetTemporaryUnsummonedPetNumber(0);
    }
}

void ROWOWMod::RestoreCharacterPet(Player* player, ROWOWIdentity& identity) const
{
    // The pet put away for the form is the character's temporarily unsummoned one again, for the core to summon back out of the RO world
    if (identity.StowedPetNumber != 0 && player->GetTemporaryUnsummonedPetNumber() == 0)
        player->SetTemporaryUnsummonedPetNumber(identity.StowedPetNumber);
    identity.StowedPetNumber = 0;
}

Item* ROWOWMod::GetIdentityEquippedItem(Player* player, uint32 equipPosition) const
{
    ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (identity == nullptr)
        return nullptr;
    // An item worn in several positions (a two-handed weapon, a headgear covering two) is kept under all of them together
    for (auto const& itemGUIDByEquipPosition : identity->ItemGUIDsByEquipPosition)
        if ((itemGUIDByEquipPosition.first & equipPosition) == equipPosition)
            return GetWornItem(player, itemGUIDByEquipPosition.second);
    return nullptr;
}

// MW-DEV chunk 18.6-G0 (18.6-PLAN 2.3): this is the Midgard gender, the Ragnarok character's.  MW-DEV chunk 18.6: a player's is the Midgard
// identity's (18.3's Player::GetIdentityGender(MW_WORLD_MIDGARD): set at character creation; with no world 1 row, the native gender), with no fallback
// of its own.  A reader that belongs to another world must not use it: it reads ROWOWGetWorldGender for that world, or the native gender for Azeroth
// (world 0).  Memory only; read on the thread that owns the player, which includes another player on the same map (partner skills, viewers)
unsigned char ROWOWGetOwnGender(Unit const* unit)
{
    if (unit == nullptr)
        return GENDER_NONE;
    if (Player const* player = unit->ToPlayer())
        return player->GetIdentityGender(MW_WORLD_MIDGARD);
    return unit->getGender(); // a creature: its display's
}

unsigned char ROWOWGetWorldGender(Player const* player, unsigned char world)
{
    // MW-DEV chunk 18.6-G0 (18.6-PLAN 2.3): a player's gender in one world.  MW-DEV chunk 18.6: 18.3's reader, with no fallback of its own; it never
    // fails (world 0, a world with no identity row, or one out of range gives the native gender; memory, no query).  The null check stays
    if (player == nullptr)
        return GENDER_NONE;
    return player->GetIdentityGender(world);
}
