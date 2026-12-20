//  Author: Nathan Handley (nathanhandley@protonmail.com)
//  Copyright (c) 2026 Nathan Handley + Automation
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <http://www.gnu.org/licenses/>.

// MW-DEV4 chunk R8b-5 (D763; scratch/lane/r8b5/R8b-5-PLAN.md with R8b-5-DESIGN-CHECK.md and Lane Core's answers): the worn-gear migration.  Before
// R8b an identity's worn RO items were in world 1's equipment container (character_world_item kind 0, world 1, set_key = IdentityID, slot = the
// item's lowest position bit).  With the class's equipment (E1, IsWornIndexFromClass) nothing wears such a set, so each linked identity's set moves:
// - a real piece to the core's inbox (mw_character_combo_inventory, pair (1, class_id, 255, 0) = exactly that class, Q-LC1), slot = its group; the core
//   places it (DistributeEquipInboxNow, called at once: stock slot, the class's container, or a kind 1 row for a class not seated);
// - a costume piece, a collision's loser, a covered piece, one whose place is taken or that the class may not wear, to the bags (WoW: what can't be
//   worn goes to the bags).  Bags full: it waits in its row and the next login tries again, with one line per login (Q1, O-312 (a)); never a mail;
// - a closed class's set is mailed by the worn half of MailClosedClassIdentity (D4);
// - a fault (not converted, no group, not one of its positions, two places, a row the core's loader skips) is LEFT in its row, with an ERROR line;
//   an orphan set (no identity of the character) is never loaded, so only the dry run names it.
// Fix 1: the pass waits, free and silent, while no Ragnarok class is seated (a character playing other worlds keeps its old sets until it seats one).
// Rows first: one transaction per character, waited for, takes each INBOX item's row into the inbox and deletes the kind 0 row; memory changes only after
// it committed.  The kind 0 rows are the truth, so a re-run finds only what is left.  The audit table mod_rowow_identity_worn_migration records the last
// outcome of each item (ON DUPLICATE KEY UPDATE, design check S5)

#include "CharacterCache.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerDump.h"
#include "WorldSession.h"

#include "ROWOW.h"

#include <algorithm>
#include <atomic>
#include <set>

namespace
{
    constexpr char const* WORN_MIGRATION_TABLE = "mod_rowow_identity_worn_migration";
    constexpr uint8 WornMigrationGroupOrder[] = { 0, 1, 2, 4, 7, 12, 13, 14, 15, 16, ROWOW_EQUIP_GROUP_AMMO }; // The slot table's order: a headgear first
    // A .pdump load's keys above every identity id (fix 1, review S-3): a parking key for each remapped set while the load runs, and an orphan key for
    // what a merged set could not keep (AppendWornMigrationDumpRemap)
    constexpr uint32 WORN_MIGRATION_DUMP_PARK_KEY = 0xF0000000u;
    constexpr uint32 WORN_MIGRATION_DUMP_ORPHAN_KEY = 0xF8000000u;
    std::atomic<int8> WornMigrationTablesState{ -1 }; // -1 not read, 0 missing, 1 ready

    char const* GetWornMigrationOutcomeName(ROWOWWornMigrationOutcome outcome)
    {
        switch (outcome)
        {
            case ROWOW_WORN_MIGRATION_INBOX:  return "INBOX";
            case ROWOW_WORN_MIGRATION_BAGS:   return "BAGS";
            case ROWOW_WORN_MIGRATION_MAILED: return "MAIL";
            case ROWOW_WORN_MIGRATION_LEFT:   return "LEFT";
            case ROWOW_WORN_MIGRATION_WAIT:   return "WAIT";
        }
        return "?";
    }

    std::string GetClassText(uint16 classID)
    {
        return classID == 0 ? std::string("unlinked") : Acore::StringFormat("class {} {}", classID, sMWClassMgr->GetClassName(MWClassId(MW_WORLD_MIDGARD, classID)));
    }

    uint8 GetSeatOfMidgardClass(Player const* player, uint16 classID)
    {
        for (uint8 classSlot = MW_CLASS_SLOT_PRIMARY; classSlot < MAX_MW_CLASS_SLOTS; classSlot++)
        {
            MWActiveClass const& cls = classSlot == MW_CLASS_SLOT_PRIMARY ? player->GetPrimaryClass() : (classSlot == MW_CLASS_SLOT_SECONDARY ?
                player->GetSecondaryClass() : player->GetBonusClass());
            if (cls.IsSet() && cls.cls.world == MW_WORLD_MIDGARD && cls.cls.id == classID)
                return classSlot;
        }
        return MAX_MW_CLASS_SLOTS;
    }

    // Fix 1: the worn-gear migration runs only while a Ragnarok class sits in a class slot
    bool IsAnyMidgardClassSeated(Player const* player)
    {
        for (MWActiveClass const* cls : { &player->GetPrimaryClass(), &player->GetSecondaryClass(), &player->GetBonusClass() })
            if (cls->IsSet() && cls->cls.world == MW_WORLD_MIDGARD)
                return true;
        return false;
    }

    // Fix 2 (Integrator T933): the same test for an offline character, from its rows: the Primary and Secondary records (mw_character, each slot's
    // mw_character_class row by its key) and the Bonus from the rules, as Player::_RecomputeClassSet makes it.  No mw_character row: nothing seated
    bool IsAnyMidgardClassSeatedInRows(ObjectGuid::LowType guid)
    {
        QueryResult result = CharacterDatabase.Query("SELECT mc.`primary_world`, CAST(COALESCE(p.`class_id`, 0) AS UNSIGNED), mc.`secondary_world`, CAST(COALESCE(s.`class_id`, 0) AS UNSIGNED) "
            "FROM `mw_character` mc LEFT JOIN `mw_character_class` p ON p.`guid` = mc.`guid` AND p.`world` = mc.`primary_world` AND p.`class_key` = mc.`primary_key` LEFT JOIN `mw_character_class` s ON "
            "s.`guid` = mc.`guid` AND s.`world` = mc.`secondary_world` AND s.`class_key` = mc.`secondary_key` WHERE mc.`guid` = {}", guid);
        if (result == nullptr)
            return false;
        Field* fields = result->Fetch();
        uint8 const primaryWorld = fields[0].Get<uint8>();
        uint8 const secondaryWorld = fields[2].Get<uint8>();
        if (primaryWorld == MW_WORLD_MIDGARD || secondaryWorld == MW_WORLD_MIDGARD)
            return true;
        MWClassId const primary = fields[1].Get<uint64>() != 0 ? MWClassId(primaryWorld, static_cast<uint16>(fields[1].Get<uint64>())) : MWClassId();
        MWClassId const secondary = fields[3].Get<uint64>() != 0 ? MWClassId(secondaryWorld, static_cast<uint16>(fields[3].Get<uint64>())) : MWClassId();
        MWClassId const bonus = sMWClassMgr->GetBonusClass(primary, secondary);
        return bonus.IsSet() && bonus.world == MW_WORLD_MIDGARD;
    }

    // The core's test in _MailClosedClassEquipment, as the login's re-mark loop (UpdateClassIdentity) asks it: closed by the roles or the alignment
    bool IsMidgardClassClosed(Player* player, uint16 classID)
    {
        if (player->HasClassMatrixAttributes() == false)
            return false;
        uint32 const closedReasons = player->GetClassClosedReasons(MWClassId(MW_WORLD_MIDGARD, classID));
        return closedReasons != 0 && (closedReasons & MW_CLASS_CLOSED_UNKNOWN) == 0 && (closedReasons & (MW_CLASS_CLOSED_ALIGNMENT | MW_CLASS_CLOSED_ROLE)) != 0;
    }

    std::string JoinItemGUIDs(std::vector<ROWOWWornMigrationSet> const& sets, bool (*isWanted)(ROWOWWornMigrationItem const&))
    {
        std::string text;
        for (ROWOWWornMigrationSet const& set : sets)
            for (ROWOWWornMigrationItem const& item : set.Items)
                if (isWanted == nullptr || isWanted(item) == true)
                    text += Acore::StringFormat("{}{}", text.empty() == true ? "" : ",", item.ItemGUID);
        return text;
    }

    void SetOutcome(ROWOWWornMigrationItem& item, ROWOWWornMigrationOutcome outcome, std::string reason)
    {
        item.Outcome = outcome;
        item.Reason = std::move(reason);
        item.IsStockTarget = false;
    }
}

bool ROWOWMod::AreWornMigrationTablesReady() const
{
    // Read once (any thread; a race reads twice, with the same answer).  Its update file (db-characters/updates/mod_rowow_identity_worn_migration.sql)
    // makes it at the start that loads this binary; without the updater it may be missing, and a statement naming a missing table aborts the server
    int8 state = WornMigrationTablesState.load();
    if (state < 0)
    {
        QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) FROM `information_schema`.`TABLES` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = '{}'",
            WORN_MIGRATION_TABLE);
        state = result != nullptr && result->Fetch()[0].Get<uint64>() != 0 ? 1 : 0;
        WornMigrationTablesState.store(state);
        if (state == 0)
            LOG_ERROR("module.ROWOW", "WornMigration: table {} is missing (its update file did not run): the worn-gear migration and .ro wornmigrate are off", WORN_MIGRATION_TABLE);
    }
    return state == 1;
}

bool ROWOWMod::HasWornMigrationSet(Player* player, ObjectGuid::LowType identityID) const
{
    if (player->IsWorldEquipmentLoaded() == false || identityID == 0)
        return false;
    for (uint8 slot = 0; slot < ROWOW_WORN_SLOT_COUNT; slot++)
        if (player->GetWorldEquipmentSetItem(ROWOW_MAP_WORLD, identityID, slot) != nullptr)
            return true;
    return false;
}

void ROWOWMod::PlanWornMigrationItems(ROWOWWornMigrationSet& set) const
{
    // 1. Each item by itself (no player): the template guard, the costume test (before the group: a costume bit is in its headgear's group's
    //    positions), its slot one of its positions (a one-hand weapon held in the left hand is), its group
    std::vector<ROWOWWornMigrationItem*> candidates;
    for (ROWOWWornMigrationItem& item : set.Items)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.Entry);
        ROWOWItem const* roItem = GetROItemByItemTemplateID(item.Entry);
        // (Review NIT: a row's slot is a raw tinyint; a shift by 32 or more is undefined, so a slot out of the table is LEFT before any shift)
        bool const isSlotKnown = item.Slot < ROWOW_WORN_SLOT_COUNT;
        uint32 const slotPosition = isSlotKnown == true ? uint32(1) << item.Slot : 0;
        item.Locations = roItem != nullptr ? roItem->Locations : 0;
        item.ItemLevel = proto != nullptr ? proto->ItemLevel : 0;
        item.Position = isSlotKnown == true ? GetWornEquipPosition(item.Slot, roItem) : 0;
        if (isSlotKnown == false)
            SetOutcome(item, ROWOW_WORN_MIGRATION_LEFT, Acore::StringFormat("slot {} is outside the worn slot table", item.Slot));
        else if (item.IsElsewhere == true)
            SetOutcome(item, ROWOW_WORN_MIGRATION_LEFT, "two places (another row holds it, or another owner)");
        else if (proto == nullptr || roItem == nullptr)
            SetOutcome(item, ROWOW_WORN_MIGRATION_LEFT, proto == nullptr ? "no item template" : "not a Ragnarok item");
        else if ((slotPosition & ROWOW_EQUIP_POSITION_COSTUME) != 0)
            SetOutcome(item, ROWOW_WORN_MIGRATION_BAGS, "a costume piece (no real position)");
        else if ((item.Locations & slotPosition) == 0 && !(item.Slot == GetWornSlot(ROWOW_EQUIP_POSITION_HAND_L) && item.Locations == ROWOW_EQUIP_POSITION_HAND_R))
            SetOutcome(item, ROWOW_WORN_MIGRATION_LEFT, Acore::StringFormat("slot {} is not one of its positions ({:#x})", item.Slot, item.Locations));
        else
        {
            item.Group = GetROEquipGroupOfLocations(item.Position);
            if (item.Group == ROWOW_EQUIP_GROUP_NONE)
                SetOutcome(item, ROWOW_WORN_MIGRATION_LEFT, "no equipment group");
            else if (proto->World != MW_WORLD_MIDGARD || (Player::GetEquipGroupMaskOfItem(proto) & (uint32(1) << item.Group)) == 0)
                SetOutcome(item, ROWOW_WORN_MIGRATION_LEFT, Acore::StringFormat("not converted (world {}, inventory type {} has no group {})", uint32(proto->World),
                    proto->InventoryType, item.Group));
            else
            {
                SetOutcome(item, ROWOW_WORN_MIGRATION_INBOX, "");
                candidates.push_back(&item);
            }
        }
    }
    // 2. Two items for one group: the inbox's rule (D3), the higher ItemLevel, then the lower guid; the loser to the bags
    std::map<uint8, ROWOWWornMigrationItem*> winners;
    for (ROWOWWornMigrationItem* item : candidates)
    {
        ROWOWWornMigrationItem*& winner = winners[item->Group];
        if (winner == nullptr)
        {
            winner = item;
            continue;
        }
        bool const isBetter = item->ItemLevel != winner->ItemLevel ? item->ItemLevel > winner->ItemLevel : item->ItemGUID < winner->ItemGUID;
        ROWOWWornMigrationItem* loser = isBetter == true ? winner : item;
        if (isBetter == true)
            winner = item;
        SetOutcome(*loser, ROWOW_WORN_MIGRATION_BAGS, Acore::StringFormat("group {} goes to item {}", loser->Group, winner->ItemGUID));
    }
    // 3. Covers, in the slot table's order (a headgear before the groups it covers, Main Hand before Off Hand): a full face covers Neck and Shoulder, a
    //    two-handed weapon the Off Hand.  A covered winner goes to the bags
    uint32 coveredGroupMask = 0;
    ObjectGuid::LowType coveringItems[MW_EQUIP_GROUP_COUNT] = {};
    for (uint8 group : WornMigrationGroupOrder)
    {
        auto winnerIter = winners.find(group);
        if (winnerIter == winners.end() || winnerIter->second->Outcome != ROWOW_WORN_MIGRATION_INBOX)
            continue;
        ROWOWWornMigrationItem& winner = *winnerIter->second;
        if ((coveredGroupMask & (uint32(1) << group)) != 0)
        {
            SetOutcome(winner, ROWOW_WORN_MIGRATION_BAGS, Acore::StringFormat("group {} is covered by item {}", group, coveringItems[group]));
            continue;
        }
        uint32 covers = GetROCoveredGroupMaskOfLocations(winner.Position);
        if ((winner.Position & ROWOW_EQUIP_POSITION_ARMS) == ROWOW_EQUIP_POSITION_ARMS)
            covers |= uint32(1) << 16; // A two-handed weapon's Off Hand
        for (uint8 covered = 0; covered < MW_EQUIP_GROUP_COUNT; covered++)
            if ((covers & (uint32(1) << covered)) != 0 && (coveredGroupMask & (uint32(1) << covered)) == 0)
                coveringItems[covered] = winner.ItemGUID;
        coveredGroupMask |= covers;
    }
}

void ROWOWMod::PlanWornMigrationPlaces(Player* player, ROWOWWornMigrationSet& set) const
{
    // The class's rules (design check S2: the handler's groups too) and, for a seated class, its places from memory: the stock slot when the class is
    // the group's choice (with the stock probe canActivate makes, PCE:1018-1047), else its container place
    uint32 const handlerGroups = GetROClassEquipmentGroupMask();
    for (ROWOWWornMigrationItem& item : set.Items)
    {
        if (item.Outcome != ROWOW_WORN_MIGRATION_INBOX)
            continue;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.Entry);
        std::string reason;
        if ((handlerGroups & (uint32(1) << item.Group)) == 0)
        {
            SetOutcome(item, ROWOW_WORN_MIGRATION_BAGS, Acore::StringFormat("the Ragnarok classes have no group {}", item.Group));
            continue;
        }
        if (ClassMayWearROItem(player, set.ClassID, proto, &reason, true) == false)
        {
            // (Fix 1: not the player's refusal text, whose "can't" reads as a problem to the error gate: this is a planned move)
            SetOutcome(item, ROWOW_WORN_MIGRATION_BAGS, "the class's wear rules (job, gender) keep it off");
            continue;
        }
        if (set.ClassSlot >= MAX_MW_CLASS_SLOTS)
            continue; // Not seated: its kind 1 row's place is read from the database (ApplyWornMigrationOccupancy)
        uint8 const classSlot = set.ClassSlot;
        if (item.Group < EQUIPMENT_SLOT_END && player->GetEquipmentChoice(item.Group) == classSlot + 1)
        {
            if (player->GetItemByPos(INVENTORY_SLOT_BAG_0, item.Group) != nullptr)
            {
                SetOutcome(item, ROWOW_WORN_MIGRATION_BAGS, Acore::StringFormat("place taken (stock slot {})", item.Group));
                continue;
            }
            if (item.ItemObject != nullptr)
            {
                uint16 dest = 0;
                InventoryResult result = player->CanEquipItem(item.Group, dest, item.ItemObject, false, false);
                player->ClearClassRefusalText();
                // (Review NIT: the core's canActivate suspends the level test, PCE:1041-1043, so a level refusal is not one here either)
                if (result == EQUIP_ERR_CANT_EQUIP_LEVEL_I)
                {
                    result = EQUIP_ERR_OK;
                    dest = (uint16(INVENTORY_SLOT_BAG_0) << 8) | item.Group;
                }
                if (result != EQUIP_ERR_OK || (dest & 255) != item.Group)
                {
                    SetOutcome(item, ROWOW_WORN_MIGRATION_BAGS, Acore::StringFormat("the stock rules refuse it in slot {} ({})", item.Group, uint32(result)));
                    continue;
                }
            }
            item.IsStockTarget = true;
        }
        else if (player->GetClassContainerItem(classSlot, item.Group) != nullptr)
            SetOutcome(item, ROWOW_WORN_MIGRATION_BAGS, Acore::StringFormat("place taken (the class's container, group {})", item.Group));
    }
}

void ROWOWMod::ApplyWornMigrationOccupancy(ObjectGuid::LowType guid, std::vector<ROWOWWornMigrationSet>& sets, bool isSeatKnown) const
{
    for (ROWOWWornMigrationSet& set : sets)
    {
        if (set.ClassID == 0 || set.IsClosed == true || set.IsOrphan == true)
            continue;
        bool isWanted = false;
        for (ROWOWWornMigrationItem const& item : set.Items)
            if (item.Outcome == ROWOW_WORN_MIGRATION_INBOX)
                isWanted = true;
        if (isWanted == false)
            continue;
        std::set<uint8> inboxGroups;
        std::set<uint8> rowGroups;
        QueryResult inboxResult = CharacterDatabase.Query("SELECT `slot` FROM `mw_character_combo_inventory` WHERE `guid` = {} AND `p_world` = {} AND `p_key` = {} AND `s_world` = 255 "
            "AND `s_key` = 0", guid, uint32(MW_WORLD_MIDGARD), set.ClassID);
        if (inboxResult)
            do
                inboxGroups.insert(inboxResult->Fetch()[0].Get<uint8>());
            while (inboxResult->NextRow());
        if (set.ClassSlot >= MAX_MW_CLASS_SLOTS)
        {
            QueryResult rowResult = CharacterDatabase.Query("SELECT `slot` FROM `character_world_item` WHERE `guid` = {} AND `kind` = 1 AND `world` = {} AND `set_key` = {}", guid,
                uint32(MW_WORLD_MIDGARD), set.ClassID);
            if (rowResult)
                do
                    rowGroups.insert(rowResult->Fetch()[0].Get<uint8>());
                while (rowResult->NextRow());
        }
        for (ROWOWWornMigrationItem& item : set.Items)
        {
            if (item.Outcome != ROWOW_WORN_MIGRATION_INBOX)
                continue;
            if (inboxGroups.count(item.Group) != 0)
                SetOutcome(item, ROWOW_WORN_MIGRATION_WAIT, Acore::StringFormat("an inbox row of class {} group {} waits (the core places it at the next login)", set.ClassID,
                    item.Group));
            else if (isSeatKnown == true && set.ClassSlot >= MAX_MW_CLASS_SLOTS && rowGroups.count(item.Group) != 0)
                SetOutcome(item, ROWOW_WORN_MIGRATION_BAGS, Acore::StringFormat("place taken (class {}'s set, group {})", set.ClassID, item.Group));
        }
    }
}

void ROWOWMod::AppendWornMigrationInboxRow(CharacterDatabaseTransaction trans, ObjectGuid::LowType guid, uint16 classID, uint8 group, ObjectGuid::LowType identityID,
    ObjectGuid::LowType itemGUID) const
{
    // Q-LC1 (Lane Core: yes): pair (1, class_id, 255, 0) targets exactly that class.  From the item's own kind 0 row, and only while item_instance names
    // the character (the inbox reader joins owner_guid: a row of another owner would stay for good).  A plain INSERT: a clash fails the transaction
    trans->Append("INSERT INTO `mw_character_combo_inventory` (`guid`, `p_world`, `p_key`, `s_world`, `s_key`, `slot`, `item`) SELECT w.`guid`, {}, {}, 255, 0, {}, w.`item` "
        "FROM `character_world_item` w JOIN `item_instance` ii ON ii.`guid` = w.`item` AND ii.`owner_guid` = w.`guid` WHERE w.`guid` = {} AND w.`kind` = 0 AND w.`world` = {} "
        "AND w.`set_key` = {} AND w.`item` = {}", uint32(MW_WORLD_MIDGARD), classID, group, guid, uint32(ROWOW_MAP_WORLD), identityID, itemGUID);
}

void ROWOWMod::AppendWornMigrationAudit(CharacterDatabaseTransaction trans, ObjectGuid::LowType guid, ObjectGuid::LowType identityID, uint16 classID,
    ROWOWWornMigrationItem const& item, ROWOWWornMigrationOutcome outcome) const
{
    if (AreWornMigrationTablesReady() == false)
        return;
    std::string reason = item.Reason.substr(0, 64);
    CharacterDatabase.EscapeString(reason);
    trans->Append("INSERT INTO `mod_rowow_identity_worn_migration` (`item`, `guid`, `identity`, `class_id`, `from_slot`, `entry`, `grp`, `outcome`, `reason`, `done_at`) VALUES "
        "({}, {}, {}, {}, {}, {}, {}, {}, '{}', {}) ON DUPLICATE KEY UPDATE `guid` = VALUES(`guid`), `identity` = VALUES(`identity`), `class_id` = VALUES(`class_id`), `from_slot` "
        "= VALUES(`from_slot`), `entry` = VALUES(`entry`), `grp` = VALUES(`grp`), `outcome` = VALUES(`outcome`), `reason` = VALUES(`reason`), `done_at` = VALUES(`done_at`)",
        item.ItemGUID, guid, identityID, classID, item.Slot, item.Entry, item.Group, uint32(outcome), reason, uint32(GameTime::GetGameTime().count()));
}

void ROWOWMod::RunWornMigrationPass(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links)
{
    // The session update (UpdateClassIdentity: the world thread, the maps idle, the player in the world, no switch or profile reload).  Every test
    // before the first query is in memory, so a wait costs nothing
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
    // MUST-1: with E1 off a Ragnarok class has no groups, and every inbox row would go to the bags or the mail.  Nothing moves
    if (IsWornIndexFromClass() == false || AreWornMigrationTablesReady() == false)
    {
        links.IsWornMigrationPending = false;
        return;
    }
    // Fix 1: only while a Ragnarok class is seated.  A character that plays other worlds keeps its old sets (nothing wears them either way): no query, no
    // line, no row.  A class switch marks the pass again (OnClassSwitchEnded), and so does the next login
    if (player->GetClassSet().loaded == false)
        return;
    if (IsAnyMidgardClassSeated(player) == false)
    {
        links.IsWornMigrationPending = false;
        links.WornMigrationSaveRequests = 0;
        return;
    }
    // MW-DEV4 round 33 (Lane RO, UNSTOW-CHECK R-U2 backup): only in Midgard, belt and braces with C4 (Integrator).  A Ragnarok class seated out of
    // Midgard (a GM forceset, a stale seat at a login before the arrival repair) would otherwise store BAGS items in the selected inventory, Shared
    // included.  The pass stays pending, so it runs at the next update in Midgard (should the class be unseated first, it clears above, and the switch
    // into Midgard marks it again: OnClassSwitchEnded)
    if (IsROMap(player->GetMapId()) == false)
        return;
    // MUST-2: the busy rules only (combat, death, teleport, trade, loot, cast, travel, reset, an NPC run), never the RO world or the form; the sets
    // loaded and the identity's set put in use; Q-LC1 rule 3: nothing that makes DistributeEquipInboxNow refuse after the commit
    if (GetIdentityBusyBlockedText(player, identity) != nullptr || player->IsWorldEquipmentLoaded() == false || identity.IsWorldEquipmentActivationPending == true ||
        player->IsInWorld() == false || player->IsClassSwitchPending() == true || player->IsProfileSwapReloading() == true)
        return;

    // The linked identities' sets in memory (an unlinked identity's set waits for its link, Q31)
    std::vector<ROWOWWornMigrationSet> sets;
    for (auto const& linkPair : links.LinksByClassID)
    {
        if (HasWornMigrationSet(player, linkPair.second.IdentityID) == false)
            continue;
        ROWOWWornMigrationSet set;
        set.IdentityID = linkPair.second.IdentityID;
        set.ClassID = linkPair.first;
        set.ClassSlot = GetSeatOfMidgardClass(player, set.ClassID);
        set.IsClosed = set.ClassSlot >= MAX_MW_CLASS_SLOTS && IsMidgardClassClosed(player, set.ClassID);
        for (uint8 slot = 0; slot < ROWOW_WORN_SLOT_COUNT; slot++)
        {
            if (Item* item = player->GetWorldEquipmentSetItem(ROWOW_MAP_WORLD, set.IdentityID, slot))
            {
                ROWOWWornMigrationItem entry;
                entry.Slot = slot;
                entry.ItemGUID = item->GetGUID().GetCounter();
                entry.Entry = item->GetEntry();
                entry.ItemObject = item;
                set.Items.push_back(entry);
            }
        }
        sets.push_back(std::move(set));
    }
    if (sets.empty() == true)
    {
        links.IsWornMigrationPending = false;
        links.WornMigrationSaveRequests = 0;
        return;
    }

    // A closed class's set is the worn half's (D4): marked for MailClosedClassIdentity, which runs later in this update
    bool hasOpenSet = false;
    for (ROWOWWornMigrationSet const& set : sets)
    {
        if (set.IsClosed == true)
        {
            if (links.ClosedClassIDsToMail.insert(set.ClassID).second == true)
                LOG_INFO("module.ROWOW", "WornMigration: {} ({}) identity {} {}: closed and not seated, so its old worn set is mailed (the worn half of the closed-class mail)",
                    player->GetName(), guid, set.IdentityID, GetClassText(set.ClassID));
        }
        else
            hasOpenSet = true;
    }
    sets.erase(std::remove_if(sets.begin(), sets.end(), [](ROWOWWornMigrationSet const& set) { return set.IsClosed == true; }), sets.end());
    if (hasOpenSet == false)
    {
        links.IsWornMigrationPending = false;
        return;
    }

    // Memory first: a looted or traded item waits, a change not saved asks for a save (at most twice)
    bool isUnsaved = false;
    for (ROWOWWornMigrationSet const& set : sets)
    {
        for (ROWOWWornMigrationItem const& item : set.Items)
        {
            if (player->GetLootGUID() == item.ItemObject->GetGUID() || item.ItemObject->IsInTrade() == true)
                return;
            if (item.ItemObject->GetState() != ITEM_UNCHANGED)
                isUnsaved = true;
        }
    }
    auto askSave = [&](char const* why)
    {
        if (links.WornMigrationSaveRequests >= 2)
        {
            LOG_ERROR("module.ROWOW", "WornMigration: {} ({}): {} after two saves, so nothing moved (the next login tries again)", player->GetName(), guid, why);
            links.WornMigrationSaveRequests = 0;
            links.IsWornMigrationPending = false;
            return;
        }
        links.WornMigrationSaveRequests++;
        LOG_INFO("module.ROWOW", "WornMigration: {} ({}): {}, so the character is saved and the migration waits for a later update", player->GetName(), guid, why);
        player->SaveToDB(false, false);
    };
    if (isUnsaved == true)
    {
        askSave("its old worn items have changes not saved yet");
        return;
    }

    // Review S-2: at most WornMigrationPassesPerTick passes per world tick for the server reach the database; the others keep their flag for a later tick
    if (WornMigrationTick != WorldTick)
    {
        WornMigrationTick = WorldTick;
        WornMigrationPassesInTick = 0;
    }
    if (WornMigrationPassesInTick >= WornMigrationPassesPerTick)
        return;
    ++WornMigrationPassesInTick;

    // The flush (everything queued for the character is written: the one character database worker runs the queue in order, and the row lock is
    // behind it), then the rows: the kind 0 rows the core's loader reads must equal memory
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        CharacterDatabasePreparedStatement* lockStmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
        lockStmt->SetData(0, guid);
        flushTrans->Append(lockStmt);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }
    std::string setKeys;
    for (ROWOWWornMigrationSet const& set : sets)
        setKeys += Acore::StringFormat("{}{}", setKeys.empty() == true ? "" : ",", set.IdentityID);
    // Review MUST-1: the loader's join (CharacterDatabase.cpp:679-680, item_instance with owner_guid = the character).  A row it skips never reaches
    // memory: it is LEFT (an ERROR and an audit row each) and blocks nothing else
    std::map<std::pair<uint32, uint8>, uint32> rows;
    std::vector<std::pair<uint32, ROWOWWornMigrationItem>> skippedRows; // (set key, row)
    std::map<uint32, uint16> classBySetKey;
    for (ROWOWWornMigrationSet const& set : sets)
        classBySetKey[set.IdentityID] = set.ClassID;
    if (QueryResult result = CharacterDatabase.Query("SELECT w.`set_key`, w.`slot`, w.`item`, CAST(ii.`guid` IS NOT NULL AND ii.`owner_guid` = w.`guid` AS UNSIGNED), "
        "COALESCE(ii.`itemEntry`, 0), COALESCE(ii.`owner_guid`, 0) FROM `character_world_item` w LEFT JOIN `item_instance` ii ON ii.`guid` = w.`item` WHERE w.`guid` = {} "
        "AND w.`kind` = 0 AND w.`world` = {} AND w.`set_key` IN ({})", guid, uint32(ROWOW_MAP_WORLD), setKeys))
    {
        do
        {
            Field* fields = result->Fetch();
            if (fields[3].Get<uint64>() != 0)
            {
                rows[{ fields[0].Get<uint32>(), fields[1].Get<uint8>() }] = fields[2].Get<uint32>();
                continue;
            }
            ROWOWWornMigrationItem skipped;
            skipped.Slot = fields[1].Get<uint8>();
            skipped.ItemGUID = fields[2].Get<uint32>();
            skipped.Entry = fields[4].Get<uint32>();
            uint32 const owner = fields[5].Get<uint32>();
            skipped.Reason = skipped.Entry == 0 ? "the core's loader skips its row (no item_instance)" : Acore::StringFormat("the core's loader skips its row (item owner {})",
                owner);
            skippedRows.emplace_back(fields[0].Get<uint32>(), skipped);
        } while (result->NextRow());
    }
    std::size_t itemCount = 0;
    bool isEqual = true;
    for (ROWOWWornMigrationSet const& set : sets)
    {
        for (ROWOWWornMigrationItem const& item : set.Items)
        {
            ++itemCount;
            auto rowIter = rows.find({ set.IdentityID, item.Slot });
            if (rowIter == rows.end() || rowIter->second != item.ItemGUID)
                isEqual = false;
        }
    }
    if (isEqual == false || rows.size() != itemCount)
    {
        askSave("its old worn sets in memory and their rows differ");
        return;
    }
    links.WornMigrationSaveRequests = 0;

    // Two places (S4: the login already drops an inbox row of an item in a world set, and a kind 0 row of an item in a loaded class inventory or the
    // bags; what is found here is real): LEFT, an ERROR.  Read before the plan (review NIT), so a LEFT item never wins a group or covers another
    std::string const allIDs = JoinItemGUIDs(sets, nullptr);
    std::set<uint32> elsewhere;
    {
        std::string sql = Acore::StringFormat("SELECT `item` FROM `character_inventory` WHERE `item` IN ({0}) UNION SELECT `item` FROM `account_bank_item` WHERE `item` IN ({0}) "
            "UNION SELECT `itemguid` FROM `auctionhouse` WHERE `itemguid` IN ({0}) UNION SELECT `item_guid` FROM `mail_items` WHERE `item_guid` IN ({0}) UNION SELECT `item_guid` "
            "FROM `guild_bank_item` WHERE `item_guid` IN ({0}) UNION SELECT `item` FROM `mw_character_inventory` WHERE `item` IN ({0}) UNION SELECT `item` FROM "
            "`mw_character_combo_inventory` WHERE `item` IN ({0}) UNION SELECT `item` FROM `character_world_item` WHERE `item` IN ({0}) AND NOT (`guid` = {1} AND `kind` = 0 "
            "AND `world` = {2})", allIDs, guid, uint32(ROWOW_MAP_WORLD));
        if (AreCarriedSetCutTablesReady() == true)
            sql += Acore::StringFormat(" UNION SELECT `item` FROM `mod_rowow_identity_carried_pending` WHERE `item` IN ({0}) UNION SELECT `item_guid` FROM "
                "`mod_rowow_identity_stowed_item` WHERE `item_guid` IN ({0}) AND `guid` NOT IN (SELECT `identity` FROM `mod_rowow_identity_carried_migration`)", allIDs);
        if (QueryResult result = CharacterDatabase.Query(sql))
            do
                elsewhere.insert(result->Fetch()[0].Get<uint32>());
            while (result->NextRow());
    }
    for (ROWOWWornMigrationSet& set : sets)
        for (ROWOWWornMigrationItem& item : set.Items)
            item.IsElsewhere = elsewhere.count(item.ItemGUID) != 0;

    // The plan (memory), then the unseated targets' rows
    for (ROWOWWornMigrationSet& set : sets)
    {
        PlanWornMigrationItems(set);
        PlanWornMigrationPlaces(player, set);
    }
    ApplyWornMigrationOccupancy(guid, sets, true);

    // S3: the core sends a stock refusal to the bags (else the item error mail).  Stock-targeted items wait unless the bags hold them all
    uint32 stockCount = 0;
    uint32 freePlaces = 0xFFFFFFFF;
    for (ROWOWWornMigrationSet const& set : sets)
        for (ROWOWWornMigrationItem const& item : set.Items)
            if (item.Outcome == ROWOW_WORN_MIGRATION_INBOX && item.IsStockTarget == true)
            {
                ++stockCount;
                freePlaces = std::min(freePlaces, player->GetFreeInventorySpace(item.ItemObject->GetTemplate()));
            }
    bool isBagWait = false;
    if (stockCount > 0 && freePlaces < stockCount)
        for (ROWOWWornMigrationSet& set : sets)
            for (ROWOWWornMigrationItem& item : set.Items)
                if (item.Outcome == ROWOW_WORN_MIGRATION_INBOX && item.IsStockTarget == true)
                {
                    SetOutcome(item, ROWOW_WORN_MIGRATION_WAIT, "bags full (a stock wear needs a bag place in reserve)");
                    isBagWait = true;
                }

    // Log the plan, one line per item (an ERROR only for a fault: LEFT)
    uint32 inboxCount = 0;
    for (auto const& [setKey, skipped] : skippedRows)
        LOG_ERROR("module.ROWOW", "WornMigration: {} ({}) identity {} {}: item {} (entry {}, slot {}) is LEFT in its row: {}", player->GetName(), guid, setKey,
            GetClassText(classBySetKey[setKey]), skipped.ItemGUID, skipped.Entry, skipped.Slot, skipped.Reason);
    for (ROWOWWornMigrationSet const& set : sets)
    {
        for (ROWOWWornMigrationItem const& item : set.Items)
        {
            if (item.Outcome == ROWOW_WORN_MIGRATION_LEFT)
                LOG_ERROR("module.ROWOW", "WornMigration: {} ({}) identity {} {}: item {} (entry {}, slot {}, pos {:#x}) is LEFT in its row: {}", player->GetName(), guid,
                    set.IdentityID, GetClassText(set.ClassID), item.ItemGUID, item.Entry, item.Slot, item.Position, item.Reason);
            else
                LOG_INFO("module.ROWOW", "WornMigration: {} identity {} class {} item {} ({}, {}, {:#x}) -> {}{} ({})", player->GetName(), set.IdentityID, set.ClassID,
                    item.ItemGUID, item.Entry, item.Slot, item.Position, GetWornMigrationOutcomeName(item.Outcome), item.Outcome == ROWOW_WORN_MIGRATION_INBOX ?
                    Acore::StringFormat(" g{}", item.Group) : std::string(), item.Outcome == ROWOW_WORN_MIGRATION_INBOX ? (item.IsStockTarget == true ? "stock" :
                    (set.ClassSlot < MAX_MW_CLASS_SLOTS ? "container" : "class set row")) : item.Reason);
            if (item.Outcome == ROWOW_WORN_MIGRATION_INBOX)
                ++inboxCount;
        }
    }

    // One transaction for the character, waited for: each INBOX item's row into the inbox, its kind 0 row deleted only where its inbox row now exists
    // (review S-1), its audit; the audit of the LEFT, BAGS and waiting items and of the rows the loader skips
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    CharacterDatabasePreparedStatement* lockStmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
    lockStmt->SetData(0, guid);
    trans->Append(lockStmt);
    bool hasRows = false;
    for (auto const& [setKey, skipped] : skippedRows)
    {
        AppendWornMigrationAudit(trans, guid, setKey, classBySetKey[setKey], skipped, ROWOW_WORN_MIGRATION_LEFT);
        hasRows = true;
    }
    for (ROWOWWornMigrationSet const& set : sets)
    {
        for (ROWOWWornMigrationItem const& item : set.Items)
        {
            if (item.Outcome == ROWOW_WORN_MIGRATION_INBOX)
            {
                AppendWornMigrationInboxRow(trans, guid, set.ClassID, item.Group, set.IdentityID, item.ItemGUID);
                trans->Append("DELETE w FROM `character_world_item` w JOIN `mw_character_combo_inventory` c ON c.`guid` = w.`guid` AND c.`item` = w.`item` WHERE w.`guid` = {} "
                    "AND w.`kind` = 0 AND w.`world` = {} AND w.`set_key` = {} AND w.`item` = {}", guid, uint32(ROWOW_MAP_WORLD), set.IdentityID, item.ItemGUID);
                AppendWornMigrationAudit(trans, guid, set.IdentityID, set.ClassID, item, ROWOW_WORN_MIGRATION_INBOX);
                hasRows = true;
            }
            else
            {
                // S5: a BAGS item's audit row before its take-off (a re-plan overwrites it); a stock reserve's WAIT too (review NIT)
                AppendWornMigrationAudit(trans, guid, set.IdentityID, set.ClassID, item, item.Outcome);
                hasRows = true;
            }
        }
    }
    if (hasRows == true && CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
    {
        LOG_ERROR("module.ROWOW", "WornMigration: {} ({}): the migration's transaction did not commit, so nothing moved (the next login tries again)", player->GetName(), guid);
        links.IsWornMigrationPending = false;
        return;
    }

    // Memory follows the committed rows (Q-LC1 rule 2): every moved item out of its set and its object deleted BEFORE the inbox is read, else the core
    // finds it loaded and drops the inbox row as stale.  Review S-1: an item whose inbox row was not written (its owner changed between the reads and
    // the commit) kept its kind 0 row, so it stays in its set: LEFT, an ERROR.  The rows of the throwaway transaction are never committed
    CharacterDatabaseTransaction waitTrans = CharacterDatabase.BeginTransaction();
    bool hasWaitRows = false;
    if (inboxCount > 0)
    {
        std::string const inboxIDs = JoinItemGUIDs(sets, [](ROWOWWornMigrationItem const& item) { return item.Outcome == ROWOW_WORN_MIGRATION_INBOX; });
        std::set<uint32> movedItems;
        if (QueryResult result = CharacterDatabase.Query("SELECT `item` FROM `mw_character_combo_inventory` WHERE `guid` = {} AND `item` IN ({})", guid, inboxIDs))
            do
                movedItems.insert(result->Fetch()[0].Get<uint32>());
            while (result->NextRow());
        bool isDetached = true;
        uint32 movedCount = 0;
        for (ROWOWWornMigrationSet& set : sets)
        {
            for (ROWOWWornMigrationItem& item : set.Items)
            {
                if (item.Outcome != ROWOW_WORN_MIGRATION_INBOX)
                    continue;
                if (movedItems.count(item.ItemGUID) == 0)
                {
                    SetOutcome(item, ROWOW_WORN_MIGRATION_LEFT, "its inbox row was not written (the item's owner changed?), so its row stays");
                    LOG_ERROR("module.ROWOW", "WornMigration: {} ({}) identity {} {}: item {} (entry {}, slot {}, pos {:#x}) is LEFT in its row: {}", player->GetName(), guid,
                        set.IdentityID, GetClassText(set.ClassID), item.ItemGUID, item.Entry, item.Slot, item.Position, item.Reason);
                    AppendWornMigrationAudit(waitTrans, guid, set.IdentityID, set.ClassID, item, ROWOW_WORN_MIGRATION_LEFT);
                    hasWaitRows = true;
                    continue;
                }
                CharacterDatabaseTransaction unusedTrans = CharacterDatabase.BeginTransaction();
                Item* removedItem = player->RemoveWorldEquipmentSetItem(ROWOW_MAP_WORLD, set.IdentityID, item.Slot, unusedTrans);
                if (removedItem != item.ItemObject)
                {
                    isDetached = false;
                    continue;
                }
                delete removedItem;
                ++movedCount;
            }
        }
        if (isDetached == false)
        {
            // Not reached after the checks above.  The rows are in the inbox; memory is not trusted: the session ends, the next login places them
            LOG_ERROR("module.ROWOW", "WornMigration: {} ({}): the rows moved but memory does not agree; the session is closed so the next login reads the inbox",
                player->GetName(), guid);
            if (hasWaitRows == true)
                CharacterDatabase.AsyncCommitTransaction(waitTrans).m_future.wait();
            links.IsWornMigrationPending = false;
            player->GetSession()->KickPlayer("ROWOWMod::RunWornMigrationPass");
            return;
        }
        if (movedCount > 0)
        {
            // MUST-3: the core places them now (Q2 is moot): stock, the class's container, or a kind 1 row
            std::string outcome;
            bool const isDistributed = player->DistributeEquipInboxNow(outcome);
            uint64 leftRows = 0;
            if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) FROM `mw_character_combo_inventory` WHERE `guid` = {} AND `item` IN ({})", guid, inboxIDs))
                leftRows = result->Fetch()[0].Get<uint64>();
            if (isDistributed == false || leftRows != 0)
                LOG_ERROR("module.ROWOW", "WornMigration: {} ({}): the core's inbox placement left {} of {} rows ({}); the next login places them", player->GetName(), guid,
                    leftRows, movedCount, outcome);
            else
                LOG_INFO("module.ROWOW", "WornMigration: {} ({}): {} items into the class equipment ({})", player->GetName(), guid, movedCount, outcome);
        }
        inboxCount = movedCount;
    }

    // BAGS: each item taken off its set into the bags (the selected inventory, then anywhere); its kind 0 row goes with the next save.  No room: it waits
    // in its row (Q1, O-312 (a)), with one line per login
    uint32 bagCount = 0;
    for (ROWOWWornMigrationSet& set : sets)
    {
        for (ROWOWWornMigrationItem& item : set.Items)
        {
            if (item.Outcome != ROWOW_WORN_MIGRATION_BAGS)
                continue;
            InventoryResult result = player->TakeOffWorldEquipmentSetItem(ROWOW_MAP_WORLD, set.IdentityID, item.Slot);
            if (result == EQUIP_ERR_OK)
            {
                ++bagCount;
                continue;
            }
            item.Reason = Acore::StringFormat("bags full ({}); was: {}", uint32(result), item.Reason);
            LOG_INFO("module.ROWOW", "WornMigration: {} identity {} item {} waits in its row: {}", player->GetName(), set.IdentityID, item.ItemGUID, item.Reason);
            AppendWornMigrationAudit(waitTrans, guid, set.IdentityID, set.ClassID, item, ROWOW_WORN_MIGRATION_WAIT);
            hasWaitRows = true;
            isBagWait = true;
        }
    }
    if (hasWaitRows == true)
        CharacterDatabase.AsyncCommitTransaction(waitTrans).m_future.wait();
    if (bagCount > 0)
        player->SaveToDB(false, false);
    // No index rebuild here: with the class's equipment the worn index is the class's groups' (the world-1 set is not in it), and the R8b-3 backstop
    // (CheckWornIndexFromClass, the next player update) sees the placed items by its signature and refreshes the status; a rebuild here would reset
    // that signature and hide the change from it
    if (isBagWait == true && links.IsWornMigrationBagLineSent == false)
    {
        links.IsWornMigrationBagLineSent = true;
        // MW-DEV C4 step A2 (DESIGN-C4 Unstow check): outside Midgard the bags refuse an RO item whatever their room (C4's world rule), so "make room"
        // would mislead there; the item waits in its row until a login in Midgard
        ChatHandler(player->GetSession()).SendSysMessage(IsInMidgard(player) == true ? "Some of your old Ragnarok equipment is waiting: make room in your bags." :
            "Some of your old Ragnarok equipment is waiting: it comes to your bags in Midgard.");
    }
    LOG_INFO("module.ROWOW", "WornMigration: {} ({}): {} sets looked at: {} into the class equipment, {} into the bags{}", player->GetName(), guid, sets.size(), inboxCount,
        bagCount, isBagWait == true ? ", some wait for room in the bags (the next login tries again)" : "");
    links.IsWornMigrationPending = false;
}

void ROWOWMod::AppendWornMigrationDumpRemap(uint32 newCharGuid, PlayerDumpIdMaps const& maps, CharacterDatabaseTransaction trans) const
{
    // Lane Core's R8b-5 answer (O-295), with fix 1 (review S-3): only guid and item are remapped by the core, so a loaded kind 0 world-1 set_key still
    // names the old identity.  Identity ids are the guid (slot 1) or 2147483648 and up, so the steps use keys above both:
    // (1) each old key to its own parking key (WORN_MIGRATION_DUMP_PARK_KEY + n), so an old id equal to another identity's new id never clashes on
    //     UNIQUE(guid, kind, world, set_key, slot);
    // (2) each parked set to its new id.  UPDATE IGNORE: when several old ids share one new id (PlayerDump.h:87), or the new id is already a set's key,
    //     a slot both use keeps the first set's row;
    // (3) what is still parked goes to its own orphan key (WORN_MIGRATION_DUMP_ORPHAN_KEY + n): never into another identity's set, and no row stays at a
    //     parking key.  The orphan set is no identity's: the dry run names it and a GM places it.  Kind 1 rows (set_key = class_id) are never touched;
    //     no row is dropped
    std::vector<std::pair<uint32, uint32>> remaps;
    std::map<uint32, std::vector<uint32>> oldIDsByNewID;
    std::set<uint32> keptIDs;
    for (auto const& [key, newID] : maps.ModuleIds)
    {
        if (key.first != "rowow_identity")
            continue;
        if (key.second == newID)
            keptIDs.insert(newID);
        else if (key.second < WORN_MIGRATION_DUMP_PARK_KEY && newID < WORN_MIGRATION_DUMP_PARK_KEY)
        {
            remaps.emplace_back(key.second, newID);
            oldIDsByNewID[newID].push_back(key.second);
        }
    }
    if (remaps.empty() == true)
        return;
    for (std::size_t n = 0; n < remaps.size(); n++)
        trans->Append("UPDATE `character_world_item` SET `set_key` = {} WHERE `guid` = {} AND `kind` = 0 AND `world` = {} AND `set_key` = {}",
            WORN_MIGRATION_DUMP_PARK_KEY + uint32(n), newCharGuid, uint32(ROWOW_MAP_WORLD), remaps[n].first);
    for (std::size_t n = 0; n < remaps.size(); n++)
        trans->Append("UPDATE IGNORE `character_world_item` SET `set_key` = {} WHERE `guid` = {} AND `kind` = 0 AND `world` = {} AND `set_key` = {}", remaps[n].second,
            newCharGuid, uint32(ROWOW_MAP_WORLD), WORN_MIGRATION_DUMP_PARK_KEY + uint32(n));
    for (std::size_t n = 0; n < remaps.size(); n++)
        trans->Append("UPDATE `character_world_item` SET `set_key` = {} WHERE `guid` = {} AND `kind` = 0 AND `world` = {} AND `set_key` = {}",
            WORN_MIGRATION_DUMP_ORPHAN_KEY + uint32(n), newCharGuid, uint32(ROWOW_MAP_WORLD), WORN_MIGRATION_DUMP_PARK_KEY + uint32(n));
    for (std::size_t n = 0; n < remaps.size(); n++)
    {
        uint32 const newID = remaps[n].second;
        if (oldIDsByNewID[newID].size() > 1 || keptIDs.count(newID) != 0)
            LOG_ERROR("module.ROWOW", "ROWOW .pdump load of character {} (was {}): old identity {} takes the new id {}, which {}: a worn slot both sets use keeps the first "
                "set's item, and this set's other items go to the orphan set key {} (the dry run names it; a GM places them)", newCharGuid, maps.OldCharGuid, remaps[n].first,
                newID, keptIDs.count(newID) != 0 ? "an identity the load kept has too" : "other old identities share", WORN_MIGRATION_DUMP_ORPHAN_KEY + uint32(n));
    }
    LOG_INFO("module.ROWOW", "ROWOW .pdump load of character {} (was {}): the old worn sets (world 1, kind 0) of {} identities take their new identity ids", newCharGuid,
        maps.OldCharGuid, remaps.size());
}

bool ROWOWMod::HandleWornMigrateCommand(ChatHandler* handler, std::string const& target, std::string const& mode, uint32 fromGuid)
{
    if (IsEnabled == false)
    {
        handler->SendSysMessage("Refused: the Ragnarok Online module is off.");
        return true;
    }
    if (AreWornMigrationTablesReady() == false)
    {
        handler->SendSysMessage("Refused: the table mod_rowow_identity_worn_migration is missing (its update file did not run).");
        return true;
    }
    bool const isDry = mode == "dry";
    if (mode.empty() == false && isDry == false)
    {
        handler->SendSysMessage("Syntax: .ro wornmigrate <name|all> [dry] [from guid]");
        return true;
    }
    std::string const e1Text = IsWornIndexFromClass() == true ? "" : " (E1 off: nothing would move)";
    bool const isAll = target == "all";

    // MUST-1: without dry it moves things: only with the class's equipment.  S6: `all` only marks the online players (their session updates run it)
    if (isDry == false)
    {
        if (IsWornIndexFromClass() == false)
        {
            handler->SendSysMessage("Refused: E1 is off (the Ragnarok classes have no equipment groups), so nothing may move. Use dry.");
            return true;
        }
        uint32 marked = 0;
        auto mark = [&](Player* player)
        {
            ROWOWClassLinks* links = player->CustomData.Get<ROWOWClassLinks>("ROWOWClassLinks");
            if (links == nullptr || links->IsLoaded == false)
                return false;
            links->IsWornMigrationPending = true;
            links->WornMigrationSaveRequests = 0;
            ++marked;
            return true;
        };
        if (isAll == true)
        {
            for (auto const& [playerGuid, player] : ObjectAccessor::GetPlayers())
                if (player != nullptr && player->IsInWorld() == true)
                    mark(player);
            handler->PSendSysMessage("Worn migration: {} online characters marked; each runs at its next session update (offline ones migrate at their login).", marked);
            return true;
        }
        std::string name = target;
        Player* player = normalizePlayerName(name) == true ? ObjectAccessor::FindPlayerByName(name, true) : nullptr;
        if (player == nullptr)
        {
            handler->PSendSysMessage("{}: offline (or unknown): it migrates at its next login; use dry to see its plan.", target);
            return true;
        }
        if (mark(player) == false)
            handler->PSendSysMessage("{}: its class links are not loaded yet; it migrates at its login.", player->GetName());
        else
            handler->PSendSysMessage("{}: marked; the migration runs at its next session update (the server log, WornMigration, has each item).", player->GetName());
        return true;
    }

    if (isAll == true)
    {
        // S6: set-based, in the count queries' categories (R8b-5-PLAN 5, with design check S9's orphan test).  Fix 1 (review S-2): one page of
        // characters from the guid on (the unique key leads with guid, so each query reads that range only); the last line names the next page
        uint32 constexpr pageCharacters = 500;
        QueryResult page = CharacterDatabase.Query("SELECT COUNT(*), COALESCE(MIN(p.`guid`), 0), COALESCE(MAX(p.`guid`), 0) FROM (SELECT DISTINCT `guid` FROM `character_world_item` "
            "WHERE `guid` >= {} AND `kind` = 0 AND `world` = {} ORDER BY `guid` LIMIT {}) p", fromGuid, uint32(ROWOW_MAP_WORLD), pageCharacters);
        if (page == nullptr)
        {
            handler->SendSysMessage("Worn migration dry run: the counts could not be read.");
            return true;
        }
        uint64 const pageCount = page->Fetch()[0].Get<uint64>();
        uint32 const firstGuid = page->Fetch()[1].Get<uint32>();
        uint32 const lastGuid = page->Fetch()[2].Get<uint32>();
        if (pageCount == 0)
        {
            handler->PSendSysMessage("Worn migration dry run, all{}: 0 old worn rows (world 1, kind 0) of characters from guid {} on", e1Text, fromGuid);
            return true;
        }
        std::string const range = Acore::StringFormat("w.`guid` BETWEEN {} AND {}", firstGuid, lastGuid);
        QueryResult totals = CharacterDatabase.Query("SELECT COUNT(*), COUNT(DISTINCT `guid`), COUNT(DISTINCT `guid`, `set_key`), CAST(COALESCE(SUM(`slot` BETWEEN 10 AND 13), 0) AS UNSIGNED), "
            "CAST(COALESCE(SUM(`slot` = 15), 0) AS UNSIGNED) FROM `character_world_item` w WHERE {} AND `kind` = 0 AND `world` = {}", range, uint32(ROWOW_MAP_WORLD));
        QueryResult linked = CharacterDatabase.Query("SELECT CAST(COALESCE(SUM(ci.`identity` IS NOT NULL), 0) AS UNSIGNED), CAST(COALESCE(SUM(ci.`identity` IS NULL), 0) AS UNSIGNED) FROM `character_world_item` w "
            "LEFT JOIN `mod_rowow_class_identity` ci ON ci.`guid` = w.`guid` AND ci.`identity` = w.`set_key` WHERE {} AND w.`kind` = 0 AND w.`world` = {}", range, uint32(ROWOW_MAP_WORLD));
        QueryResult orphans = CharacterDatabase.Query("SELECT COUNT(*) FROM `character_world_item` w WHERE {1} AND w.`kind` = 0 AND w.`world` = {0} AND w.`set_key` <> w.`guid` AND NOT "
            "EXISTS (SELECT 1 FROM `mod_rowow_identity_slot` s WHERE s.`guid` = w.`guid` AND s.`identity` = w.`set_key`) AND NOT EXISTS (SELECT 1 FROM `mod_rowow_class_identity` "
            "c WHERE c.`guid` = w.`guid` AND c.`identity` = w.`set_key`) AND NOT EXISTS (SELECT 1 FROM `mod_rowow_identity_placement` p WHERE p.`guid` = w.`guid` AND "
            "p.`identity` = w.`set_key`)", uint32(ROWOW_MAP_WORLD), range);
        QueryResult twoPlaces = CharacterDatabase.Query("SELECT COUNT(*) FROM `character_world_item` w WHERE {} AND w.`kind` = 0 AND w.`world` = {} AND (EXISTS (SELECT 1 FROM "
            "`character_inventory` x WHERE x.`item` = w.`item`) OR EXISTS (SELECT 1 FROM `mw_character_inventory` x WHERE x.`item` = w.`item`) OR EXISTS (SELECT 1 FROM "
            "`mw_character_combo_inventory` x WHERE x.`item` = w.`item`) OR EXISTS (SELECT 1 FROM `account_bank_item` x WHERE x.`item` = w.`item`) OR EXISTS (SELECT 1 FROM "
            "`mail_items` x WHERE x.`item_guid` = w.`item`) OR EXISTS (SELECT 1 FROM `auctionhouse` x WHERE x.`itemguid` = w.`item`) OR EXISTS (SELECT 1 FROM `guild_bank_item` x "
            "WHERE x.`item_guid` = w.`item`) OR NOT EXISTS (SELECT 1 FROM `item_instance` x WHERE x.`guid` = w.`item` AND x.`owner_guid` = w.`guid`))", range,
            uint32(ROWOW_MAP_WORLD));
        QueryResult audit = CharacterDatabase.Query("SELECT `outcome`, COUNT(*) FROM `mod_rowow_identity_worn_migration` w WHERE {} GROUP BY `outcome` ORDER BY `outcome`", range);
        // Fix 2 (Integrator T933): the characters whose sets wait because no Ragnarok class sits in their Primary or Secondary slot (a Ragnarok Bonus of
        // two other worlds' classes is not counted here: the one-character dry run and the login read it from the rules)
        QueryResult noSeat = CharacterDatabase.Query("SELECT COUNT(DISTINCT w.`guid`), COUNT(*) FROM `character_world_item` w LEFT JOIN `mw_character` mc ON mc.`guid` = w.`guid` "
            "WHERE {1} AND w.`kind` = 0 AND w.`world` = {0} AND (mc.`guid` IS NULL OR (mc.`primary_world` <> {0} AND mc.`secondary_world` <> {0}))", uint32(MW_WORLD_MIDGARD),
            range);
        if (totals == nullptr || linked == nullptr || orphans == nullptr || twoPlaces == nullptr || noSeat == nullptr)
        {
            handler->SendSysMessage("Worn migration dry run: the counts could not be read.");
            return true;
        }
        Field* t = totals->Fetch();
        handler->PSendSysMessage("Worn migration dry run, all{}: {} old worn rows (world 1, kind 0) of {} characters in {} sets; {} costume (slots 10-13, to the bags), {} "
            "ammunition (slot 15)", e1Text, t[0].Get<uint64>(), t[1].Get<uint64>(), t[2].Get<uint64>(), t[3].Get<uint64>(), t[4].Get<uint64>());
        handler->PSendSysMessage("  linked {} (migrate at login while a Ragnarok class is seated), unlinked {} (wait for the link), orphan sets' rows {}, rows whose item has "
            "another place or owner {} (the core resolves bags, mail and bank at login)", linked->Fetch()[0].Get<uint64>(), linked->Fetch()[1].Get<uint64>(),
            orphans->Fetch()[0].Get<uint64>(), twoPlaces->Fetch()[0].Get<uint64>());
        handler->PSendSysMessage("  waiting: no Ragnarok class seated: {} characters ({} rows; each migrates at a login or class switch once one is)",
            noSeat->Fetch()[0].Get<uint64>(), noSeat->Fetch()[1].Get<uint64>());
        std::string auditText;
        if (audit)
            do
                auditText += Acore::StringFormat(" {} {}", GetWornMigrationOutcomeName(ROWOWWornMigrationOutcome(audit->Fetch()[0].Get<uint8>())), audit->Fetch()[1].Get<uint64>());
            while (audit->NextRow());
        handler->PSendSysMessage("  audit so far:{}", auditText.empty() == true ? " none" : auditText);
        if (pageCount < pageCharacters)
            handler->PSendSysMessage("  page: characters {} to {} (the last page)", firstGuid, lastGuid);
        else
            handler->PSendSysMessage("  page: characters {} to {}; next page: .ro wornmigrate all dry {}", firstGuid, lastGuid, lastGuid + 1);
        return true;
    }

    // One character: online from memory (the planner with its player); offline from the rows (the item rules only: places and wear rules are checked at login)
    std::string name = target;
    if (normalizePlayerName(name) == false)
    {
        handler->PSendSysMessage("{}: no such character.", target);
        return true;
    }
    ObjectGuid const characterGuid = sCharacterCache->GetCharacterGuidByName(name);
    if (characterGuid.IsEmpty() == true)
    {
        handler->PSendSysMessage("{}: no such character.", target);
        return true;
    }
    ObjectGuid::LowType const guid = characterGuid.GetCounter();
    Player* player = ObjectAccessor::FindPlayerByLowGUID(guid);
    ROWOWClassLinks* links = player != nullptr ? player->CustomData.Get<ROWOWClassLinks>("ROWOWClassLinks") : nullptr;
    bool const isOnline = player != nullptr && player->IsInWorld() == true && player->IsWorldEquipmentLoaded() == true && links != nullptr && links->IsLoaded == true;

    std::map<uint32, uint16> classByIdentity;
    if (QueryResult result = CharacterDatabase.Query("SELECT `identity`, `class_id` FROM `mod_rowow_class_identity` WHERE `guid` = {}", guid))
        do
            classByIdentity[result->Fetch()[0].Get<uint32>()] = result->Fetch()[1].Get<uint16>();
        while (result->NextRow());
    std::vector<ObjectGuid::LowType> const identityIDs = GetCharacterIdentityIDs(guid, true);
    std::map<uint32, ROWOWWornMigrationSet> setsByKey;
    if (isOnline == true)
    {
        for (uint32 const identityID : identityIDs)
            for (uint8 slot = 0; slot < ROWOW_WORN_SLOT_COUNT; slot++)
                if (Item* item = player->GetWorldEquipmentSetItem(ROWOW_MAP_WORLD, identityID, slot))
                {
                    ROWOWWornMigrationItem entry;
                    entry.Slot = slot;
                    entry.ItemGUID = item->GetGUID().GetCounter();
                    entry.Entry = item->GetEntry();
                    entry.ItemObject = item;
                    setsByKey[identityID].Items.push_back(entry);
                }
    }
    // The rows too (offline: the only source; online: an orphan set's rows are not in memory)
    if (QueryResult result = CharacterDatabase.Query("SELECT w.`set_key`, w.`slot`, w.`item`, COALESCE(ii.`itemEntry`, 0) FROM `character_world_item` w LEFT JOIN `item_instance` ii ON "
        "ii.`guid` = w.`item` WHERE w.`guid` = {} AND w.`kind` = 0 AND w.`world` = {} ORDER BY w.`set_key`, w.`slot`", guid, uint32(ROWOW_MAP_WORLD)))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 const setKey = fields[0].Get<uint32>();
            bool const isKnown = std::find(identityIDs.begin(), identityIDs.end(), setKey) != identityIDs.end();
            if (isOnline == true && isKnown == true)
                continue;
            ROWOWWornMigrationItem entry;
            entry.Slot = fields[1].Get<uint8>();
            entry.ItemGUID = fields[2].Get<uint32>();
            entry.Entry = fields[3].Get<uint32>();
            setsByKey[setKey].IsOrphan = isKnown == false;
            setsByKey[setKey].Items.push_back(entry);
        } while (result->NextRow());
    }
    std::vector<ROWOWWornMigrationSet> sets;
    for (auto& [setKey, set] : setsByKey)
    {
        set.IdentityID = setKey;
        auto classIter = classByIdentity.find(setKey);
        set.ClassID = classIter != classByIdentity.end() ? classIter->second : 0;
        if (isOnline == true && set.ClassID != 0)
        {
            set.ClassSlot = GetSeatOfMidgardClass(player, set.ClassID);
            set.IsClosed = set.ClassSlot >= MAX_MW_CLASS_SLOTS && IsMidgardClassClosed(player, set.ClassID);
        }
        PlanWornMigrationItems(set);
        if (isOnline == true && set.ClassID != 0 && set.IsClosed == false && set.IsOrphan == false)
            PlanWornMigrationPlaces(player, set);
        sets.push_back(std::move(set));
    }
    ApplyWornMigrationOccupancy(guid, sets, isOnline);
    // Fix 1: the pass waits while no Ragnarok class is seated.  Fix 2 (Integrator T933): offline too, from the class slots' rows (the Bonus from the rules)
    bool const isNoSeat = isOnline == true ? IsAnyMidgardClassSeated(player) == false : IsAnyMidgardClassSeatedInRows(guid) == false;
    if (isNoSeat == true)
        handler->PSendSysMessage("{}({}) waiting: no Ragnarok class seated (the migration runs at a login or class switch once one is)", name, guid);

    uint32 counts[6] = {};
    for (ROWOWWornMigrationSet const& set : sets)
    {
        std::string const classText = set.IsOrphan == true ? std::string("orphan set") : (set.IsClosed == true ? GetClassText(set.ClassID) + " (closed)" :
            GetClassText(set.ClassID));
        for (ROWOWWornMigrationItem const& item : set.Items)
        {
            ROWOWWornMigrationOutcome outcome = item.Outcome;
            std::string why = item.Reason;
            if (set.IsOrphan == true)
            {
                outcome = ROWOW_WORN_MIGRATION_LEFT;
                why = "orphan set (no identity of the character)";
            }
            else if (set.ClassID == 0 && outcome != ROWOW_WORN_MIGRATION_LEFT)
            {
                outcome = ROWOW_WORN_MIGRATION_WAIT;
                why = "unlinked (it migrates at its link)";
            }
            else if (isNoSeat == true && outcome != ROWOW_WORN_MIGRATION_LEFT)
            {
                outcome = ROWOW_WORN_MIGRATION_WAIT;
                why = "no Ragnarok class seated (it migrates once one is)";
            }
            else if (set.IsClosed == true && outcome != ROWOW_WORN_MIGRATION_LEFT)
            {
                outcome = ROWOW_WORN_MIGRATION_MAILED;
                why = "closed class (the worn half of the closed-class mail)";
            }
            else if (outcome == ROWOW_WORN_MIGRATION_INBOX)
                why = isOnline == false ? "place and wear rules checked at login" : (item.IsStockTarget == true ? "stock" : (set.ClassSlot < MAX_MW_CLASS_SLOTS ? "container" :
                    "class set row"));
            counts[outcome]++;
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.Entry);
            handler->PSendSysMessage("{}({}) identity {} -> {}: item {} {} {} slot {} pos {:#x} -> {}{} ({})", name, guid, set.IdentityID, classText, item.ItemGUID, item.Entry,
                proto != nullptr ? proto->Name1 : std::string("?"), item.Slot, item.Position, GetWornMigrationOutcomeName(outcome), outcome == ROWOW_WORN_MIGRATION_INBOX ?
                Acore::StringFormat(" g{}", item.Group) : std::string(), why);
        }
    }
    handler->PSendSysMessage("{}({}) summary{}{}: INBOX {} BAGS {} MAIL {} LEFT {} WAIT {}{}", name, guid, isOnline == true ? " (online, from memory)" : " (offline, from the rows)",
        e1Text, counts[ROWOW_WORN_MIGRATION_INBOX], counts[ROWOW_WORN_MIGRATION_BAGS], counts[ROWOW_WORN_MIGRATION_MAILED], counts[ROWOW_WORN_MIGRATION_LEFT],
        counts[ROWOW_WORN_MIGRATION_WAIT], isOnline == true ? "" : "; an item that is also in the inbox or a loaded class inventory: the core resolves it at login");
    return true;
}
