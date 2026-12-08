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
#include "ObjectMgr.h"
#include "Player.h"
#include "QueryResult.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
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

    // Takes the carried set off the character: the bags' items first (so each bag comes off empty), then the bags, then the backpack, each with
    // the place it had.  The items stay as they are, their rows and GUIDs too (the RO equipment is kept by GUID); only their places change, which the
    // next save with the inventory writes (SaveIdentityStowedItems)
    std::vector<ROWOWStowedItem> TakeCarriedSet(Player* player)
    {
        std::vector<ROWOWStowedItem> takenItems;
        auto takeItem = [player, &takenItems](uint8 bag, uint8 slot)
        {
            Item* item = player->GetItemByPos(bag, slot);
            if (item == nullptr)
                return;
            player->MoveItemFromInventory(bag, slot, true);
            if (item->GetState() == ITEM_UNCHANGED)
                item->FSetState(ITEM_CHANGED); // Its item_instance row is written with the set, as it is now (the refund the move took off)
            ROWOWStowedItem takenItem;
            takenItem.StowedItem = item;
            takenItem.Bag = bag;
            takenItem.Slot = slot;
            takenItems.push_back(takenItem);
        };
        for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; bagSlot++)
            if (Bag* bag = player->GetBagByPos(bagSlot))
                for (uint32 slot = 0; slot < bag->GetBagSize(); slot++)
                    takeItem(bagSlot, uint8(slot));
        for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; slot++)
            takeItem(INVENTORY_SLOT_BAG_0, slot);
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; slot++)
            takeItem(INVENTORY_SLOT_BAG_0, slot);
        return takenItems;
    }

    // Puts an item of a carried set in a free place of the carried slots.  Only the place is checked (a bag slot takes a bag, a bag takes what its kind
    // takes), not what a new item is: the item was there before, and a unique item's twin got while it was put away mustn't keep it out
    bool PutCarriedItem(Player* player, Item* item, uint8 bag, uint8 slot)
    {
        if (player->GetItemByPos(bag, slot) != nullptr)
            return false;
        if (bag == INVENTORY_SLOT_BAG_0)
        {
            if (IsCarriedBagSlot(bag, slot) == true ? item->ToBag() == nullptr : (slot < INVENTORY_SLOT_ITEM_START || slot >= INVENTORY_SLOT_ITEM_END))
                return false;
        }
        else
        {
            Bag* container = (bag >= INVENTORY_SLOT_BAG_START && bag < INVENTORY_SLOT_BAG_END) ? player->GetBagByPos(bag) : nullptr;
            if (container == nullptr || slot >= container->GetBagSize() || item->IsNotEmptyBag() == true ||
                ItemCanGoIntoBag(item->GetTemplate(), container->GetTemplate()) == false)
                return false;
        }
        // Player::MoveItemToInventory's, without the epic item achievement: the item comes back to the bags, it isn't new
        player->ItemAddedQuestCheck(item->GetEntry(), item->GetCount());
        ItemPosCountVec destination;
        destination.push_back(ItemPosCount((uint16(bag) << 8) | slot, item->GetCount()));
        Item* storedItem = player->StoreItem(destination, item, true);
        storedItem->SetState(ITEM_CHANGED, player);
        if (storedItem->IsBOPTradable() == true)
            player->AddTradeableItem(storedItem);
        return true;
    }

    // Each in the first free carried slot that takes it, the bags first into the free bag slots when they're to be worn
    void PutCarriedItemsAnywhere(Player* player, std::vector<Item*> const& items, bool areBagsWorn, std::vector<Item*>& unplacedItemsOut)
    {
        std::vector<Item*> remainingItems;
        for (Item* item : items)
        {
            bool isPlaced = false;
            if (areBagsWorn == true && item->ToBag() != nullptr)
                for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END && isPlaced == false; slot++)
                    isPlaced = PutCarriedItem(player, item, INVENTORY_SLOT_BAG_0, slot);
            if (isPlaced == false)
                remainingItems.push_back(item);
        }
        for (Item* item : remainingItems)
        {
            bool isPlaced = false;
            for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END && isPlaced == false; slot++)
                isPlaced = PutCarriedItem(player, item, INVENTORY_SLOT_BAG_0, slot);
            for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END && isPlaced == false; bagSlot++)
                if (Bag* bag = player->GetBagByPos(bagSlot))
                    for (uint32 slot = 0; slot < bag->GetBagSize() && isPlaced == false; slot++)
                        isPlaced = PutCarriedItem(player, item, bagSlot, uint8(slot));
            if (isPlaced == false)
                unplacedItemsOut.push_back(item);
        }
    }

    // Puts a carried set on the character, each item back in its place: the bags first (they hold the rest), then the backpack, then the bags' items.
    // One whose place is gone goes in any free slot; what has no room at all is returned
    std::vector<Item*> PutCarriedSet(Player* player, std::vector<ROWOWStowedItem> const& items, bool areBagsWorn)
    {
        std::vector<Item*> homelessItems;
        for (uint8 pass = 0; pass < 3; pass++)
        {
            for (ROWOWStowedItem const& stowedItem : items)
            {
                uint8 itemPass = IsCarriedBagSlot(stowedItem.Bag, stowedItem.Slot) == true ? 0 : (stowedItem.Bag == INVENTORY_SLOT_BAG_0 ? 1 : 2);
                if (itemPass != pass)
                    continue;
                if (PutCarriedItem(player, stowedItem.StowedItem, stowedItem.Bag, stowedItem.Slot) == false)
                    homelessItems.push_back(stowedItem.StowedItem);
            }
        }
        std::vector<Item*> unplacedItems;
        PutCarriedItemsAnywhere(player, homelessItems, areBagsWorn, unplacedItems);
        return unplacedItems;
    }

    // What no carried slot has room for goes by mail.  Each mail's transaction also takes its items out of the bags' rows and the put away set's, so
    // whenever the server stops, each item is in one place: in the mail, or where it was before
    void MailCarriedItems(Player* player, std::vector<Item*> const& items)
    {
        for (size_t firstIndex = 0; firstIndex < items.size(); firstIndex += MAX_MAIL_ITEMS)
        {
            CharacterDatabaseTransaction mailTrans = CharacterDatabase.BeginTransaction();
            MailDraft draft("Ragnarok Online", "Your bags had no room for this when they changed for Ragnarok Online, so it was sent to you here.");
            for (size_t itemIndex = firstIndex; itemIndex < items.size() && itemIndex < firstIndex + MAX_MAIL_ITEMS; itemIndex++)
            {
                Item* item = items[itemIndex];
                LOG_INFO("module.ROWOW", "Carried set of {}: item {} (entry {}) had no room, sent by mail", player->GetName(), item->GetGUID().GetCounter(), item->GetEntry());
                Item::DeleteFromInventoryDB(mailTrans, item->GetGUID().GetCounter());
                mailTrans->Append("DELETE FROM `mod_rowow_identity_stowed_item` WHERE `item_guid` = {}", item->GetGUID().GetCounter());
                item->SaveToDB(mailTrans);
                draft.AddItem(item);
            }
            draft.SendMailTo(mailTrans, MailReceiver(player), MailSender(MAIL_NORMAL, 0, MAIL_STATIONERY_GM));
            CharacterDatabase.CommitTransaction(mailTrans);
        }
    }
}

ROWOWIdentity::~ROWOWIdentity()
{
    // The put away carried set's items go with the identity (a logout, a reset): the player's slots don't have them
    for (ROWOWStowedItem const& stowedItem : StowedItems)
        delete stowedItem.StowedItem;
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

    // The general bag a new identity is given: the converter's one container in its RO item range (none from an older convert)
    for (auto const& itemTemplateByEntry : *sObjectMgr->GetItemTemplateStore())
    {
        ItemTemplate const& itemTemplate = itemTemplateByEntry.second;
        if (itemTemplate.World != MW_WORLD_MIDGARD || itemTemplate.Class != ITEM_CLASS_CONTAINER ||
            itemTemplate.ContainerSlots == 0)
            continue;
        if (StartBagItemTemplateID == 0 || itemTemplate.ItemId < StartBagItemTemplateID)
            StartBagItemTemplateID = itemTemplate.ItemId;
    }
    if (StartBagItemTemplateID == 0)
        LOG_ERROR("module.ROWOW", "ROWOWMod::LoadIdentityData found no start bag in the RO item range, so new RO identities get no bags");
    LOG_INFO("module.ROWOW", "ROWOWMod::LoadIdentityData loaded {} jobs, {} map names, {} items and {} start items (start map {} cell {},{}), start bag {}", JobsByID.size(),
        MapIDsByMapName.size(), ItemTemplateIDs.size(), StartItems.size(), StartMapID, StartCellX, StartCellY, StartBagItemTemplateID);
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
    for (auto const& partByFormerMapID : partsByFormerMapID)
        formerMapIDsText += (formerMapIDsText.empty() == true ? "" : ",") + std::to_string(partByFormerMapID.first);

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
    auto moveSpots = [&](char const* tableName, char const* keyColumn, char const* mapColumn, char const* xColumn, char const* yColumn, char const* zColumn,
        uint32 (*readMapID)(Field const&))
    {
        QueryResult result = CharacterDatabase.Query("SELECT `{}`, `{}`, `{}`, `{}` FROM `{}` WHERE `{}` IN ({})", keyColumn, mapColumn, xColumn, yColumn, tableName,
            mapColumn, formerMapIDsText);
        if (!result)
            return;
        do
        {
            Field* fields = result->Fetch();
            uint32 formerMapID = readMapID(fields[1]);
            ROWOWPosition position;
            if (partsByFormerMapID.count(formerMapID) == 0 || getStitchedPosition(formerMapID, fields[2].Get<float>(), fields[3].Get<float>(), position) == false)
                continue;
            CharacterDatabase.DirectExecute("UPDATE `{}` SET `{}` = {}, `{}` = {}, `{}` = {}, `{}` = {} WHERE `{}` = {} AND `{}` = {}", tableName, mapColumn, position.MapID,
                xColumn, position.X, yColumn, position.Y, zColumn, position.Z, keyColumn, fields[0].Get<uint32>(), mapColumn, formerMapID);
            movedCount++;
        } while (result->NextRow());
    };
    moveSpots("characters", "guid", "map", "position_x", "position_y", "position_z", getSmallMapID);
    moveSpots("character_homebind", "guid", "mapId", "posX", "posY", "posZ", getSmallMapID);
    moveSpots("corpse", "guid", "mapId", "posX", "posY", "posZ", getSmallMapID);
    moveSpots("character_entry_point", "guid", "joinMapId", "joinX", "joinY", "joinZ", getMapID); // Where leaving a battleground or dungeon finder group goes
    moveSpots("mod_rowow_identity", "guid", "save_map", "save_x", "save_y", "save_z", getSignedMapID);
    moveSpots("mod_rowow_identity", "guid", "last_map", "last_x", "last_y", "last_z", getSignedMapID);
    moveSpots("mod_rowow_identity", "guid", "return_map", "return_x", "return_y", "return_z", getSignedMapID);
    moveSpots("mod_rowow_identity_tether", "guid", "map", "x", "y", "z", getMapID); // The return tether's spot (ROWOW_ReturnTether.cpp)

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
        auto moveSpots = [&](char const* tableName, char const* keyColumn, char const* mapColumn, char const* xColumn, char const* yColumn, uint32 (*readMapID)(Field const&))
        {
            QueryResult result = CharacterDatabase.Query("SELECT `{}`, `{}`, `{}`, `{}` FROM `{}` WHERE `{}` IN ({})", keyColumn, mapColumn, xColumn, yColumn, tableName, mapColumn,
                movedMapIDsText);
            if (!result)
                return;
            do
            {
                Field* fields = result->Fetch();
                uint32 mapID = readMapID(fields[1]);
                auto partMovesIter = partMovesByMapID.find(mapID);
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
        moveSpots("characters", "guid", "map", "position_x", "position_y", getSmallMapID);
        moveSpots("character_homebind", "guid", "mapId", "posX", "posY", getSmallMapID);
        moveSpots("corpse", "guid", "mapId", "posX", "posY", getSmallMapID);
        moveSpots("character_entry_point", "guid", "joinMapId", "joinX", "joinY", getMapID);
        moveSpots("mod_rowow_identity", "guid", "save_map", "save_x", "save_y", getSignedMapID);
        moveSpots("mod_rowow_identity", "guid", "last_map", "last_x", "last_y", getSignedMapID);
        moveSpots("mod_rowow_identity", "guid", "return_map", "return_x", "return_y", getSignedMapID);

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
    ROWOWMapPart const* part = GetMapPartAt(mapID, cellX, cellY);
    return part != nullptr ? part->GetMapKey() : mapID;
}

uint32 ROWOWMod::GetUnitMapKey(Unit const* unit) const
{
    // Only a stitched map's units need their cell
    if (MapPartsByMapID.find(unit->GetMapId()) == MapPartsByMapID.end())
        return unit->GetMapId();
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
    if (mapGrid == nullptr || MapPartsByMapID.find(position.MapID) == MapPartsByMapID.end())
        return position.MapID;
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
    auto mapNameIter = MapNamesByMapID.find(mapID);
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
    auto portalsIter = PortalAreasByMapID.find(mapID);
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
    if (lastMapKey == 0 || GetMapIDOfMapKey(lastMapKey) != player->GetMapId())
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
    // MW-DEV chunk R2 (R2-PLAN A1): the character's row, the save slots' picks (the picker's, until R3), then every made identity's summary, before the
    // login's repair (which may link a class to one of them) and the identity's own rows; then the job history from the summaries
    LoadIdentityCharacter(player, *identity);
    LoadIdentitySlotPicks(player, *identity);
    LoadIdentitySummaries(player, *identity);
    LoadIdentityLook(player, *identity);
    SelectActiveClassIdentityAtLoad(player, *identity); // MW-DEV stage 10 chunk 10.3: with a Ragnarok class active, its identity (ROWOW_ClassHandler.cpp)
    LoadIdentityRows(player, *identity);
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
    // The slot picked and the slots' shared zeny (mod_rowow_identity_character), with the head and the options the identities share.  A character from
    // before the slots has no row: its identity, if it has one, is slot 1's (its ID is the character's GUID), and its zeny the shared zeny.  MW-DEV
    // chunk R2 (D527, K9): the slot is read for the page's picker only (R3 removes it), and only .ro slot writes it: after a relog it is the last pick
    ObjectGuid::LowType guid = player->GetGUID().GetCounter();
    identity.Slot = 1;
    identity.IsZenyShared = false;
    identity.IsHairShared = false;
    identity.SpriteJobID = -1;
    identity.IsPecoMountLookEnabled = true;
    identity.IsAutolootEnabled = false;
    identity.IsWarcraftHPRegen = true;
    identity.IsFiveSecondRuleSPRegen = true;
    identity.HiddenLookMask = 0;
    if (QueryResult result = CharacterDatabase.Query("SELECT `slot`, `zeny`, `hair_style`, `hair_color`, `sprite_job`, `peco_mount_look`, `autoloot`, `hp_regen_type`, `sp_regen_rule`, `hidden_looks` FROM `mod_rowow_identity_character` WHERE `guid` = {}", guid))
    {
        Field* fields = result->Fetch();
        identity.Slot = uint8(std::clamp<uint32>(fields[0].Get<uint8>(), 1, ROWOW_IDENTITY_SLOT_COUNT));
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
        identity.HiddenLookMask = fields[9].Get<uint8>();
    }
}

void ROWOWMod::LoadIdentitySlotPicks(Player* player, ROWOWIdentity& identity)
{
    // MW-DEV chunk R2: the save slots as the page's picker has them (R3 deletes this): each slot's name and identity (mod_rowow_identity_slot: a read-only
    // record but for .ro slot and .ro slotname), and the identity of the slot picked (LoadIdentityCharacter's)
    ObjectGuid::LowType guid = player->GetGUID().GetCounter();
    for (uint8 slotIndex = 0; slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
    {
        identity.Slots[slotIndex] = ROWOWIdentitySlot();
        identity.Slots[slotIndex].Name = GetIdentitySlotDefaultName(slotIndex + 1);
    }
    identity.Slots[0].IdentityID = guid;
    if (QueryResult result = CharacterDatabase.Query("SELECT `slot`, `identity`, `name` FROM `mod_rowow_identity_slot` WHERE `guid` = {}", guid))
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 slot = fields[0].Get<uint8>();
            if (slot < 1 || slot > ROWOW_IDENTITY_SLOT_COUNT)
                continue;
            ROWOWIdentitySlot& identitySlot = identity.Slots[slot - 1];
            if (slot != 1) // Slot 1's is always the character's GUID
                identitySlot.IdentityID = fields[1].Get<uint32>();
            if (fields[2].Get<std::string>().empty() == false)
                identitySlot.Name = fields[2].Get<std::string>();
            identitySlot.IsStored = true;
        } while (result->NextRow());
    }
    // A slot picked has its ID (a row lost would leave it none: slot 1 then)
    if (identity.Slots[identity.Slot - 1].IdentityID == 0)
        identity.Slot = 1;
    identity.IdentityID = identity.Slots[identity.Slot - 1].IdentityID;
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
    if (QueryResult result = CharacterDatabase.Query("SELECT i.`guid`, i.`job`, i.`job_level`, i.`zeny`, i.`base_level`, i.`base_exp`, v.`value` FROM `mod_rowow_identity` i "
        "LEFT JOIN `mod_rowow_identity_variable` v ON v.`guid` = i.`guid` AND LOWER(v.`name`) = 'advjob' AND v.`index` = 0 WHERE i.`guid` IN ({})", idList))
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
            // From before the shared zeny: the identity's own is the shared zeny
            if (identity.IsZenyShared == false && identityID == identity.IdentityID)
            {
                identity.Zeny = fields[3].Get<uint32>();
                identity.IsZenyShared = true;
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
    // MW-DEV chunk R2 (R2-PLAN C3 b): memory only, in this order: the save slots' IDs (the picker's, until R3), the links, the summaries (made
    // identities) and the identity in use.  An identity named only by a placement row and never made is in none of them: the GM paths that need it add
    // the rows they read (R2-DESIGN-CHECK M1)
    ROWOWIdentity* identity = GetIdentity(player);
    ROWOWClassLinks* links = GetClassLinks(player);
    std::vector<ObjectGuid::LowType> identityIDs;
    auto addID = [&identityIDs](ObjectGuid::LowType identityID)
    {
        if (identityID != 0 && std::find(identityIDs.begin(), identityIDs.end(), identityID) == identityIDs.end())
            identityIDs.push_back(identityID);
    };
    for (ROWOWIdentitySlot const& identitySlot : identity->Slots)
        addID(identitySlot.IdentityID);
    for (auto const& linkPair : links->LinksByClassID)
        addID(linkPair.second.IdentityID);
    for (auto const& summaryPair : GetIdentitySummaries(player)->ByID)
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
    summary.HasRiding = PCCheckSkill(identity, ROWOW_SKILL_KN_RIDING) > 0;
}

void ROWOWMod::SaveIdentityCharacterColumns(ROWOWIdentity& identity, char const* updateClause)
{
    // MW-DEV chunk R2's fix batch (R2-REVIEW S1; research 15e 5.1 "SaveIdentity, option writers: upsert without slot"): an option writer's (and
    // SaveSharedHair's) write of the character's row.  An existing row gets only the columns of updateClause ("`col` = VALUES(`col`), ...").  A character
    // with no row yet (since R2 an option may be set with the only made identity in no save slot, never saved by this character: a converter import) gets
    // one with what it shares now, as SaveIdentity's upsert writes it, the slot left to its default (1): the zeny (none shared yet: the zeny a first
    // identity starts with, SwapIdentityInUse's rule, so the row never shares 0), the head only once shared, the job sprite and the options.  Written at
    // once, on its own, as the UPDATEs before it were
    if (identity.IsZenyShared == false)
    {
        identity.Zeny = StartZeny;
        identity.IsZenyShared = true;
    }
    CharacterDatabase.Execute("INSERT INTO `mod_rowow_identity_character` (`guid`, `zeny`, `hair_style`, `hair_color`, `sprite_job`, `peco_mount_look`, `autoloot`, `hp_regen_type`, "
        "`sp_regen_rule`, `hidden_looks`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}) ON DUPLICATE KEY UPDATE {}", identity.CharacterGUID, identity.Zeny,
        identity.IsHairShared == true ? identity.HairStyle : 0, identity.IsHairShared == true ? identity.HairColor : 0, identity.SpriteJobID,
        identity.IsPecoMountLookEnabled == true ? 1 : 0, identity.IsAutolootEnabled == true ? 1 : 0, identity.IsWarcraftHPRegen == true ? 0 : 1,
        identity.IsFiveSecondRuleSPRegen == true ? 1 : 0, identity.HiddenLookMask, updateClause);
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
    // identity's save may be long after, and an identity reset has no save of the old one's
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
    // The job picked, while it's one the character has been and has a sprite in its gender (a gender change may leave it without one); else the job of
    // the slot in use.  A picked job is shown whatever slot is in use, one with no identity yet too
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->SpriteJobID >= 0 && identity->JobHistoryJobIDs.find(uint16(identity->SpriteJobID)) != identity->JobHistoryJobIDs.end())
    {
        ROWOWJob const* spriteJob = GetJob(uint16(identity->SpriteJobID));
        if (HasJobIllusion(spriteJob, ROWOWGetOwnGender(player) == GENDER_MALE) == true)
            return spriteJob;
    }
    return identity->Exists == true ? GetJob(identity->JobID) : nullptr;
}

std::string ROWOWMod::GetIdentityLookJobKey(Player* player)
{
    ROWOWJob const* job = GetIdentityLookJob(player);
    return job != nullptr ? job->IllusionJobKey : std::string();
}

uint32 ROWOWMod::GetIdentityLookIllusionSpellID(Player* player, bool isRiding)
{
    // The look's job in the character's gender: riding its Peco, the job's mounted body (R9.5; the converter's job key with "_riding") when the job
    // shown has one (a Knight shown as a Swordman rides unseen: the Swordman on foot)
    ROWOWJob const* job = GetIdentityLookJob(player);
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
        if (identity->IsInForm == false && identity->IsPageShown == true)
            SendRagnarokPageToClient(player);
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

bool ROWOWMod::SetHiddenLooks(Player* player, uint8 hiddenLookMask)
{
    // The equipment window's hide buttons (.ro hidelook, Nathan 2026-11-18): the visual slots whose items aren't drawn on the sprite, as WoW's Show Helm
    // hides a helm (RefreshIllusionHeadgear, RefreshIllusionGarment, RefreshIllusionHatEffects), for everyone.  The character's own choice, shared by
    // its save slots as autoloot is
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false || HasAnyIdentity(player, *identity) == false)
        return false;
    if (hiddenLookMask != identity->HiddenLookMask)
    {
        identity->HiddenLookMask = hiddenLookMask;
        // Its row is there once an identity has been saved (every save writes it too); MW-DEV chunk R2's fix batch: else made now (SaveIdentityCharacterColumns)
        SaveIdentityCharacterColumns(*identity, "`hidden_looks` = VALUES(`hidden_looks`)"); // MW-DEV R2 fix batch (R2-REVIEW S1): an upsert
        RefreshIllusionDisplay(player);
    }
    SendHiddenLooksToClient(player);
    return true;
}

bool ROWOWMod::IsLookHidden(Player* player, uint32 equipPositions)
{
    static std::pair<uint32, uint8> const HiddenLookBitsByPosition[] =
    {
        { ROWOW_EQUIP_POSITION_HEAD_TOP, ROWOW_HIDDEN_LOOK_HEAD_TOP }, { ROWOW_EQUIP_POSITION_HEAD_MID, ROWOW_HIDDEN_LOOK_HEAD_MID },
        { ROWOW_EQUIP_POSITION_HEAD_LOW, ROWOW_HIDDEN_LOOK_HEAD_LOW }, { ROWOW_EQUIP_POSITION_GARMENT, ROWOW_HIDDEN_LOOK_GARMENT },
        { ROWOW_EQUIP_POSITION_COSTUME_HEAD_TOP, ROWOW_HIDDEN_LOOK_COSTUME_HEAD_TOP }, { ROWOW_EQUIP_POSITION_COSTUME_HEAD_MID, ROWOW_HIDDEN_LOOK_COSTUME_HEAD_MID },
        { ROWOW_EQUIP_POSITION_COSTUME_HEAD_LOW, ROWOW_HIDDEN_LOOK_COSTUME_HEAD_LOW }, { ROWOW_EQUIP_POSITION_COSTUME_GARMENT, ROWOW_HIDDEN_LOOK_COSTUME_GARMENT },
    };
    uint8 hiddenLookMask = GetIdentity(player)->HiddenLookMask;
    if (hiddenLookMask == 0)
        return false;
    // An item taking several slots (a helm over the upper and middle headgear) is hidden by any of them, as the window shows it in each
    for (auto const& [position, hiddenLookBit] : HiddenLookBitsByPosition)
        if ((equipPositions & position) != 0 && (hiddenLookMask & hiddenLookBit) != 0)
            return true;
    return false;
}

void ROWOWMod::SendHiddenLooksToClient(Player* player)
{
    // ROWOWLOOKHIDE: "<the hidden visual slots, ROWOW_HIDDEN_LOOK_* bits>", for the equipment window's hide buttons.  Sent with ROWOWSPRITE, and
    // whenever it changes
    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_ADDON, nullptr, nullptr, fmt::format("ROWOWLOOKHIDE\t{}", GetIdentity(player)->HiddenLookMask));
    player->SendDirectMessage(&data);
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
        std::string jobName = GetJob(jobID)->Name;
        std::replace(jobName.begin(), jobName.end(), '_', ' ');
        addonMessage += fmt::format("\t{}:{}", jobID, jobName);
    }
    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_ADDON, nullptr, nullptr, addonMessage);
    player->SendDirectMessage(&data);
    SendHiddenLooksToClient(player);
}

void ROWOWMod::LoadIdentityRows(Player* player, ROWOWIdentity& slotIdentity)
{
    // The identity of the slot picked, keyed by its ID.  Its zeny is the slots' shared zeny (LoadIdentityCharacter, LoadIdentitySummaries), not its row's
    ROWOWIdentity* identity = &slotIdentity;
    uint32 guid = identity->IdentityID;
    // MW-DEV stage 10 chunk 10.3: the Ragnarok class it is linked to, and its record compared with it by the player's own next update (the drift guard:
    // a load can be lazy, on another thread, where the class set is not to be touched; ROWOW_ClassHandler.cpp CheckClassProgressAtLoad)
    identity->ClassID = GetIdentityClassID(player, guid);
    if (identity->ClassID != 0)
        GetClassLinks(player)->IsCheckPending = true;
    // MW-DEV chunk W3a (review M1): its marker and the character's, read before the row (a reset deletes the row but keeps the marker, and a new identity
    // made on the reused ID must not swap either)
    ReadCarriedSetCutMarkers(player, *identity);
    QueryResult result = CharacterDatabase.Query("SELECT `job`, `base_level`, `base_exp`, `job_level`, `job_exp`, `status_points`, `skill_points`, `str`, `agi`, `vit`, `int`, `dex`, `luk`, "
        "`hp`, `sp`, `zeny`, `save_map`, `save_x`, `save_y`, `save_z`, `save_o`, `last_map`, `last_x`, `last_y`, `last_z`, `last_o`, `return_map`, `return_x`, `return_y`, "
        "`return_z`, `return_o`, `hair_style`, `hair_color`, `in_form`, `option`, `fame`, `carried_set` FROM `mod_rowow_identity` WHERE `guid` = {}", guid);
    if (!result)
    {
        // A new identity shares its account's variables: a # variable set before its first save must not rewrite them from an empty set
        LoadIdentityScriptVariables(player, *identity);
        ActivateIdentityEquipment(player, *identity); // None worn: a slot's before it is put away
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
    identity->CarriedSet = fields[36].Get<uint8>();
    if (identity->IsCarriedSetCut == true)
    {
        // MW-DEV chunk W3a: the column is a record, written back unchanged by its saves; in memory no set is apart and none is put away
        identity->RecordedCarriedSet = identity->CarriedSet;
        identity->CarriedSet = ROWOW_CARRIED_SET_NONE;
    }
    identity->SavedCarriedSet = identity->CarriedSet;
    // MW-DEV chunk W1 (T127): saved with the form's set in the stock slots, the core's freeze starts with this load (IsROSetInCarriedSlots); the client's
    // flag is told by the player's next update (SendCarriedFreezeChange)
    identity->IsCarriedFreezeMessagePending = identity->CarriedSet == ROWOW_CARRIED_SET_RO;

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
    if (identity->IsCarriedSetCut == false) // MW-DEV chunk W3a: a cut identity's put away rows are a record
        LoadIdentityStowedItems(player, *identity);
    LoadIdentityMemo(player, *identity);
    LoadIdentityReturnTether(*identity);
    LoadIdentityQuests(player, *identity);
    LoadIdentityPet(player, *identity);
    LoadIdentityFollowers(player, *identity);
    // Its worn equipment: its world equipment set in use (the slot's before it put away), after the put away carried set, which the old rows' items
    // may be in (ROWOW_WorldEquipment.cpp)
    ActivateIdentityEquipment(player, *identity);
    PCCalcSkillTree(*identity);
    identity->AreRowsLoaded = true; // MW-DEV chunk R1 batch 2 (N4): its values are in memory now
}

void ROWOWMod::DeleteCharacterIdentityRows(ObjectGuid::LowType guid, CharacterDatabaseTransaction trans)
{
    // Every identity of the character, the slots and their shared zeny.  MW-DEV chunk R2 (R2-PLAN B1): GetCharacterIdentityIDs with the cut markers: its
    // GUID (slot 1's), its save slot rows', its links' and its placement rows' (one a GM unlinked is named nowhere else, MW-DEV R1), and every identity
    // the carried-set cut marked as the character's (MW-DEV W3a: so its pending set, record rows and marker go too).  The rows of the tables beside
    // them go below (a character delete: not a slot "write")
    std::vector<ObjectGuid::LowType> identityIDs = GetCharacterIdentityIDs(guid, true);
    for (ObjectGuid::LowType identityID : identityIDs)
        DeleteIdentityRows(identityID, guid, true, trans);
    trans->Append("DELETE FROM `mod_rowow_class_identity` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_placement` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_slot` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_character` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_job_history` WHERE `guid` = {}", guid);
    DeleteWorldIdentityRows(guid, trans);
}

void ROWOWMod::DeleteIdentityRows(ObjectGuid::LowType guid, ObjectGuid::LowType characterGUID, bool isCharacterDeleted, CharacterDatabaseTransaction trans)
{
    // What makes the identity, in tables of the character (its pet's row is the egg's: see OnPlayerDeleteFromDB).  The put away carried set's items
    // go with their rows: a deleted character's are gone already (owned by it), and a reset's are the identity's (the character's own are back on it)
    // MW-DEV chunk W3a (research 19 section 3.5, X3): a cut identity's put away rows are a record that may name items traded, mailed or given back to
    // the character since, so they never delete an item.  Its set is its pending rows: their items go by the rows' own item guids, only those still
    // the character's.  A reset (the ID is used again) keeps the record rows and the marker, so the new identity is cut too and never swaps; a deleted
    // character's go with it, so a later identity given the ID never meets them.  Markers are written only at a start and deleted only here, so the
    // query at this append cannot race one
    if (IsIdentityCarriedSetCut(guid) == true)
    {
        trans->Append("DELETE `instance` FROM `item_instance` `instance` JOIN `mod_rowow_identity_carried_pending` `pending` ON `pending`.`item` = `instance`.`guid` "
            "WHERE `pending`.`identity` = {} AND `instance`.`owner_guid` = {}", guid, characterGUID);
        trans->Append("DELETE FROM `mod_rowow_identity_carried_pending` WHERE `identity` = {}", guid);
        if (isCharacterDeleted == true)
        {
            trans->Append("DELETE FROM `mod_rowow_identity_stowed_item` WHERE `guid` = {}", guid); // Rows only: never their items (above)
            trans->Append("DELETE FROM `mod_rowow_identity_carried_migration` WHERE `identity` = {}", guid);
        }
    }
    else
    {
        trans->Append("DELETE `instance` FROM `item_instance` `instance` JOIN `mod_rowow_identity_stowed_item` `stowed` ON `stowed`.`item_guid` = `instance`.`guid` WHERE `stowed`.`guid` = {}", guid);
        trans->Append("DELETE FROM `mod_rowow_identity_stowed_item` WHERE `guid` = {}", guid);
    }
    trans->Append("DELETE FROM `mod_rowow_identity` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_action` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_equipment` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_skill` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_variable` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_status` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_cart` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_memo` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_tether` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_identity_quest` WHERE `guid` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_homunculus` WHERE `CharacterGUID` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_mercenary` WHERE `CharacterGUID` = {}", guid);
    trans->Append("DELETE FROM `mod_rowow_mercenary_owner` WHERE `CharacterGUID` = {}", guid);
    ClearIdentityFamily(guid, trans); // Its partner, child and parents (mod_rowow_identity_family), and their links to it (ROWOW_Family.cpp)
}

void ROWOWMod::SaveIdentity(Player* player, CharacterDatabaseTransaction trans, bool isInventorySaved)
{
    ROWOWIdentity* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (identity == nullptr || identity->Exists == false)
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

    // Which carried set is on the character goes with the bags' rows: a save of the money alone keeps the one last saved with them
    if (isInventorySaved == true)
        identity->SavedCarriedSet = identity->CarriedSet;

    // The identity's rows are its own (keyed by its ID); the zeny goes to the character's row, which the other identities share
    uint32 guid = identity->IdentityID;
    // ... with the head, the job sprite picked and the options, which they share too.  MW-DEV chunk R2 (D527, K9): never the slot picked: an upsert of
    // every other column, so an old row keeps its slot byte for byte and a first row takes the column's default (1).  Only the page's picker (.ro slot:
    // SelectIdentitySlot's rows; .ro slotname) writes the slot tables until R3 removes them
    trans->Append("INSERT INTO `mod_rowow_identity_character` (`guid`, `zeny`, `hair_style`, `hair_color`, `sprite_job`, `peco_mount_look`, `autoloot`, `hp_regen_type`, `sp_regen_rule`, "
        "`hidden_looks`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}) ON DUPLICATE KEY UPDATE `zeny` = VALUES(`zeny`), `hair_style` = VALUES(`hair_style`), `hair_color` = "
        "VALUES(`hair_color`), `sprite_job` = VALUES(`sprite_job`), `peco_mount_look` = VALUES(`peco_mount_look`), `autoloot` = VALUES(`autoloot`), `hp_regen_type` = "
        "VALUES(`hp_regen_type`), `sp_regen_rule` = VALUES(`sp_regen_rule`), `hidden_looks` = VALUES(`hidden_looks`)",
        player->GetGUID().GetCounter(), identity->Zeny, identity->HairStyle, identity->HairColor, identity->SpriteJobID, identity->IsPecoMountLookEnabled == true ? 1 : 0,
        identity->IsAutolootEnabled == true ? 1 : 0, identity->IsWarcraftHPRegen == true ? 0 : 1, identity->IsFiveSecondRuleSPRegen == true ? 1 : 0, identity->HiddenLookMask);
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
        identity->IsCarriedSetCut == true ? identity->RecordedCarriedSet : identity->SavedCarriedSet, // MW-DEV W3a: a cut identity's column is a record, kept
        uint32(GameTime::GetGameTime().count()));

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
    if (isInventorySaved == true) // The cart and the put away carried set hold what left the bags: their rows go with theirs
    {
        SaveIdentityCart(player, *identity, trans);
        SaveIdentityStowedItems(player, *identity, trans);
    }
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
    if (spellInfo->Id == ROWOW_SPELL_AUTO_ATTACK)
        return true;
    if (IsROCompanionPetSpell(spellInfo) == true)
        return true;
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
    // (RO_ITEM_COMPANION_PET_SELL_PRICE_IN_ZENY, Nathan 2026-11-27), so they sell where RO items do
    if (IsROItemTemplate(itemTemplateID) == true)
        return true;
    if (MWWorlds::GetItemWorld(itemTemplateID) != MW_WORLD_MIDGARD)
        return false;
    return IsROCompanionPetCarrier(sObjectMgr->GetItemTemplate(itemTemplateID));
}

void ROWOWMod::EnterROForm(Player* player)
{
    if (IsEnabled == false || player == nullptr)
        return;
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->IsInForm == true)
        return;
    // MW-DEV stage 10 chunk 10.2 (T24): the character's own values (level, experience, money, health, powers, power type) are the core's: it takes
    // them from the unit here, once, before anything of the identity changes, and refuses the form while another world's is on, during a transfer
    // to another world, or off a Ragnarok map (a form that must end at once loses the character's action bar)
    player->InterruptNonMeleeSpells(false);
    if (player->BeginGameForm(MW_WORLD_MIDGARD) == false)
        return;
    identity->IsViewingROSet = false; // The carried set below is the form's now in any case

    // An arrival with no identity makes one (the Ragnarok page makes them, but a GM's teleport may come first).  The start items are given once the
    // character is in the world
    bool isNewIdentity = identity->Exists == false;
    if (isNewIdentity == true)
    {
        InitNewIdentity(*identity);
        identity->IsNewIdentityPending = true;
        RecordJobHistory(player, *identity, identity->JobID);
        SendSpriteJobsToClient(player);
        ReportClassProgress(player, *identity); // MW-DEV stage 10 chunk 10.3: a Ragnarok class's identity made again (a reset): its record follows
    }

    // The world travel spell's way back on the form's action bars is World Return (identities from before it had the travel spell itself, and since R4
    // one the player dragged from the form's book: both make the same trip, so the swap is meant)
    for (auto& actionByButton : identity->ActionsByButton)
    {
        if (actionByButton.second == ROWOW_SPELL_WORLD_TRAVEL)
        {
            actionByButton.second = ROWOW_SPELL_WORLD_RETURN;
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

    // The form's carried set on the character, the character's own put away, before anything reads the RO equipment in it
    UpdateCarriedSet(player, *identity);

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
    // A safety net for an arrival that didn't come through OnPlayerSendInitialPacketsBeforeAddToMap
    ROWOWIdentity* identity = GetIdentity(player);
    bool isROMap = IsROMap(player->GetMapId());
    // (MW-DEV stage 10 chunk 10.2: nor under the core's hold, the forced leave on this map before a transfer to another world, which goes on to
    // the departure below)
    if (isROMap == true && identity->IsInForm == false && identity->IsLeavingForReset == false && player->IsGameFormHeld() == false)
    {
        EnterROForm(player);
        if (identity->IsInForm == true)
            return;
        // MW-DEV stage 10 chunk 10.11's fix batch (N3): the core refused the form (Player::BeginGameForm: the Primary is no Midgard class, as for a
        // character saved in the form before chunk 10.11, or one whose border switch could not run).  The character stays itself, so it goes on below as
        // one saved in the form off the RO world: its own carried set back on it (the form's set in the stock slots would freeze its inventory and
        // refuse every class switch, the arrival repair's too) and the form's leftovers off.  The core's arrival repair (Player::_UpdateBorderArrival)
        // then seats a Midgard class and enters the form (EnterGameFormNow)
        LOG_INFO("module.ROWOW", "CompleteROFormChange: {} on RO map {}: the form waits for the core (its class set); the character's own carried set is on it until then",
            player->GetName(), player->GetMapId());
    }
    if (isROMap == false && identity->IsInForm == true)
    {
        LeaveROForm(player);
        return;
    }
    // Saved in the form but logging in out of the RO world (the server stopped before the character left it): its own carried set back on it
    UpdateCarriedSet(player, *identity);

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

            // A new identity gets its general bags, then the start items in the bags and worn in their RO equipment positions, and is saved
            // with them
            if (identity->IsNewIdentityPending == true)
            {
                GiveNewIdentityStartItems(player, *identity);
                RefreshROFormValues(player, *identity); // The start weapon and armor count from now
                player->SaveToDB(false, false);
            }

            ROWOWJob const* job = GetJob(identity->JobID);
            ChatHandler(player->GetSession()).PSendSysMessage("You are a Ragnarok Online {}, base level {} and job level {}.", job != nullptr ? job->Name : "?",
                identity->BaseLevel, identity->JobLevel);

            // The Midgard achievements of an identity already past their levels (any save slot's)
            CheckMidgardAchievements(player);

            // The statuses kept from the last time in the RO world (RO's login), once the character's own buffs are gone
            RestoreStatusChanges(player, *identity);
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
    // first arrival: past any maximum, which EnterROForm holds them under (0 HP would be a death)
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
    identity.ActionsByButton[1] = ROWOW_SPELL_WORLD_RETURN;
    identity.AreActionsChanged = true;
    identity.ItemGUIDsByEquipPosition.clear();
    identity.IsEquipmentChanged = true;
    identity.SkillLevelsByID.clear();
    identity.AreSkillsChanged = true;
    identity.Variables.Clear();
    identity.SavedStatusChanges.clear();
    identity.AreStatusChangesChanged = true;
    identity.CartItems.fill(ROWOWCartItem());
    identity.CartNum = 0;
    identity.CartWeight = 0;
    identity.AreCartItemsChanged = true;
    identity.MemoPoints.fill(ROWOWMemoPoint());
    identity.AreMemoPointsChanged = true;
    identity.Quests.clear();
    identity.AreQuestsChanged = true;
    identity.Option = 0;
}

void ROWOWMod::GiveNewIdentityStartItems(Player* player, ROWOWIdentity& identity)
{
    // Into the form's carried set, which is on the character (the arrival's, or the Ragnarok page's): the general bags, then the start items, each
    // worn in its RO equipment position.  Once
    if (identity.IsNewIdentityPending == false || IsROSetCarried(player) == false)
        return;
    GiveStartBags(player);
    // The new identity's own world equipment set, for what it starts wearing (an empty one: a reset destroyed the old)
    ActivateIdentityEquipment(player, identity);
    for (ROWOWStartItem const& startItem : StartItems)
    {
        Item* item = nullptr;
        GiveStartItemOrMail(player, startItem.ItemTemplateID, startItem.Amount, &item);
        if (item == nullptr || startItem.EquipPosition == 0) // One sent by mail isn't worn
            continue;
        uint8 slot = GetWornSlot(startItem.EquipPosition);
        InventoryResult result = player->WearWorldEquipmentItem(ROWOW_MAP_WORLD, slot, item);
        if (result == EQUIP_ERR_OK)
            identity.ItemGUIDsByEquipPosition[startItem.EquipPosition] = item->GetGUID().GetCounter();
        else
            LOG_ERROR("module.ROWOW", "GiveNewIdentityStartItems: {}'s start item {} couldn't be worn in slot {} ({}): it stays in the bags", player->GetName(),
                item->GetEntry(), slot, uint32(result));
    }
    identity.IsEquipmentChanged = true;
    identity.IsNewIdentityPending = false;
}

void ROWOWMod::GiveStartItemOrMail(Player* player, uint32 itemTemplateID, uint32 amount, Item** itemOut)
{
    // Into the bags, or with no room, by mail (the mail is the character's, taken out of the form)
    Item* item = nullptr;
    ItemPosCountVec itemDestination;
    if (player->CanStoreNewItem(NULL_BAG, NULL_SLOT, itemDestination, itemTemplateID, amount) == EQUIP_ERR_OK)
    {
        item = player->StoreNewItem(itemDestination, itemTemplateID, true);
        if (item != nullptr)
            SendNewROItem(player, item, amount);
    }
    if (itemOut != nullptr)
        *itemOut = item;
    if (item != nullptr)
        return;
    CharacterDatabaseTransaction mailTrans = CharacterDatabase.BeginTransaction();
    MailDraft draft("Ragnarok Online", "Your bags were too full for this, so it was sent to you here.");
    if (Item* mailItem = Item::CreateItem(itemTemplateID, amount, player))
    {
        mailItem->SaveToDB(mailTrans);
        draft.AddItem(mailItem);
    }
    draft.SendMailTo(mailTrans, MailReceiver(player), MailSender(MAIL_NORMAL, 0, MAIL_STATIONERY_GM));
    CharacterDatabase.CommitTransaction(mailTrans);
}

void ROWOWMod::GiveStartBags(Player* player)
{
    // RO has 100 inventory entries of up to 30,000, a new Warcraft character a 16 slot backpack, so a new identity is given a few general bags
    // (Nathan 2026-11-02).  Each goes in an empty bag slot; once those are taken, into the bags, and with no room there, by mail
    if (StartBagItemTemplateID == 0)
        return;
    for (uint32 bagIndex = 0; bagIndex < ROWOW_START_BAG_COUNT; bagIndex++)
    {
        uint16 equipDestination = 0;
        if (player->CanEquipNewItem(NULL_SLOT, equipDestination, StartBagItemTemplateID, false) == EQUIP_ERR_OK)
        {
            if (Item* bag = player->EquipNewItem(equipDestination, StartBagItemTemplateID, true))
            {
                SendNewROItem(player, bag, 1);
                continue;
            }
        }
        GiveStartItemOrMail(player, StartBagItemTemplateID, 1, nullptr);
    }
}

void ROWOWMod::UpdateCarriedSet(Player* player, ROWOWIdentity& identity)
{
    // The character and its RO identity each have their own carried set: the backpack, the bag slots and the bags' items (the worn equipment, keyring,
    // currencies, bank and buyback stay the character's).  The side the character is on has its set on it, and the other is put away (StowedItems),
    // each item as it is with its place, and comes back to it (Nathan 2026-11-02).  A new identity's set starts empty, and the arrival gives the start
    // bags and items.  The changed rows (the bags', the items', the put away set's and carried_set) are written only by a save of the inventory, in its
    // transaction (SaveIdentityStowedItems), so whenever the server stops the database has each item in exactly one place.  Runs where the form
    // changes: the world thread (a login, a map change, a command), with the maps idle
    // The form's set is also on the character while the Ragnarok page shows it (IsViewingROSet)
    // MW-DEV chunk W3a (research 19 section 3.4: the cut and the swap are never both on): a character with any identity cut swaps nothing, for any of its
    // identities.  A cut identity's set waits in the pending table, its record rows still hold items' guids in the put away table's key (an item stowed
    // again would clash with them and fail the save), and no set is moved, mailed or set apart (TakeCarriedSet, PutCarriedSet, MailCarriedItems)
    if (identity.IsCarriedSetCut == true || identity.IsCharacterCarriedSetCut == true)
        return;
    uint8 carriedSet = (identity.IsInForm == true || identity.IsViewingROSet == true) ? ROWOW_CARRIED_SET_RO : ROWOW_CARRIED_SET_WOW;
    if (identity.CarriedSet == carriedSet || (identity.CarriedSet == ROWOW_CARRIED_SET_NONE && carriedSet == ROWOW_CARRIED_SET_WOW))
        return;
    // MW-DEV chunk W3a (review M1): memory is not the only gate.  With markers in the database, ask it before any item moves: the character's markers (an
    // identity whose flags were lost), and the record rows of every cut identity against what would be stowed (an item traded from a cut character)
    if (HasCarriedSetCutMarkers() == true)
    {
        if (IsCharacterCarriedSetCut(player->GetGUID().GetCounter()) == true)
        {
            LOG_ERROR("module.ROWOW", "Carried set of {} ({}): identity {} had no cut flag in memory but the character has a carried-set cut marker: no set is swapped",
                player->GetName(), player->GetGUID().GetCounter(), identity.IdentityID);
            identity.IsCharacterCarriedSetCut = true; // (Not IsCarriedSetCut: its column was loaded as a live value, and is written back as it was)
            return;
        }
        if (uint32 recordItemID = GetCarriedItemInCutRecord(player))
        {
            LOG_ERROR("module.ROWOW", "Carried set of {} ({}): identity {}: item {} in the bags is named by a cut identity's record row, so no set is swapped (it "
                "would clash with that row's key at the save)", player->GetName(), player->GetGUID().GetCounter(), identity.IdentityID, recordItemID);
            // Review S8: the player is told, naming the item (a GM sees the count in .ro carried check)
            std::string itemName = Acore::StringFormat("item {}", recordItemID);
            if (Item* recordItem = player->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(recordItemID)))
                itemName = recordItem->GetTemplate()->Name1;
            ChatHandler(player->GetSession()).PSendSysMessage("Your Ragnarok Online bags cannot be swapped while you carry {}: it came from a character whose carried "
                "set has been moved to the new class inventories. Ask a Game Master.", itemName);
            return;
        }
    }

    // Nothing in the bags may be in use as they change (the form change already stopped casts): a trade offering them, the loot of one being opened
    if (player->GetTradeData() != nullptr)
        player->TradeCancel(true);
    if (ObjectGuid lootGUID = player->GetLootGUID())
        player->GetSession()->DoLootRelease(lootGUID);

    std::vector<ROWOWStowedItem> takenItems = TakeCarriedSet(player);
    std::vector<Item*> unplacedItems;
    if (identity.CarriedSet == ROWOW_CARRIED_SET_NONE && identity.IsNewIdentityPending == false)
    {
        // An identity from before the sets were apart, its RO items (the converter's RO item range, its bags with them) mixed in with the character's.
        // The character's things become its set, each in its place (one that was in an RO bag where there's room), and are put away; the RO things
        // become the form's set, each in its place, the RO bags in the bag slots.  None is put away yet, but any that were go in too, so none is lost
        takenItems.insert(takenItems.end(), identity.StowedItems.begin(), identity.StowedItems.end());
        identity.StowedItems.clear();
        std::vector<ROWOWStowedItem> characterItems;
        std::vector<ROWOWStowedItem> identityItems;
        for (ROWOWStowedItem takenItem : takenItems)
        {
            uint32 itemTemplateID = takenItem.StowedItem->GetEntry();
            if (MWWorlds::GetItemWorld(itemTemplateID) != MW_WORLD_MIDGARD)
            {
                characterItems.push_back(takenItem);
                continue;
            }
            if (takenItem.StowedItem->ToBag() != nullptr && IsCarriedBagSlot(takenItem.Bag, takenItem.Slot) == false)
                takenItem.Slot = NULL_SLOT; // An RO bag given while the bag slots were full goes in one now
            identityItems.push_back(takenItem);
        }
        std::vector<Item*> unplacedCharacterItems = PutCarriedSet(player, characterItems, false);
        identity.StowedItems = TakeCarriedSet(player);
        unplacedItems = PutCarriedSet(player, identityItems, true);
        // The character's things its own set has no room for stay with the form's rather than leave the bags
        PutCarriedItemsAnywhere(player, unplacedCharacterItems, false, unplacedItems);
        LOG_INFO("module.ROWOW", "Carried set of {}: set apart, {} of the character's things put away and {} of the identity's in the bags ({} of the character's stay with them)",
            player->GetName(), identity.StowedItems.size(), identityItems.size(), unplacedCharacterItems.size());
    }
    else
    {
        unplacedItems = PutCarriedSet(player, identity.StowedItems, false);
        identity.StowedItems = takenItems;
    }
    // Only a set saved wrong (or a mixed one too full) leaves anything with no room
    MailCarriedItems(player, unplacedItems);
    // MW-DEV chunk W1 (TODO T127): the core's freeze follows the set in the stock slots (IsROSetInCarriedSlots below); the client's flag is told now, or
    // at the player's next update when the character isn't in the world (an arrival's hook runs before it's on the map)
    bool isFreezeChanged = identity.CarriedSet == ROWOW_CARRIED_SET_RO || carriedSet == ROWOW_CARRIED_SET_RO;
    identity.CarriedSet = carriedSet;
    identity.AreStowedItemsChanged = true;
    if (isFreezeChanged == true)
    {
        identity.IsCarriedFreezeMessagePending = true;
        SendCarriedFreezeChange(player, identity);
    }
}

bool ROWOWMod::IsROSetCarried(Player* player) const
{
    ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    return identity != nullptr && (identity->IsInForm == true || identity->IsViewingROSet == true) && identity->CarriedSet == ROWOW_CARRIED_SET_RO;
}

namespace
{
    // MW-DEV chunk W1 (MWDevNotes research 19 section 5, D581; TODO T127, T143 c): the test the core asks (Player::AreCarriedSlotsBorrowed, test 2) for
    // whether the form's carried set is in the stock carried slots: CarriedSet, what is in them, never IsROSetCarried, which also asks the form or the
    // page and is false for a character saved in the form until its arrival has entered the form.  A plain read of the identity in the player's custom
    // data, as IsInROForm: never GetIdentity, which loads (blocking reads, a class link) and must not run from a store's test or in the middle of the
    // core's login load.  So before the identity's first load in a session (the login's arrival hook, OnPlayerSendInitialPacketsBeforeAddToMap, loads it)
    // this answers false: the core's load and the login's 0x547 see no set; the load marks the message (LoadIdentityRows) and the next update sends it.
    // Threads: the caller's, which is the player's own (its map thread, or the world thread at a login, a command or a map change); CarriedSet is
    // written only by UpdateCarriedSet and the load, on the player's own thread too
    bool IsROSetInCarriedSlots(Player* player)
    {
        if (player == nullptr)
            return false;
        ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        return identity != nullptr && identity->IsLoaded == true && identity->CarriedSet == ROWOW_CARRIED_SET_RO;
    }
}

void ROWOWMod::RegisterCarriedSlotsUser()
{
    // At startup (OnAfterConfigLoad, only while the module is enabled), before any session exists: the core's registry is read only after
    Player::RegisterCarriedSlotsUser(&IsROSetInCarriedSlots);
}

void ROWOWMod::SendCarriedFreezeChange(Player* player, ROWOWIdentity& identity)
{
    // The core sends SMSG_MW_INVENTORY (its frozen flag) only once the login's message went and with the character in the world: an arrival's hook
    // (EnterROForm, LeaveROForm) runs before the character is on the map, and a login's load after the login's message, so the flag then waits for the
    // player's next update (ROWOW_ItemScripts.cpp OnPlayerUpdate).  The player's own thread
    if (identity.IsCarriedFreezeMessagePending == false || player->IsInWorld() == false || player->GetSession() == nullptr ||
        player->GetSession()->PlayerLoading() == true || player->GetSession()->PlayerLogout() == true)
        return;
    identity.IsCarriedFreezeMessagePending = false;
    player->OnCarriedFreezeChanged();
}

bool ROWOWMod::IsStartBagMoveRefused(Player* player, uint8 sourceBag, uint8 sourceSlot, uint8 destinationBag, uint8 destinationSlot) const
{
    // The form's Adventurer's Bags can't be taken off, in the RO world or on the Ragnarok page (Nathan 2026-11-04): one only changes places with another
    // bag slot.  A move puts each of its two places' items in the other, so a bag slot holding one may only meet another bag slot (a destroy, or a move to
    // anywhere in the bags, has no bag slot on its other side)
    if (StartBagItemTemplateID == 0 || IsROSetCarried(player) == false)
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

void ROWOWMod::StartViewingROSet(Player* player)
{
    // The Ragnarok page is shown (.ro view 1): the form's carried set on the character, so the page's equipment slots and the bags are the identity's.
    // Not in combat or dead (the character's own bags are what it fights with), nor while an item is in use (a trade, a loot window)
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false || identity->IsInForm == true)
        return;
    if (identity->Exists == false)
    {
        SendRagnarokPageToClient(player);
        return;
    }
    char const* blockedText = nullptr;
    if (player->IsInCombat() == true)
        blockedText = "You can't open your Ragnarok Online character's bags in combat.";
    else if (player->IsAlive() == false)
        blockedText = "You can't open your Ragnarok Online character's bags while dead.";
    else if (player->IsBeingTeleported() == true || player->GetTradeData() != nullptr || player->GetLootGUID() || player->IsNonMeleeSpellCast(false) == true)
        blockedText = "You can't open your Ragnarok Online character's bags right now.";
    if (blockedText != nullptr)
    {
        SendRagnarokPageToClient(player, blockedText);
        return;
    }
    if (identity->IsViewingROSet == false)
    {
        identity->IsViewingROSet = true;
        UpdateCarriedSet(player, *identity);
    }
    UpdatePageAreaName(*identity);
    SendRagnarokPageToClient(player);
    SendEquipmentToClient(player, *identity, true);
    SendItemCardsToClient(player, *identity, true);
    SendHairToClient(player);
}

void ROWOWMod::StopViewingROSet(Player* player)
{
    // The page is closed (.ro view 0), or the character does something its own set is for (CanPacketReceive's list, combat, a teleport, death, logging
    // out): its own carried set back on it, the form's put away
    ROWOWIdentity* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (identity == nullptr || identity->IsViewingROSet == false)
        return;
    identity->IsViewingROSet = false;
    UpdateCarriedSet(player, *identity);
    SendRagnarokPageToClient(player);
}

void ROWOWMod::SendRagnarokPageToClient(Player* player, char const* blockedText)
{
    // ROWOWPAGE: "N" with no identity yet in any save slot (the page then has the hair picked), "M<tab><hair style><tab><hair color>" with none in the
    // slot in use but one in another (a new one here has their head: no hair to pick), "B<tab><why>" when the bags can't be opened now, else "V" (its carried set is on the character) or "C" (put
    // away), then "<tab><illusion job key of the job sprite shown: GetIdentityLookJob><tab><job name><tab><base level><tab><job level><tab><zeny><tab><base exp><tab><HP><tab><SP><tab><STR>,<AGI>,
    // <VIT>,<INT>,<DEX>,<LUK><tab><area>" (the HP and SP as saved: past any maximum for a new identity, which is full).  The save slots' list comes first
    ROWOWIdentity* identity = GetIdentity(player);
    SendIdentitySlotsToClient(player);
    std::string addonMessage;
    if (identity->Exists == false && HasOtherIdentity(player, *identity) == true)
        addonMessage = fmt::format("ROWOWPAGE\tM\t{}\t{}", identity->HairStyle, identity->HairColor);
    else if (identity->Exists == false)
        addonMessage = "ROWOWPAGE\tN";
    else if (blockedText != nullptr)
        addonMessage = fmt::format("ROWOWPAGE\tB\t{}", blockedText);
    else
    {
        ROWOWJob const* job = GetJob(identity->JobID);
        std::string lookJobKey = GetOutfitIllusionJobKey(player); // An outfit on is the body shown, the picture's too
        if (lookJobKey.empty() == true)
            lookJobKey = GetIdentityLookJobKey(player);
        addonMessage = fmt::format("ROWOWPAGE\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{},{},{},{},{},{}\t{}", identity->IsViewingROSet == true ? "V" : "C",
            lookJobKey, job != nullptr ? job->Name : "?", identity->BaseLevel, identity->JobLevel, identity->Zeny, identity->BaseExp,
            identity->HP, identity->SP, identity->Stats[0], identity->Stats[1], identity->Stats[2], identity->Stats[3], identity->Stats[4], identity->Stats[5],
            identity->PageAreaName);
    }
    SendFamilyToClient(player); // The slot's family (ROWOW_Family.cpp), which the page shows under the character
    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_ADDON, nullptr, nullptr, addonMessage);
    player->SendDirectMessage(&data);
}

void ROWOWMod::UpdatePageAreaName(ROWOWIdentity& identity) const
{
    // Where the world travel spell takes the identity (where it left the RO world, else its save point: a new one's is the start point), as the area's name.
    // The base map's area lookup may create the map and load its terrain, so only from the world thread (the page's commands), with the maps idle
    ROWOWPosition const& position = identity.LastPosition.IsSet == true ? identity.LastPosition : identity.SavePoint;
    identity.PageAreaName.clear();
    if (position.IsSet == false)
        return;
    uint32 areaID = sMapMgr->GetAreaId(PHASEMASK_NORMAL, position.MapID, position.X, position.Y, position.Z);
    if (AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaID))
        identity.PageAreaName = area->area_name[sWorld->GetDefaultDbcLocale()];
}

bool ROWOWMod::CreateIdentity(Player* player, uint32 hairStyle, uint32 hairColor)
{
    // The Ragnarok page's character creation (.ro create): a new Novice with the hair picked, given its general bags and start items in its carried set
    // (which the page then shows), and saved with them.  It goes into the RO world by the page's Enter button, to the training ground
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false || identity->Exists == true || identity->IsInForm == true || IsROMap(player->GetMapId()) == true)
        return false;
    // One head for every save slot (Nathan 2026-11-09): the hair is picked for the character's first identity only, and one made beside others has theirs
    bool isHairPicked = HasOtherIdentity(player, *identity) == false;
    if (isHairPicked == true && HeadSpellIDsByKey.find(GetHeadKey(hairStyle, hairColor, ROWOWGetOwnGender(player) == GENDER_MALE)) == HeadSpellIDsByKey.end())
        return false;
    if (player->IsInCombat() == true || player->IsAlive() == false || player->IsBeingTeleported() == true)
        return false;
    InitNewIdentity(*identity);
    identity->IsNewIdentityPending = true;
    ReportClassProgress(player, *identity); // MW-DEV stage 10 chunk 10.3: a Ragnarok class's identity made (again): its record follows
    if (isHairPicked == true)
    {
        identity->HairStyle = uint8(hairStyle);
        identity->HairColor = uint8(hairColor);
    }
    RecordJobHistory(player, *identity, identity->JobID);
    identity->IsViewingROSet = true;
    UpdateCarriedSet(player, *identity);
    GiveNewIdentityStartItems(player, *identity);
    player->SaveToDB(false, false);
    UpdatePageAreaName(*identity);
    LOG_INFO("module.ROWOW", "{} made a Ragnarok Online character on the Ragnarok page (hair {} {}, {})", player->GetName(), identity->HairStyle, identity->HairColor,
        isHairPicked == true ? "picked" : "its other save slots'");
    SendSpriteJobsToClient(player);
    SendRagnarokPageToClient(player);
    SendEquipmentToClient(player, *identity, true);
    SendItemCardsToClient(player, *identity, true);
    SendHairToClient(player);
    return true;
}

void ROWOWMod::SendIdentitySlotsToClient(Player* player)
{
    // ROWOWSLOTS: "<slot in use>", then for each slot "<tab><name><tab>E<tab><job name><tab><job level>" with an identity, "<tab><name><tab>N<tab><tab>"
    // with none yet
    // MW-DEV chunk R2 (R2-PLAN A15): a slot's identity as its summary says (the slot in use: the identity itself).  R3 deletes this with the picker
    ROWOWIdentity* identity = GetIdentity(player);
    ROWOWIdentitySummaries const* summaries = GetIdentitySummaries(player);
    std::string addonMessage = fmt::format("ROWOWSLOTS\t{}", identity->Slot);
    for (uint8 slotIndex = 0; slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
    {
        ROWOWIdentitySlot const& identitySlot = identity->Slots[slotIndex];
        bool isInUse = IsIdentitySlotInUse(*identity, slotIndex); // MW-DEV 10.3: a class's identity in no slot may be the one in use
        auto summaryIter = identitySlot.IdentityID != 0 ? summaries->ByID.find(identitySlot.IdentityID) : summaries->ByID.end();
        bool exists = isInUse == true ? identity->Exists : summaryIter != summaries->ByID.end();
        ROWOWJob const* job = exists == true ? GetJob(isInUse == true ? identity->JobID : summaryIter->second.Facts.JobID) : nullptr;
        if (exists == true)
            addonMessage += fmt::format("\t{}\tE\t{}\t{}", identitySlot.Name, job != nullptr ? job->Name : "?", isInUse == true ? identity->JobLevel :
                summaryIter->second.Facts.JobLevel);
        else
            addonMessage += fmt::format("\t{}\tN\t\t", identitySlot.Name);
    }
    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_ADDON, nullptr, nullptr, addonMessage);
    player->SendDirectMessage(&data);
}

char const* ROWOWMod::GetIdentitySlotBlockedText(Player* player, ROWOWIdentity const& identity) const
{
    // Out of the RO world only (the Ragnarok page), with nothing under way that the identity's things or the character's bags are in
    if (identity.IsInForm == true || IsROMap(player->GetMapId()) == true)
        return "You can't change your Ragnarok Online character in the Ragnarok Online world.";
    if (player->IsInCombat() == true)
        return "You can't change your Ragnarok Online character in combat.";
    if (player->IsAlive() == false)
        return "You can't change your Ragnarok Online character while dead.";
    if (player->IsBeingTeleported() == true || player->GetTradeData() != nullptr || player->GetLootGUID() || player->IsNonMeleeSpellCast(false) == true ||
        IsWorldTravelRequested(player) == true || identity.IsLeavingForReset == true)
        return "You can't change your Ragnarok Online character right now.";
    // MW-DEV stage 10 chunk 10.3: nor while an NPC run holds this identity: its own dialog's run (NpcRun), or a run with no player of its own sleeping with
    // this player attached (attachrid), whose context keeps pointers to the identity and its variables.  SleepingNpcRuns is the world update's, and every
    // caller of this is on the world thread
    if (identity.NpcRun != nullptr)
        return "You can't change your Ragnarok Online character while talking to someone.";
    for (std::unique_ptr<ROWOWScriptContext> const& sleepingRun : SleepingNpcRuns)
        if (sleepingRun != nullptr && (sleepingRun->AttachedPlayer == player || sleepingRun->Identity == &identity))
            return "You can't change your Ragnarok Online character right now.";
    return nullptr;
}

bool ROWOWMod::SelectIdentitySlot(Player* player, uint8 slot)
{
    // The page's drop-down (.ro slot): the identity in use is saved with its carried set put away, and the slot's is loaded in its place, its carried
    // set on the character if the page showed the bags.  A slot never picked gets its identity ID (and row) now; with no identity yet the page offers
    // to make one.  World thread, with the maps idle
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false || slot < 1 || slot > ROWOW_IDENTITY_SLOT_COUNT)
        return false;
    if (slot == identity->Slot)
    {
        SendRagnarokPageToClient(player);
        return true;
    }
    // MW-DEV stage 10 chunk 10.3 (research 15 R16): with a Ragnarok class in a slot, the identity in use is that class's; and none is picked while the
    // identity in use is about to follow a class switch (the moment after one, ROWOW_ClassHandler.cpp UpdateClassIdentity)
    if (uint16 classID = GetActiveROClassID(player); classID != 0)
    {
        ChatHandler(player->GetSession()).SendNotification(fmt::format("Your Ragnarok Online character is your {}'s while it is one of your classes.",
            sMWClassMgr->GetClassName(MWClassId(MW_WORLD_MIDGARD, classID))));
        SendRagnarokPageToClient(player);
        return false;
    }
    char const* blockedText = GetIdentitySlotBlockedText(player, *identity);
    if (blockedText == nullptr && GetClassLinks(player)->IsIdentitySelectPending == true)
        blockedText = "You can't change your Ragnarok Online character right now.";
    if (blockedText != nullptr)
    {
        ChatHandler(player->GetSession()).SendNotification(blockedText);
        SendRagnarokPageToClient(player); // The drop-down back on the slot in use
        return false;
    }

    // The slot picked: one never picked gets its identity's ID
    ObjectGuid::LowType guid = player->GetGUID().GetCounter();
    uint8 oldSlot = identity->Slot;
    bool wasPageShown = identity->IsPageShown;
    ROWOWIdentitySlot& newIdentitySlot = identity->Slots[slot - 1];
    if (newIdentitySlot.IdentityID == 0)
        newIdentitySlot.IdentityID = slot == 1 ? guid : ++LastIdentityID;

    // The save's transaction also writes the slots never stored and the slot picked, with what the slots share: the head goes with the character once a
    // slot has had an identity (this one, saved with it, when no row had it yet)
    identity = SwapIdentityInUse(player, newIdentitySlot.IdentityID, slot, [guid, slot](CharacterDatabaseTransaction trans, ROWOWIdentity& oldIdentity)
    {
        for (uint8 slotIndex = 0; slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
        {
            ROWOWIdentitySlot& identitySlot = oldIdentity.Slots[slotIndex];
            if (identitySlot.IdentityID == 0 || identitySlot.IsStored == true)
                continue;
            std::string name = identitySlot.Name;
            CharacterDatabase.EscapeString(name);
            trans->Append("REPLACE INTO `mod_rowow_identity_slot` (`guid`, `slot`, `identity`, `name`) VALUES ({}, {}, {}, '{}')", guid, slotIndex + 1, identitySlot.IdentityID, name);
            identitySlot.IsStored = true;
        }
        bool isHairShared = oldIdentity.IsHairShared == true || (oldIdentity.Exists == true && oldIdentity.HairStyle != 0);
        trans->Append("REPLACE INTO `mod_rowow_identity_character` (`guid`, `slot`, `zeny`, `hair_style`, `hair_color`, `sprite_job`, `peco_mount_look`, `autoloot`, `hp_regen_type`, `sp_regen_rule`, `hidden_looks`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {})",
            guid, slot, oldIdentity.Zeny, isHairShared == true ? oldIdentity.HairStyle : 0, isHairShared == true ? oldIdentity.HairColor : 0, oldIdentity.SpriteJobID,
            oldIdentity.IsPecoMountLookEnabled == true ? 1 : 0, oldIdentity.IsAutolootEnabled == true ? 1 : 0, oldIdentity.IsWarcraftHPRegen == true ? 0 : 1,
            oldIdentity.IsFiveSecondRuleSPRegen == true ? 1 : 0, oldIdentity.HiddenLookMask);
    });
    LOG_INFO("module.ROWOW", "{} changed Ragnarok Online save slot {} for {} ({}, identity {})", player->GetName(), oldSlot, slot,
        identity->Exists == true ? "an identity" : "none yet", identity->IdentityID);

    // On the open page the slot's bags are shown, whatever the last slot had (an empty one has no bags to have been viewing; Nathan 2026-11-09)
    identity->IsPageShown = wasPageShown;
    if (wasPageShown == true)
        StartViewingROSet(player);
    else
        SendRagnarokPageToClient(player);
    SendROStatusToClient(player);
    SendHairToClient(player);
    return true;
}

ROWOWIdentity* ROWOWMod::SwapIdentityInUse(Player* player, ObjectGuid::LowType identityID, uint8 slot, std::function<void(CharacterDatabaseTransaction, ROWOWIdentity&)> const& appendRows)
{
    // MW-DEV stage 10 chunk 10.3: the save slot change's steps, shared with a Ragnarok class's identity (UseClassIdentity).  The form's carried set put
    // away and the character's own back on it.  One from before the sets were apart is set apart first (as the page's bags do), so the next identity's set
    // never meets this one's things
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->Exists == true && identity->CarriedSet == ROWOW_CARRIED_SET_NONE)
    {
        identity->IsViewingROSet = true;
        UpdateCarriedSet(player, *identity);
    }
    identity->IsViewingROSet = false;
    UpdateCarriedSet(player, *identity);

    // The summary of the identity put away, by its ID, in a save slot or not (MW-DEV chunk R2, R2-PLAN A13; before, only a save slot's line was kept):
    // upserted when made, erased when not.  What PickAdoptedClassIdentity reads from memory on the map thread (this save is queued; R1's fix batch)
    ObjectGuid::LowType guid = player->GetGUID().GetCounter();
    UpdateIdentitySummary(player, *identity);
    // A character that never had an identity: the zeny its first one starts with is the slots' from now
    if (identity->IsZenyShared == false)
    {
        identity->Zeny = StartZeny;
        identity->IsZenyShared = true;
    }

    // One transaction saves the character as it is now (this identity's rows, its put away set's and the bags'), the slot picked, and the caller's rows.
    // It's queued (a save can't be committed directly), so the next identity is read from its own rows, which this doesn't write, and gets the account's
    // variables and the zeny from this one
    identity->Slot = slot;
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    player->SaveToDB(trans, false, false);
    appendRows(trans, *identity);
    CharacterDatabase.CommitTransaction(trans);

    // The identity in this one's place, with what the identities share: the head (the identity's own rows keep only a copy), the job history, the job
    // sprite picked and the options
    bool isHairShared = identity->IsHairShared == true || (identity->Exists == true && identity->HairStyle != 0);
    uint8 hairStyle = identity->HairStyle;
    uint8 hairColor = identity->HairColor;
    std::array<ROWOWIdentitySlot, ROWOW_IDENTITY_SLOT_COUNT> slots = identity->Slots;
    ROWOWScriptVariables accountVariables = identity->AccountVariables;
    uint32 zeny = identity->Zeny;
    uint32 mapKey = identity->MapKey;
    std::set<uint16> jobHistoryJobIDs = identity->JobHistoryJobIDs;
    int32 spriteJobID = identity->SpriteJobID;
    bool isPecoMountLookEnabled = identity->IsPecoMountLookEnabled;
    bool isAutolootEnabled = identity->IsAutolootEnabled;
    bool isWarcraftHPRegen = identity->IsWarcraftHPRegen;
    bool isFiveSecondRuleSPRegen = identity->IsFiveSecondRuleSPRegen;
    uint8 hiddenLookMask = identity->HiddenLookMask;
    player->CustomData.Erase("ROWOWIdentity");
    identity = player->CustomData.GetDefault<ROWOWIdentity>("ROWOWIdentity");
    identity->IsLoaded = true;
    identity->CharacterGUID = guid;
    identity->Slots = slots;
    identity->Slot = slot;
    identity->IdentityID = identityID;
    identity->Zeny = zeny;
    identity->IsZenyShared = true;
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
    identity->HiddenLookMask = hiddenLookMask;
    LoadIdentityRows(player, *identity); // (Its Ragnarok class, and the check of its record: LoadIdentityRows)
    identity->AccountVariables = accountVariables; // Its rows may not have the save above yet
    return identity;
}

bool ROWOWMod::MakeIdentitySlotName(std::string const& name, std::string& nameOut, std::string& errorOut)
{
    // Trimmed, with each run of spaces inside made one: 1 to ROWOW_IDENTITY_SLOT_NAME_MAX_LENGTH letters, digits, spaces and ' - _ . ! ?  (no link or
    // escape (|), no tab, which the slot list is split by, nor the parentheses the drop-down puts the job in)
    nameOut.clear();
    for (char character : name)
    {
        if (character == ' ')
        {
            if (nameOut.empty() == false && nameOut.back() != ' ')
                nameOut += ' ';
            continue;
        }
        bool isAllowed = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') ||
            character == '\'' || character == '-' || character == '_' || character == '.' || character == '!' || character == '?';
        if (isAllowed == false)
        {
            errorOut = "A save slot's name can only have letters, numbers, spaces and ' - _ . ! ?";
            return false;
        }
        nameOut += character;
    }
    while (nameOut.empty() == false && nameOut.back() == ' ')
        nameOut.pop_back();
    if (nameOut.empty() == true)
    {
        errorOut = "A save slot's name can't be empty.";
        return false;
    }
    if (nameOut.size() > ROWOW_IDENTITY_SLOT_NAME_MAX_LENGTH)
    {
        errorOut = fmt::format("A save slot's name can have at most {} characters.", ROWOW_IDENTITY_SLOT_NAME_MAX_LENGTH);
        return false;
    }
    return true;
}

bool ROWOWMod::RenameIdentitySlot(Player* player, std::string const& name, std::string& errorOut)
{
    // The page's rename button (.ro slotname): the name of the slot in use, never the character's.  The slot list goes back either way
    ROWOWIdentity* identity = GetIdentity(player);
    std::string slotName;
    if (IsEnabled == false)
        return false;
    if (MakeIdentitySlotName(name, slotName, errorOut) == false)
    {
        SendIdentitySlotsToClient(player);
        return false;
    }
    ROWOWIdentitySlot& identitySlot = identity->Slots[identity->Slot - 1];
    identitySlot.Name = slotName;
    identitySlot.IsStored = true;
    std::string escapedName = slotName;
    CharacterDatabase.EscapeString(escapedName);
    CharacterDatabase.Execute("REPLACE INTO `mod_rowow_identity_slot` (`guid`, `slot`, `identity`, `name`) VALUES ({}, {}, {}, '{}')", player->GetGUID().GetCounter(), identity->Slot,
        identitySlot.IdentityID, escapedName);
    SendIdentitySlotsToClient(player);
    return true;
}

void ROWOWMod::StartWorldTravel(Player* player)
{
    // The Ragnarok page's Enter button (.ro enter): the world travel spell's cast, as the spell book's was.  The character's own bags are back on it first
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false || IsROMap(player->GetMapId()) == true)
        return;
    if (HasRagnarokContent(player) == false)
    {
        SendRagnarokContentMissingMessage(player); // Optional content (ROWOW_Content.cpp): no way in without it
        return;
    }
    // (R4: with no identity yet the arrival makes one, as it does for a cast from the book: EnterROForm, D579)
    StopViewingROSet(player);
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

void ROWOWMod::SendWorldTravelSpellsToClient(Player* player) const
{
    // The RO world's spell book has World Return and Order, and the book out of it neither.  The travel spell is shown in every world (R4, research
    // 15e W.4, D643): nothing is sent for it (the client knows it from the spells it was sent).  After the spells the client was sent on arriving (it
    // was sent all it knows), so quietly
    bool isInForm = IsInROForm(player);
    for (uint32 spellID : { uint32(ROWOW_SPELL_WORLD_RETURN), uint32(ROWOW_SPELL_FOLLOWER_ORDER) })
        if (player->HasSpell(spellID) == true)
            SendQuietSpellChange(player, spellID, isInForm);
}

void ROWOWMod::LoadIdentityStowedItems(Player* player, ROWOWIdentity& identity) const
{
    // The put away carried set's items, loaded as Player::_LoadInventory loads the bags' (its columns, for Item::LoadFromDB), but kept out of the
    // player's slots.  One that can't be loaded (no such item template now) or that is in the player's slots already is left out, its item_instance
    // row as it was; the next save of the set drops its row from the set
    if (identity.IsCarriedSetCut == true) // MW-DEV chunk W3a: a cut identity's rows are a record (its set is in the pending table)
        return;
    QueryResult result = CharacterDatabase.Query("SELECT `instance`.`creatorGuid`, `instance`.`giftCreatorGuid`, `instance`.`count`, `instance`.`duration`, `instance`.`charges`, "
        "`instance`.`flags`, `instance`.`enchantments`, `instance`.`randomPropertyId`, `instance`.`durability`, `instance`.`playedTime`, `instance`.`text`, `stowed`.`bag`, "
        "`stowed`.`slot`, `stowed`.`item_guid`, `instance`.`itemEntry` FROM `mod_rowow_identity_stowed_item` `stowed` JOIN `item_instance` `instance` ON `instance`.`guid` = "
        "`stowed`.`item_guid` WHERE `stowed`.`guid` = {}", identity.IdentityID);
    if (!result)
        return;
    do
    {
        Field* fields = result->Fetch();
        ObjectGuid::LowType itemGUID = fields[13].Get<uint32>();
        uint32 itemTemplateID = fields[14].Get<uint32>();
        ItemTemplate const* itemTemplate = sObjectMgr->GetItemTemplate(itemTemplateID);
        if (itemTemplate == nullptr || player->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGUID)) != nullptr)
        {
            LOG_ERROR("module.ROWOW", "ROWOWMod::LoadIdentityStowedItems: {}'s put away item {} (entry {}) {}, left out", player->GetName(), itemGUID, itemTemplateID,
                itemTemplate == nullptr ? "has no item template" : "is in the bags too");
            continue;
        }
        Item* item = NewItemOrBag(itemTemplate);
        if (item->LoadFromDB(itemGUID, player->GetGUID(), fields, itemTemplateID) == false)
        {
            LOG_ERROR("module.ROWOW", "ROWOWMod::LoadIdentityStowedItems: {}'s put away item {} (entry {}) didn't load, left out", player->GetName(), itemGUID, itemTemplateID);
            delete item;
            continue;
        }
        item->FSetState(ITEM_UNCHANGED);
        ROWOWStowedItem stowedItem;
        stowedItem.StowedItem = item;
        stowedItem.Bag = fields[11].Get<uint8>();
        stowedItem.Slot = fields[12].Get<uint8>();
        identity.StowedItems.push_back(stowedItem);
    } while (result->NextRow());
}

void ROWOWMod::SaveIdentityStowedItems(Player* /*player*/, ROWOWIdentity& identity, CharacterDatabaseTransaction trans) const
{
    // In the inventory save's transaction: the put away items leave the bags' rows (and the account bank's) as they come into the set's, with their
    // item_instance rows as they are now, and the items that came back have their bags' rows from the same save (Player::_SaveInventory)
    if (identity.AreStowedItemsChanged == false)
        return;
    // MW-DEV chunk W3a (review M1 c): never over a cut identity's record rows, whatever memory says (its flag is read at every load and kept through a
    // reset, and UpdateCarriedSet asks the database too, so this is the last guard).  The flag is cleared, or the player's update would save every tick
    if (identity.IsCarriedSetCut == true || IsIdentityCarriedSetCut(identity.IdentityID) == true)
    {
        // Review N1: unreachable while every swap is gated (UpdateCarriedSet).  Were it reached after a TakeCarriedSet, the inventory save would drop the
        // taken items' bag rows; their item_instance rows stay (a removed item is not deleted), so the error names every one for a GM to put back
        std::string itemIDs;
        for (ROWOWStowedItem const& stowedItem : identity.StowedItems)
            if (stowedItem.StowedItem != nullptr)
                itemIDs += Acore::StringFormat("{}{}", itemIDs.empty() == true ? "" : ",", stowedItem.StowedItem->GetGUID().GetCounter());
        LOG_ERROR("module.ROWOW", "ROWOWMod::SaveIdentityStowedItems: identity {} (character {}) is cut from the old carried sets: its put away rows are a record "
            "and were not written ({} items in memory, item_instance rows kept: {})", identity.IdentityID, identity.CharacterGUID, identity.StowedItems.size(),
            itemIDs.empty() == true ? "none" : itemIDs);
        identity.AreStowedItemsChanged = false;
        return;
    }
    uint32 guid = identity.IdentityID;
    trans->Append("DELETE FROM `mod_rowow_identity_stowed_item` WHERE `guid` = {}", guid);
    for (ROWOWStowedItem const& stowedItem : identity.StowedItems)
    {
        Item* item = stowedItem.StowedItem;
        Item::DeleteFromInventoryDB(trans, item->GetGUID().GetCounter());
        item->SaveToDB(trans);
        trans->Append("INSERT INTO `mod_rowow_identity_stowed_item` (`guid`, `item_guid`, `bag`, `slot`) VALUES ({}, {}, {}, {})", guid, item->GetGUID().GetCounter(),
            stowedItem.Bag, stowedItem.Slot);
    }
    identity.AreStowedItemsChanged = false;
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
    player->UpdateManaRegen(); // None of Warcraft's (the client's own guess of it included)
    player->SetAttackTime(BASE_ATTACK, uint32(identity.Status.AttackDelay));
}

void ROWOWMod::RefreshROForm(Player* player)
{
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->IsInForm == false)
        return;
    PCCheckItem(player, *identity);
    RefreshIdentitySkills(player, *identity);
    RefreshROFormValues(player, *identity);
    if (player->IsInWorld() == true)
        RefreshROFormLook(player);
    SendROStatusToClient(player);
    SendEquipmentToClient(player, *identity, false);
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
    if (player == nullptr)
        return;
    ROWOWIdentity* identity = GetIdentity(player);
    if (identity->IsInForm == false)
        return;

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
    player->EndGameForm(MW_WORLD_MIDGARD); // MW-DEV stage 10 chunk 10.2: with the flag; the own values below are the core's
    UpdateCarriedSet(player, *identity); // The character's own carried set back on it, the form's put away
    GrantIdentitySkillSpells(player, *identity); // Out of the form, it knows none of them

    // The character's own values back: its own powers first (the form power mask off), so their maxima are back before the saved values go on
    MWGameFormOwnValues const& ownValues = player->GetGameFormOwnValues();
    player->SetFormPowerMask(0);
    player->SetLevel(ownValues.level, true);
    player->SetUInt32Value(PLAYER_XP, ownValues.xp);
    player->SetUInt32Value(PLAYER_NEXT_LEVEL_XP, sObjectMgr->GetXPForLevel(ownValues.level));
    // MW-DEV stage 6 chunk 6.4b: the core's talent pass waits while a form is on (the form's level is not the character's), so it runs now, with the
    // character's own level back: talents held or brought back by what changed meanwhile, before the hidden spells and passives come back below
    player->InitTalentForLevel();
    player->SetMoney(ownValues.money);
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

bool ROWOWMod::GetWorldTravelDestination(Player* player, ROWOWPosition& destinationOut)
{
    ROWOWIdentity* identity = GetIdentity(player);

    // Out of the RO world: back where the character came from (its bind point when that's unknown)
    if (IsROMap(player->GetMapId()) == true)
    {
        if (identity->ReturnPosition.IsSet == true)
        {
            destinationOut = identity->ReturnPosition;
            return true;
        }
        destinationOut.IsSet = true;
        destinationOut.MapID = player->m_homebindMapId;
        destinationOut.X = player->m_homebindX;
        destinationOut.Y = player->m_homebindY;
        destinationOut.Z = player->m_homebindZ;
        destinationOut.O = player->GetOrientation();
        return true;
    }

    // Into it: where the identity last left it (its save point from a nosave map, as pc_makesavestatus), or the start point for a new one
    if (identity->Exists == true && identity->LastPosition.IsSet == true)
    {
        if (HasMapFlag(GetPositionMapKey(identity->LastPosition), "nosave") == false)
        {
            destinationOut = identity->LastPosition;
            return true;
        }
        if (identity->SavePoint.IsSet == true)
        {
            destinationOut = identity->SavePoint;
            return true;
        }
    }
    return GetCellPosition(StartMapID, StartCellX, StartCellY, destinationOut);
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
    uint32 maxSP = identity->Status.MaxSP;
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

void ROWOWMod::GrantIdentitySkillSpells(Player* player, ROWOWIdentity& identity)
{
    // In the form, the spells of every learned level of each skill on the tree it may use (a lower level can be picked, as in RO), learned
    // as temporary spells so they're never saved with the character's own.  Each is only learned and forgotten as that changes: forgetting
    // a spell takes off its auras.  The client is told quietly
    std::vector<uint32> spellIDs;
    if (identity.IsInForm == true)
    {
        for (auto const& levelBySkillID : identity.SkillLevelsByID)
        {
            ROWOWSkill const* skill = GetSkill(levelBySkillID.first);
            if (skill == nullptr || identity.TreeSkillIDs.find(levelBySkillID.first) == identity.TreeSkillIDs.end())
                continue;
            for (uint16 level = 1; level <= levelBySkillID.second && level <= skill->SpellIDsByLevel.size(); level++)
                if (skill->SpellIDsByLevel[level - 1] != 0 && sSpellMgr->GetSpellInfo(skill->SpellIDsByLevel[level - 1]) != nullptr)
                    spellIDs.push_back(skill->SpellIDsByLevel[level - 1]);
        }
        // The skills it has for now (a spirit link's, its equipment's), each level up to that one
        for (std::map<uint16, uint16> const* tempSkills : { &identity.TempSkillLevelsByID, &identity.ItemSkillLevelsByID })
            for (auto const& levelBySkillID : *tempSkills)
                if (ROWOWSkill const* tempSkill = GetSkill(levelBySkillID.first))
                    for (uint16 level = 1; level <= levelBySkillID.second && level <= tempSkill->SpellIDsByLevel.size(); level++)
                        if (tempSkill->SpellIDsByLevel[level - 1] != 0 && sSpellMgr->GetSpellInfo(tempSkill->SpellIDsByLevel[level - 1]) != nullptr)
                            spellIDs.push_back(tempSkill->SpellIDsByLevel[level - 1]);
        // The skill Plagiarism copied, each level up to the copied one
        if (ROWOWSkill const* cloneSkill = GetSkill(identity.CloneSkillID))
            for (uint16 level = 1; level <= identity.CloneSkillLevel && level <= cloneSkill->SpellIDsByLevel.size(); level++)
                if (cloneSkill->SpellIDsByLevel[level - 1] != 0 && sSpellMgr->GetSpellInfo(cloneSkill->SpellIDsByLevel[level - 1]) != nullptr)
                    spellIDs.push_back(cloneSkill->SpellIDsByLevel[level - 1]);
        std::sort(spellIDs.begin(), spellIDs.end());
        spellIDs.erase(std::unique(spellIDs.begin(), spellIDs.end()), spellIDs.end());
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

void ROWOWMod::StowCharacterPet(Player* player, ROWOWIdentity& identity) const
{
    // A pet the core or a module summoned again in the form (arriving, logging in) goes away again, its number kept by the identity rather than
    // the character, so nothing summons it until the form comes off.  Its row stays the current pet's, so a logout in the form keeps it
    if (player->GetPet() != nullptr)
        player->UnsummonPetTemporaryIfAny();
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

unsigned char ROWOWGetOwnGender(Unit const* unit)
{
    if (unit == nullptr)
        return GENDER_NONE;
    if (Player const* player = unit->ToPlayer())
        return player->GetNativeGender();
    return unit->getGender(); // a creature: its display's
}
