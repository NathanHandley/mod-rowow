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

#include "Bag.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "MWStandby.h"
#include "MWWorlds.h"
#include "Mail.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QueryResult.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "Timer.h"
#include "World.h"
#include "WorldSession.h"

#include "ROWOW.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

// MW-DEV chunk W3a (MWDevNotes research 19 sections 3.4 and 3.5, D588; W3a-PLAN.md D-W3a-1 to D-W3a-11): the carried-set cut.
//
// Step 1 of the migration: at every start (MW-DEV chunk W3b, plan 5.1: always on, ROWOW.CarriedSetCut retired), with no session, every identity with no
// marker row
// (mod_rowow_identity_carried_migration) has its old carried set taken out of the old tables, in ONE transaction of its own:
// - carried_set 1 (its set put away): each valid put away row is copied into mod_rowow_identity_carried_pending (INSERT ... SELECT);
// - carried_set 0 (never set apart): nothing moves (its things are in the main bags); put away rows it still has are copied as for 1 (outcome 3);
// - carried_set 2 (saved in the form: the stock places hold its set, its put away rows the character's own): the stock rows of character_inventory
//   (the bag places 19-22, the backpack 23-38, what is in those bags) go into the pending table, then leave character_inventory, then the valid put away
//   rows are written into character_inventory at their places (bag 0 for 255, else the item guid of the put away bag at that bag place).
// Then the marker, in the same transaction.  A marker means the identity's carried_set column and put away rows are a record, never read again: the old
// rows are never altered or deleted (but with the character), and no item_instance row is ever written.  A failed commit changes nothing and is tried
// again at the next start.  An identity that cannot be cut safely is skipped whole (no marker, nothing written, an error line, and .ro carried check
// names it); a put away row that is not valid (no item, another owner's item, an item in another place) is left out and logged (outcome 2).
//
// The MARKER gates the readers and writers (ROWOW_Identity.cpp, ROWOW_ClassHandler.cpp, ROWOW_WorldEquipment.cpp).  With no marker row at all every
// gate is a no-op and runs no query (HasCarriedSetCutMarkers: read on first use, whatever ROWOW.Enabled says, because the purge of deleted characters
// runs before OnStartup, and read again after the cut writes).  Markers are written by the cut and (W3b, plan 5.2) by a new identity's saves, which tell
// the cached state at once (NoteCarriedSetCutMarkerWritten, W3b review M3).
//
// A character is cut whole or not at all (review S2): every identity of it with no marker is planned first, and if any of them cannot be cut, none is;
// the ones that can go in ONE transaction.
//
// MW-DEV chunk W3b (research 19 option B): the carried sets are gone (no swap, no view), and the cut is step 1 of the migration, always on (5.1).
// Never start an older binary on a cut database: it would read the old rows again (a character saved in the form would have its own items twice).  The
// way back is the backup.
//
// MW-DEV chunk W3b phase B (S12, go-live blocker; PHASEB-PLAN 9, Integrator I-2, Lane Core's MUST and case P-S12b): PlayerDump knows no mod_rowow_*
// table, so a character with a set still waiting for adoption would dump without it.  .pdump write and .pdump copy are refused for a character with
// pending rows of an identity whose marker has adopted_at 0 ("its Ragnarok Online bags are not adopted yet"), by the stock
// AllCommandScript::OnTryExecuteCommand (ROWOW_PlayerDumpCommandScript below): chat, the console and SOAP all pass it (ChatCommand.cpp).  The target is
// read from the command's own arguments, never from the session (a console or SOAP command has none).  Left-out rows of an adopted identity do not
// block (they would block for ever).  After adoption the set is in mw_character_inventory, which dumps.  A tool that calls PlayerDumpWriter itself is not
// covered (DevOps: none does)

namespace
{
    char const* const MIGRATION_TABLE = "mod_rowow_identity_carried_migration";
    char const* const PENDING_TABLE = "mod_rowow_identity_carried_pending";
    char const* const STOWED_TABLE = "mod_rowow_identity_stowed_item";
    // A pre-rewrite EverQuest profile's worn rows: read only on this branch (mod-everquest's own note; the core's import checks each item itself), and the
    // seed has rows naming items that are in the bags since.  A row there does not hold the item, so it never makes the cut leave an item out (which would
    // leave it in the record alone, where no code reads it): each overlap is logged and counted (.ro carried check) instead
    char const* const EVERQUEST_PROFILE_TABLE = "mod_everquest_character_class_inventory";

    // Every characters table column that holds an item as a PLACE (research 19 section 3.4: after the cut each item is in exactly one of them).  The cart
    // stores templates; gifts, refunds, auras and cooldowns are not places.  mod_everquest_character_class_inventory is listed for the accounting (.ro
    // carried check's A) but is NOT a place the cut's validity test counts (EVERQUEST_PROFILE_TABLE below)
    struct ROWOWItemPlaceTable
    {
        char const* Name;
        char const* ItemColumn;
    };
    ROWOWItemPlaceTable const ItemPlaceTables[] =
    {
        { "character_inventory", "item" }, { "mw_character_inventory", "item" }, { "mw_character_combo_inventory", "item" },
        { "mod_everquest_character_class_inventory", "item" }, { "character_world_item", "item" }, { "account_bank_item", "item" },
        { "mail_items", "item_guid" }, { "auctionhouse", "itemguid" }, { "guild_bank_item", "item_guid" },
        { "mod_rowow_identity_carried_pending", "item" }, { "mod_rowow_identity_stowed_item", "item_guid" },
    };

    // The optional tables, read once per run or command (a query naming a missing table aborts the server: ER_NO_SUCH_TABLE)
    struct ROWOWCarriedCutContext
    {
        std::set<std::string> Tables;

        bool Has(char const* name) const { return Tables.count(name) != 0; }

        // "(SELECT COUNT(*) ...) + ..." over every place table that exists, but the ones named: how many places hold the item the expression names.  A
        // cut identity's put away rows are a record, not a place (review S3), so the put away table counts only identities with no marker
        std::string GetPlaceCountSql(std::string const& itemExpression, std::initializer_list<char const*> exceptTables) const
        {
            std::string sql;
            for (ROWOWItemPlaceTable const& table : ItemPlaceTables)
            {
                if (Has(table.Name) == false || std::find_if(exceptTables.begin(), exceptTables.end(), [&table](char const* name) { return strcmp(name, table.Name) == 0; })
                    != exceptTables.end())
                    continue;
                std::string const unmarkedSql = (strcmp(table.Name, STOWED_TABLE) == 0 && Has(MIGRATION_TABLE) == true) ? " AND NOT EXISTS (SELECT 1 FROM "
                    "`mod_rowow_identity_carried_migration` `pm` WHERE `pm`.`identity` = `pt`.`guid`)" : "";
                sql += Acore::StringFormat("{}(SELECT COUNT(*) FROM `{}` `pt` WHERE `pt`.`{}` = {}{})", sql.empty() == true ? "" : " + ", table.Name, table.ItemColumn,
                    itemExpression, unmarkedSql);
            }
            return sql.empty() == true ? "0" : sql;
        }

        // How many pre-rewrite EverQuest profile rows name the item (0 when the table does not exist)
        std::string GetProfileCountSql(std::string const& itemExpression) const
        {
            return Has(EVERQUEST_PROFILE_TABLE) == true ? Acore::StringFormat("(SELECT COUNT(*) FROM `{}` WHERE `item` = {})", EVERQUEST_PROFILE_TABLE, itemExpression) : "0";
        }
    };

    ROWOWCarriedCutContext ReadCarriedCutContext()
    {
        ROWOWCarriedCutContext context;
        if (QueryResult result = CharacterDatabase.Query("SELECT `table_name` AS `name` FROM `information_schema`.`tables` WHERE `table_schema` = DATABASE() AND `table_name` IN "
            "('mod_rowow_identity_carried_migration', 'mod_rowow_identity_carried_pending', 'mod_rowow_identity_stowed_item', 'mod_rowow_identity_slot', "
            "'mod_rowow_identity_character', 'mod_rowow_class_identity', 'mod_rowow_identity_placement', 'mod_rowow_identity_equipment', 'mw_character', "
            "'mw_character_class', 'mw_character_inventory', 'mw_character_combo_inventory', 'mod_everquest_character_class_inventory', 'character_world_item', "
            "'account_bank_item', 'mail_items', 'auctionhouse', 'guild_bank_item', 'character_inventory')"))
        {
            do
                context.Tables.insert(result->Fetch()[0].Get<std::string>());
            while (result->NextRow());
        }
        return context;
    }

    std::string JoinIDs(std::vector<uint32> const& ids)
    {
        std::string text;
        for (uint32 id : ids)
            text += Acore::StringFormat("{}{}", text.empty() == true ? "" : ",", id);
        return text;
    }

    uint64 QueryCount(std::string const& sql)
    {
        if (QueryResult result = CharacterDatabase.Query(sql))
            return result->Fetch()[0].Get<uint64>();
        return 0;
    }

    // One row the cut moves or leaves: from (a put away row: bag 255 or 19-22; a character_inventory row: bag 0 or a bag's item guid) to (pending:
    // bag 255 or 19-22; character_inventory: 0 or the bag's item guid)
    struct ROWOWCarriedCutRow
    {
        uint32 Item = 0;
        uint32 FromBag = 0;
        uint8 FromSlot = 0;
        uint32 ToBag = 0;
        uint8 ToSlot = 0;
        uint32 Entry = 0;
        std::string Problem; // Why a row is left out
        bool IsInEverQuestProfile = false; // Also named by a pre-rewrite EverQuest profile row (not a place: moved all the same, logged)
    };

    // What the cut does (or would do) with one identity: the one planner behind the cut, .ro carried list and .ro carried check, so the report is the cut
    struct ROWOWCarriedCutPlan
    {
        uint32 IdentityID = 0;
        uint32 CharacterGUID = 0;
        uint8 StateFound = 0;
        bool IsSkipped = false;
        std::string SkipReason;
        uint8 Outcome = 0; // 1 whole, 2 rows left out, 3 state 0 with put away rows copied
        std::vector<ROWOWCarriedCutRow> MovedRows; // Into the pending table: put away rows (state 0 and 1) or character_inventory rows (state 2)
        std::vector<ROWOWCarriedCutRow> ReturnedRows; // State 2: put away rows written into character_inventory
        std::vector<ROWOWCarriedCutRow> LeftOutRows;

        void Skip(std::string reason)
        {
            IsSkipped = true;
            SkipReason = std::move(reason);
        }
    };

    // The character an identity belongs to: its own guid for a first slot's, else its save slot's, its class link's, or its placement row's (R1: a GM's
    // unlink leaves only that).  0 when none is found or that character has no row
    uint32 FindIdentityCharacter(ROWOWCarriedCutContext const& context, uint32 identityID)
    {
        uint32 guid = 0;
        if (identityID < ROWOW_IDENTITY_ID_SLOT_START)
            guid = identityID;
        for (char const* table : { "mod_rowow_identity_slot", "mod_rowow_class_identity", "mod_rowow_identity_placement" })
        {
            if (guid != 0 || context.Has(table) == false)
                continue;
            if (QueryResult result = CharacterDatabase.Query("SELECT `guid` FROM `{}` WHERE `identity` = {} LIMIT 1", table, identityID))
                guid = result->Fetch()[0].Get<uint32>();
        }
        if (guid == 0 || !CharacterDatabase.Query("SELECT 1 FROM `characters` WHERE `guid` = {}", guid))
            return 0;
        return guid;
    }

    // The identity a login of the binary before R3 would have put in use (the save slot picked, then SelectActiveClassIdentityAtLoad: an active Ragnarok
    // class's link, the Primary first): the cut reads the data that binary left (R3-REBASE-CHECK N3; since R3 GetIdentity picks no save slot).  A Ragnarok class record's class_key is its class_id (D362); joined on class_id all the same
    uint32 FindIdentityInUse(ROWOWCarriedCutContext const& context, uint32 guid)
    {
        if (context.Has("mw_character") == true && context.Has("mw_character_class") == true && context.Has("mod_rowow_class_identity") == true)
        {
            if (QueryResult result = CharacterDatabase.Query("SELECT `link`.`identity` FROM `mw_character` `mc` JOIN `mw_character_class` `cc` ON `cc`.`guid` = `mc`.`guid` AND "
                "`cc`.`world` = {0} AND ((`mc`.`primary_world` = {0} AND `cc`.`class_key` = `mc`.`primary_key`) OR (`mc`.`secondary_world` = {0} AND `cc`.`class_key` = "
                "`mc`.`secondary_key`)) JOIN `mod_rowow_class_identity` `link` ON `link`.`guid` = `mc`.`guid` AND `link`.`class_id` = `cc`.`class_id` WHERE `mc`.`guid` = {1} "
                "ORDER BY IF(`mc`.`primary_world` = {0} AND `cc`.`class_key` = `mc`.`primary_key`, 0, 1) LIMIT 1", uint32(MW_WORLD_MIDGARD), guid))
                return result->Fetch()[0].Get<uint32>();
        }
        uint32 slot = 1;
        if (context.Has("mod_rowow_identity_character") == true)
            if (QueryResult result = CharacterDatabase.Query("SELECT `slot` FROM `mod_rowow_identity_character` WHERE `guid` = {}", guid))
                slot = std::clamp<uint32>(result->Fetch()[0].Get<uint8>(), 1, ROWOW_IDENTITY_SLOT_COUNT);
        if (slot != 1 && context.Has("mod_rowow_identity_slot") == true)
            if (QueryResult result = CharacterDatabase.Query("SELECT `identity` FROM `mod_rowow_identity_slot` WHERE `guid` = {} AND `slot` = {}", guid, slot))
                if (uint32 identityID = result->Fetch()[0].Get<uint32>())
                    return identityID;
        return guid; // Slot 1's, or a picked slot with no ID (slot 1 then, as the old picker and R3's record, LoadIdentitySlotRecord, read it)
    }

    // Every identity ID of the character: its guid (the first slot's), its save slots', class links', placement rows' and markers'.  Table-guarded (the
    // start-up cut may run before a table exists).  MW-DEV chunk R2's fix batch (R2-REVIEW M1): renamed from GetCharacterIdentityIDs, which the member
    // ROWOWMod::GetCharacterIdentityIDs(guid, withCutMarkers) hid inside ROWOWMod members (HandleCarriedListCommand)
    std::vector<uint32> ReadCutCharacterIdentityIDs(ROWOWCarriedCutContext const& context, uint32 guid)
    {
        std::vector<uint32> identityIDs = { guid };
        for (char const* table : { "mod_rowow_identity_slot", "mod_rowow_class_identity", "mod_rowow_identity_placement", MIGRATION_TABLE })
        {
            if (context.Has(table) == false)
                continue;
            if (QueryResult result = CharacterDatabase.Query("SELECT `identity` FROM `{}` WHERE `guid` = {} AND `identity` <> 0", table, guid))
            {
                do
                    if (std::find(identityIDs.begin(), identityIDs.end(), result->Fetch()[0].Get<uint32>()) == identityIDs.end())
                        identityIDs.push_back(result->Fetch()[0].Get<uint32>());
                while (result->NextRow());
            }
        }
        return identityIDs;
    }

    // The identity's put away rows, each with whether its item is valid to move: an item_instance row, the character's, and in no other place
    struct ROWOWStowedRowRead
    {
        ROWOWCarriedCutRow Row;
        bool IsInBagRow = false; // Named by a character_inventory row too (research 19 3.4's last count, Q5)
    };
    std::vector<ROWOWStowedRowRead> ReadStowedRows(ROWOWCarriedCutContext const& context, uint32 identityID, uint32 guid)
    {
        std::vector<ROWOWStowedRowRead> rows;
        // Its own put away row is the only one naming its item (the table's key), so that table is not a place here
        QueryResult result = CharacterDatabase.Query("SELECT `s`.`item_guid`, `s`.`bag`, `s`.`slot`, IF(`ii`.`guid` IS NULL, 0, 1) AS `has_item`, IFNULL(`ii`.`owner_guid`, 0) "
            "AS `owner`, IFNULL(`ii`.`itemEntry`, 0) AS `entry`, (SELECT COUNT(*) FROM `character_inventory` `ci` WHERE `ci`.`item` = `s`.`item_guid`) AS `bag_rows`, {} AS "
            "`other_places`, {} AS `profile_rows` FROM `mod_rowow_identity_stowed_item` `s` LEFT JOIN `item_instance` `ii` ON `ii`.`guid` = `s`.`item_guid` WHERE `s`.`guid` = {} "
            "ORDER BY `s`.`bag`, `s`.`slot`, `s`.`item_guid`", context.GetPlaceCountSql("`s`.`item_guid`", { "character_inventory", STOWED_TABLE, EVERQUEST_PROFILE_TABLE }),
            context.GetProfileCountSql("`s`.`item_guid`"), identityID);
        if (!result)
            return rows;
        do
        {
            Field* fields = result->Fetch();
            ROWOWStowedRowRead read;
            read.Row.Item = fields[0].Get<uint32>();
            read.Row.FromBag = fields[1].Get<uint8>();
            read.Row.FromSlot = fields[2].Get<uint8>();
            read.Row.Entry = uint32(fields[5].Get<uint64>());
            uint64 const bagRows = fields[6].Get<uint64>();
            uint64 const otherPlaces = fields[7].Get<uint64>();
            read.IsInBagRow = bagRows != 0;
            read.Row.IsInEverQuestProfile = fields[8].Get<uint64>() != 0;
            if (fields[3].Get<uint64>() == 0)
                read.Row.Problem = "has no item_instance row";
            else if (uint32(fields[4].Get<uint64>()) != guid)
                read.Row.Problem = Acore::StringFormat("is another character's (owner {})", fields[4].Get<uint64>());
            else if (bagRows + otherPlaces != 0)
                read.Row.Problem = Acore::StringFormat("is in {} other place(s) ({} bag rows)", bagRows + otherPlaces, bagRows);
            rows.push_back(read);
        } while (result->NextRow());
        return rows;
    }

    ROWOWCarriedCutPlan PlanCarriedSetCut(ROWOWCarriedCutContext const& context, uint32 identityID, uint8 carriedSet)
    {
        ROWOWCarriedCutPlan plan;
        plan.IdentityID = identityID;
        plan.StateFound = carriedSet;
        plan.CharacterGUID = FindIdentityCharacter(context, identityID);
        if (plan.CharacterGUID == 0)
        {
            plan.Skip("no character found for it (no characters row, or no save slot, class link or placement row names it)");
            return plan;
        }
        if (carriedSet > ROWOW_CARRIED_SET_RO)
        {
            plan.Skip(Acore::StringFormat("carried_set {} is no known state", carriedSet));
            return plan;
        }
        uint32 const guid = plan.CharacterGUID;
        // A deleted character kept by CharDelete.Method 1: the purge owns its rows (review S5: a purge queued at this start would race the cut)
        if (QueryResult result = CharacterDatabase.Query("SELECT 1 FROM `characters` WHERE `guid` = {} AND `deleteInfos_Account` IS NOT NULL", guid))
        {
            plan.Skip("the character is deleted and kept (CharDelete.Method 1): its purge deletes its rows");
            return plan;
        }
        std::vector<ROWOWStowedRowRead> stowedRows = ReadStowedRows(context, identityID, guid);

        if (carriedSet != ROWOW_CARRIED_SET_RO)
        {
            // 1: its set is put away; 0: never set apart, but put away rows it still has (UpdateCarriedSet's set-apart branch would merge them) are copied.
            // A row inside a bag place whose bag is not copied is left out too (review S4: the adoption could not put it in that bag)
            std::set<uint8> movedBagPlaces;
            for (ROWOWStowedRowRead const& read : stowedRows)
                if (read.Row.Problem.empty() == true && read.Row.FromBag == INVENTORY_SLOT_BAG_0 && read.Row.FromSlot >= INVENTORY_SLOT_BAG_START &&
                    read.Row.FromSlot < INVENTORY_SLOT_BAG_END)
                    movedBagPlaces.insert(read.Row.FromSlot);
            for (ROWOWStowedRowRead const& read : stowedRows)
            {
                ROWOWCarriedCutRow row = read.Row;
                row.ToBag = row.FromBag;
                row.ToSlot = row.FromSlot;
                if (row.Problem.empty() == true && row.FromBag != INVENTORY_SLOT_BAG_0 && movedBagPlaces.count(uint8(row.FromBag)) == 0)
                    row.Problem = Acore::StringFormat("is in bag place {}, whose bag is not moved (left out, or no put away row)", row.FromBag);
                if (row.Problem.empty() == true)
                    plan.MovedRows.push_back(row);
                else
                    plan.LeftOutRows.push_back(row);
            }
            plan.Outcome = (carriedSet == ROWOW_CARRIED_SET_NONE && stowedRows.empty() == false) ? 3 : (plan.LeftOutRows.empty() == true ? 1 : 2);
            return plan;
        }

        // 2: saved in the form.  First what must hold for the swap of places to be safe
        uint32 activeInventory = 0;
        if (context.Has("mw_character") == true)
            if (QueryResult result = CharacterDatabase.Query("SELECT `active_inventory` FROM `mw_character` WHERE `guid` = {}", guid))
                activeInventory = result->Fetch()[0].Get<uint8>();
        if (activeInventory != 0)
        {
            plan.Skip(Acore::StringFormat("saved in the form with mw_character.active_inventory {} (take it out of Midgard on the old binary first)", activeInventory));
            return plan;
        }
        std::vector<uint32> const identityIDs = ReadCutCharacterIdentityIDs(context, guid);
        uint64 const stateTwoCount = QueryCount(Acore::StringFormat("SELECT COUNT(*) AS `n` FROM `mod_rowow_identity` `i` WHERE `i`.`carried_set` = 2 AND `i`.`guid` IN ({}) AND "
            "NOT EXISTS (SELECT 1 FROM `mod_rowow_identity_carried_migration` `m` WHERE `m`.`identity` = `i`.`guid`)", JoinIDs(identityIDs)));
        if (stateTwoCount > 1)
        {
            plan.Skip(Acore::StringFormat("the character has {} identities saved in the form (carried_set 2): only one can hold its own set", stateTwoCount));
            return plan;
        }
        uint32 const inUseID = FindIdentityInUse(context, guid);
        if (inUseID != identityID)
        {
            plan.Skip(Acore::StringFormat("saved in the form but not the identity in use (identity {} is)", inUseID));
            return plan;
        }

        // The character's own set (the put away rows): S1's places, Q5, and the containers each bag place's rows go into
        std::map<uint8, ROWOWCarriedCutRow const*> containersByPlace;
        std::map<uint8, bool> isInvalidContainerAt;
        std::set<std::pair<uint32, uint8>> places;
        for (ROWOWStowedRowRead const& read : stowedRows)
        {
            ROWOWCarriedCutRow const& row = read.Row;
            if (read.IsInBagRow == true)
            {
                plan.Skip(Acore::StringFormat("put away item {} is in character_inventory too (Q5)", row.Item));
                return plan;
            }
            bool const isBagPlace = row.FromBag == INVENTORY_SLOT_BAG_0 && row.FromSlot >= INVENTORY_SLOT_BAG_START && row.FromSlot < INVENTORY_SLOT_BAG_END;
            ItemTemplate const* itemTemplate = sObjectMgr->GetItemTemplate(row.Entry);
            if (isBagPlace == true && row.Problem.empty() == false)
                isInvalidContainerAt[row.FromSlot] = true;
            if (row.Problem.empty() == false)
                continue;
            if (row.FromBag != INVENTORY_SLOT_BAG_0 && (row.FromBag < INVENTORY_SLOT_BAG_START || row.FromBag >= INVENTORY_SLOT_BAG_END))
            {
                plan.Skip(Acore::StringFormat("put away item {} has bag {}, neither 255 nor a bag place 19-22", row.Item, row.FromBag));
                return plan;
            }
            if (row.FromBag == INVENTORY_SLOT_BAG_0 && (row.FromSlot < INVENTORY_SLOT_BAG_START || row.FromSlot >= INVENTORY_SLOT_ITEM_END))
            {
                plan.Skip(Acore::StringFormat("put away item {} has slot {} of bag 255, outside 19-38", row.Item, row.FromSlot));
                return plan;
            }
            if (isBagPlace == true && (itemTemplate == nullptr || itemTemplate->ContainerSlots == 0))
            {
                plan.Skip(Acore::StringFormat("put away item {} (entry {}) is at bag place {} but is no container", row.Item, row.Entry, row.FromSlot));
                return plan;
            }
            if (places.insert({ row.FromBag, row.FromSlot }).second == false)
            {
                plan.Skip(Acore::StringFormat("two put away rows are at {}/{}", row.FromBag, row.FromSlot));
                return plan;
            }
            if (isBagPlace == true)
                containersByPlace[row.FromSlot] = &row;
        }
        for (ROWOWStowedRowRead const& read : stowedRows)
        {
            ROWOWCarriedCutRow row = read.Row;
            if (row.Problem.empty() == false)
            {
                plan.LeftOutRows.push_back(row);
                continue;
            }
            row.ToSlot = row.FromSlot;
            row.ToBag = 0;
            if (row.FromBag != INVENTORY_SLOT_BAG_0)
            {
                auto containerIter = containersByPlace.find(uint8(row.FromBag));
                if (containerIter == containersByPlace.end())
                {
                    plan.Skip(Acore::StringFormat("put away item {} is in bag place {}, which has {}", row.Item, row.FromBag, isInvalidContainerAt.count(uint8(row.FromBag)) != 0 ?
                        "a container that is left out as invalid" : "no container"));
                    return plan;
                }
                ItemTemplate const* containerTemplate = sObjectMgr->GetItemTemplate(containerIter->second->Entry);
                ItemTemplate const* itemTemplate = sObjectMgr->GetItemTemplate(row.Entry);
                if (containerTemplate == nullptr || row.FromSlot >= containerTemplate->ContainerSlots)
                {
                    plan.Skip(Acore::StringFormat("put away item {} is at slot {} of bag place {}, past its container's {} slots", row.Item, row.FromSlot, row.FromBag,
                        containerTemplate != nullptr ? containerTemplate->ContainerSlots : 0));
                    return plan;
                }
                if (itemTemplate == nullptr || ItemCanGoIntoBag(itemTemplate, containerTemplate) == false)
                {
                    plan.Skip(Acore::StringFormat("put away item {} (entry {}) cannot go into its container {} (entry {})", row.Item, row.Entry, containerIter->second->Item,
                        containerIter->second->Entry));
                    return plan;
                }
                row.ToBag = containerIter->second->Item;
            }
            plan.ReturnedRows.push_back(row);
        }
        std::vector<uint32> returnedBagIDs;
        for (auto const& containerPair : containersByPlace)
            returnedBagIDs.push_back(containerPair.second->Item);
        if (returnedBagIDs.empty() == false)
        {
            uint64 const rowsInReturnedBags = QueryCount(Acore::StringFormat("SELECT COUNT(*) AS `n` FROM `character_inventory` WHERE `guid` = {} AND `bag` IN ({})", guid,
                JoinIDs(returnedBagIDs)));
            if (rowsInReturnedBags != 0)
            {
                plan.Skip(Acore::StringFormat("{} character_inventory rows are already inside a put away bag that would come back (S2)", rowsInReturnedBags));
                return plan;
            }
        }

        // The form's set (the stock places now): every row must be a valid item of the character, in no other place (S2)
        std::map<uint32, uint8> bagPlacesByBagID;
        if (QueryResult result = CharacterDatabase.Query("SELECT `item`, `slot` FROM `character_inventory` WHERE `guid` = {} AND `bag` = 0 AND `slot` >= {} AND `slot` < {}", guid,
            uint32(INVENTORY_SLOT_BAG_START), uint32(INVENTORY_SLOT_BAG_END)))
        {
            do
                bagPlacesByBagID[result->Fetch()[0].Get<uint32>()] = result->Fetch()[1].Get<uint8>();
            while (result->NextRow());
        }
        std::string carriedAreaSql = Acore::StringFormat("`ci`.`bag` = 0 AND `ci`.`slot` >= {} AND `ci`.`slot` < {}", uint32(INVENTORY_SLOT_BAG_START),
            uint32(INVENTORY_SLOT_ITEM_END));
        if (bagPlacesByBagID.empty() == false)
        {
            std::vector<uint32> bagIDs;
            for (auto const& bagPair : bagPlacesByBagID)
                bagIDs.push_back(bagPair.first);
            carriedAreaSql = Acore::StringFormat("({}) OR `ci`.`bag` IN ({})", carriedAreaSql, JoinIDs(bagIDs));
        }
        if (QueryResult result = CharacterDatabase.Query("SELECT `ci`.`bag`, `ci`.`slot`, `ci`.`item`, IF(`ii`.`guid` IS NULL, 0, 1) AS `has_item`, IFNULL(`ii`.`owner_guid`, 0) AS "
            "`owner`, IFNULL(`ii`.`itemEntry`, 0) AS `entry`, {} AS `other_places`, {} AS `profile_rows` FROM `character_inventory` `ci` LEFT JOIN `item_instance` `ii` ON "
            "`ii`.`guid` = `ci`.`item` WHERE `ci`.`guid` = {} AND ({}) ORDER BY `ci`.`bag`, `ci`.`slot`", context.GetPlaceCountSql("`ci`.`item`", { "character_inventory",
            EVERQUEST_PROFILE_TABLE }), context.GetProfileCountSql("`ci`.`item`"), guid, carriedAreaSql))
        {
            do
            {
                Field* fields = result->Fetch();
                ROWOWCarriedCutRow row;
                row.FromBag = fields[0].Get<uint32>();
                row.FromSlot = fields[1].Get<uint8>();
                row.Item = fields[2].Get<uint32>();
                row.Entry = uint32(fields[5].Get<uint64>());
                row.IsInEverQuestProfile = fields[7].Get<uint64>() != 0;
                if (fields[3].Get<uint64>() == 0 || uint32(fields[4].Get<uint64>()) != guid || fields[6].Get<uint64>() != 0)
                {
                    plan.Skip(Acore::StringFormat("item {} in the stock places {}", row.Item, fields[3].Get<uint64>() == 0 ? "has no item_instance row" :
                        (uint32(fields[4].Get<uint64>()) != guid ? Acore::StringFormat("is another character's (owner {})", fields[4].Get<uint64>()) :
                        Acore::StringFormat("is in {} other place(s) (a put away or pending row, a mail, a bank...)", fields[6].Get<uint64>()))));
                    return plan;
                }
                row.ToSlot = row.FromSlot;
                row.ToBag = row.FromBag == 0 ? uint32(INVENTORY_SLOT_BAG_0) : uint32(bagPlacesByBagID[row.FromBag]);
                plan.MovedRows.push_back(row);
            } while (result->NextRow());
        }
        // Review M2: an item of the stock places that a pre-rewrite EverQuest profile row names is safe in character_inventory today (the core's first
        // import of that class skips it, CHAR_SEL_MW_IMPORT_ITEM_CHECK), but that check does not know the pending table: moved there, the import would
        // take it a second time.  So the identity waits: a GM moves the item or clears the stale profile row (.ro carried check lists it)
        for (ROWOWCarriedCutRow const& row : plan.MovedRows)
        {
            if (row.IsInEverQuestProfile == true)
            {
                plan.Skip(Acore::StringFormat("item {} (entry {}) in the stock places is also named by a pre-rewrite EverQuest profile row (the core's import does not "
                    "check the pending table)", row.Item, row.Entry));
                return plan;
            }
        }
        plan.Outcome = plan.LeftOutRows.empty() == true ? 1 : 2;
        return plan;
    }

    std::string GetRowPlaceText(uint32 bag, uint8 slot)
    {
        return Acore::StringFormat("{}/{}", bag, slot);
    }

    // One identity's plan into the character's transaction: each move an INSERT ... SELECT from the live row (so it moves nothing that is no longer
    // there), a delete only of what the pending table now holds, the marker last
    void AppendCarriedSetCut(CharacterDatabaseTransaction trans, ROWOWCarriedCutPlan const& plan, uint32 now)
    {
        uint32 const identityID = plan.IdentityID;
        uint32 const guid = plan.CharacterGUID;
        std::vector<uint32> movedIDs;
        for (ROWOWCarriedCutRow const& row : plan.MovedRows)
            movedIDs.push_back(row.Item);
        if (plan.StateFound == ROWOW_CARRIED_SET_RO)
        {
            // Never a delete before the pending insert: the stock rows into the pending table, then out of character_inventory, then the character's own back
            for (ROWOWCarriedCutRow const& row : plan.MovedRows)
                trans->Append("INSERT INTO `mod_rowow_identity_carried_pending` (`identity`, `item`, `bag`, `slot`) SELECT {}, `item`, {}, `slot` FROM `character_inventory` WHERE "
                    "`guid` = {} AND `item` = {} AND `bag` = {} AND `slot` = {}", identityID, row.ToBag, guid, row.Item, row.FromBag, uint32(row.FromSlot));
            if (movedIDs.empty() == false)
                trans->Append("DELETE `ci` FROM `character_inventory` `ci` JOIN `mod_rowow_identity_carried_pending` `p` ON `p`.`item` = `ci`.`item` AND `p`.`identity` = {} "
                    "WHERE `ci`.`guid` = {} AND `ci`.`item` IN ({})", identityID, guid, JoinIDs(movedIDs));
            for (ROWOWCarriedCutRow const& row : plan.ReturnedRows)
                trans->Append("INSERT INTO `character_inventory` (`guid`, `bag`, `slot`, `item`) SELECT {}, {}, `slot`, `item_guid` FROM `mod_rowow_identity_stowed_item` WHERE "
                    "`guid` = {} AND `item_guid` = {} AND `bag` = {} AND `slot` = {}", guid, row.ToBag, identityID, row.Item, row.FromBag, uint32(row.FromSlot));
        }
        else if (movedIDs.empty() == false)
            trans->Append("INSERT INTO `mod_rowow_identity_carried_pending` (`identity`, `item`, `bag`, `slot`) SELECT `guid`, `item_guid`, `bag`, `slot` FROM "
                "`mod_rowow_identity_stowed_item` WHERE `guid` = {} AND `item_guid` IN ({})", identityID, JoinIDs(movedIDs));
        trans->Append("INSERT INTO `mod_rowow_identity_carried_migration` (`identity`, `guid`, `state_found`, `items_moved`, `items_returned`, `items_left_out`, `outcome`, "
            "`migrated_at`, `class_id`, `adopted_at`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, 0, 0)", identityID, guid, uint32(plan.StateFound), uint32(plan.MovedRows.size()),
            uint32(plan.ReturnedRows.size()), uint32(plan.LeftOutRows.size()), uint32(plan.Outcome), now);
    }

    // Every identity of one character in ONE transaction (review S2: cut whole or not at all), the character's row locked first (as chunk 10.5's mail).
    // Waited for (startup, no session)
    bool CommitCharacterCarriedSetCut(std::vector<ROWOWCarriedCutPlan> const& plans, uint32 now)
    {
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        CharacterDatabasePreparedStatement* lockStmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
        lockStmt->SetData(0, plans.front().CharacterGUID);
        trans->Append(lockStmt);
        for (ROWOWCarriedCutPlan const& plan : plans)
            AppendCarriedSetCut(trans, plan, now);
        return CharacterDatabase.AsyncCommitTransaction(trans).m_future.get();
    }

    // Plans every identity listed, grouped by character, a character cut whole or not at all (review S2): when one of its identities cannot be cut,
    // each of the others is skipped too, naming it.  An identity with no character is a group of its own.  The one planner behind the cut, .ro carried
    // list and .ro carried check.  Ticks the world loop counter as the world loop does, per character (review S7: the freeze detector runs already)
    std::vector<std::vector<ROWOWCarriedCutPlan>> PlanCarriedSetCuts(ROWOWCarriedCutContext const& context, std::vector<std::pair<uint32, uint8>> const& identities)
    {
        std::vector<std::vector<ROWOWCarriedCutPlan>> groups;
        std::map<uint32, std::size_t> groupByCharacter;
        for (auto const& identityPair : identities)
        {
            ROWOWCarriedCutPlan plan = PlanCarriedSetCut(context, identityPair.first, identityPair.second);
            ++World::m_worldLoopCounter;
            if (plan.CharacterGUID == 0)
            {
                groups.push_back({ plan });
                continue;
            }
            auto groupIter = groupByCharacter.find(plan.CharacterGUID);
            if (groupIter == groupByCharacter.end())
            {
                groupByCharacter[plan.CharacterGUID] = groups.size();
                groups.push_back({ plan });
            }
            else
                groups[groupIter->second].push_back(plan);
        }
        for (std::vector<ROWOWCarriedCutPlan>& group : groups)
        {
            auto skippedIter = std::find_if(group.begin(), group.end(), [](ROWOWCarriedCutPlan const& plan) { return plan.IsSkipped; });
            if (skippedIter == group.end())
                continue;
            std::string const reason = Acore::StringFormat("skipped with its character: identity {} cannot be cut ({})", skippedIter->IdentityID, skippedIter->SkipReason);
            for (ROWOWCarriedCutPlan& plan : group)
                if (plan.IsSkipped == false)
                    plan.Skip(reason);
        }
        return groups;
    }

    // Every identity with no marker, with its carried_set
    std::vector<std::pair<uint32, uint8>> ReadUnmarkedIdentities()
    {
        std::vector<std::pair<uint32, uint8>> identities;
        if (QueryResult result = CharacterDatabase.Query("SELECT `i`.`guid`, `i`.`carried_set` FROM `mod_rowow_identity` `i` LEFT JOIN `mod_rowow_identity_carried_migration` "
            "`m` ON `m`.`identity` = `i`.`guid` WHERE `m`.`identity` IS NULL ORDER BY `i`.`guid`"))
        {
            do
                identities.push_back({ result->Fetch()[0].Get<uint32>(), result->Fetch()[1].Get<uint8>() });
            while (result->NextRow());
        }
        return identities;
    }

    // After the commit: the rows as planned.  Empty when they are
    std::string CheckCommittedCut(ROWOWCarriedCutPlan const& plan)
    {
        std::string problems;
        uint64 const pendingRows = QueryCount(Acore::StringFormat("SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_carried_pending` WHERE `identity` = {}", plan.IdentityID));
        if (pendingRows != plan.MovedRows.size())
            problems += Acore::StringFormat(" {} pending rows for {} moved;", pendingRows, plan.MovedRows.size());
        if (!CharacterDatabase.Query("SELECT 1 FROM `mod_rowow_identity_carried_migration` WHERE `identity` = {}", plan.IdentityID))
            problems += " no marker;";
        if (plan.StateFound == ROWOW_CARRIED_SET_RO)
        {
            std::vector<uint32> movedIDs;
            std::vector<uint32> returnedIDs;
            for (ROWOWCarriedCutRow const& row : plan.MovedRows)
                movedIDs.push_back(row.Item);
            for (ROWOWCarriedCutRow const& row : plan.ReturnedRows)
                returnedIDs.push_back(row.Item);
            if (movedIDs.empty() == false)
                if (uint64 stillInBags = QueryCount(Acore::StringFormat("SELECT COUNT(*) AS `n` FROM `character_inventory` WHERE `item` IN ({})", JoinIDs(movedIDs))))
                    problems += Acore::StringFormat(" {} moved items still in character_inventory;", stillInBags);
            if (returnedIDs.empty() == false)
            {
                uint64 const returnedRows = QueryCount(Acore::StringFormat("SELECT COUNT(*) AS `n` FROM `character_inventory` WHERE `guid` = {} AND `item` IN ({})",
                    plan.CharacterGUID, JoinIDs(returnedIDs)));
                if (returnedRows != returnedIDs.size())
                    problems += Acore::StringFormat(" {} character_inventory rows for {} returned;", returnedRows, returnedIDs.size());
            }
        }
        return problems;
    }

    // Review S5: startup steps before OnStartup queue asynchronous characters transactions (old mails returned or deleted, the purge of deleted
    // characters), and the cut reads through the synchronous connections.  A waited transaction behind them, again while the queue is not empty: with
    // one async worker (the default) every queued write is done when it returns.  MW-DEV chunk R3's fix batch (R3-REVIEW S3): the waits are
    // ROWOWMod::WaitForQueuedCharacterWrites now (below), shared with FlushCharacterWrites; the cut's line is unchanged
    void WaitForQueuedCharacterWrites()
    {
        if (ROWOWMod::WaitForQueuedCharacterWrites() == false)
            LOG_ERROR("module.ROWOW", "Carried-set cut: the characters database's async queue is still not empty after 10 waits; the cut reads what is committed now");
    }

    void CutCarriedSets(ROWOWCarriedCutContext const& context)
    {
        uint32 const now = uint32(GameTime::GetGameTime().count());
        uint32 const startMSTime = getMSTime();
        uint32 cutCount = 0;
        uint32 skipCount = 0;
        uint32 failCount = 0;
        uint32 leftOutCount = 0;
        std::map<uint8, uint32> outcomeCounts;
        WaitForQueuedCharacterWrites();
        std::vector<std::pair<uint32, uint8>> const identities = ReadUnmarkedIdentities();
        std::vector<std::vector<ROWOWCarriedCutPlan>> const groups = PlanCarriedSetCuts(context, identities);
        LOG_INFO("module.ROWOW", "Carried-set cut: {} identities with no marker planned ({} characters) in {} ms", identities.size(), groups.size(), getMSTimeDiff(startMSTime,
            getMSTime()));
        uint32 groupCount = 0;
        for (std::vector<ROWOWCarriedCutPlan> const& group : groups)
        {
            // Review S7: the freeze detector is armed before OnStartup and watches the world loop's counter, which does not move until the loop starts: each
            // character counts as a loop, as the world loop counts each update.  And a line every 1000 characters
            ++World::m_worldLoopCounter;
            if (++groupCount % 1000 == 0)
                LOG_INFO("module.ROWOW", "Carried-set cut: {} of {} characters done ({} ms)", groupCount, groups.size(), getMSTimeDiff(startMSTime, getMSTime()));
            if (group.front().IsSkipped == true) // All or none (PlanCarriedSetCuts)
            {
                for (ROWOWCarriedCutPlan const& plan : group)
                {
                    LOG_ERROR("module.ROWOW", "Carried-set cut: identity {} (character {}, carried_set {}) skipped, nothing written: {}", plan.IdentityID, plan.CharacterGUID,
                        uint32(plan.StateFound), plan.SkipReason);
                    skipCount++;
                }
                continue;
            }
            for (ROWOWCarriedCutPlan const& plan : group)
            {
                for (ROWOWCarriedCutRow const& row : plan.LeftOutRows)
                    LOG_ERROR("module.ROWOW", "Carried-set cut: identity {} (character {}): put away item {} (entry {}) at {} {}: left out (its row stays as a record)",
                        plan.IdentityID, plan.CharacterGUID, row.Item, row.Entry, GetRowPlaceText(row.FromBag, row.FromSlot), row.Problem);
                // (State 2 never gets here with one: PlanCarriedSetCut skips it, review M2)
                for (std::vector<ROWOWCarriedCutRow> const* rows : { &plan.MovedRows, &plan.ReturnedRows })
                    for (ROWOWCarriedCutRow const& row : *rows)
                        if (row.IsInEverQuestProfile == true)
                            LOG_ERROR("module.ROWOW", "Carried-set cut: identity {} (character {}): item {} (entry {}) is also named by a pre-rewrite EverQuest profile row "
                                "(mod_everquest_character_class_inventory, read only, not a place): it moves with its set all the same", plan.IdentityID, plan.CharacterGUID,
                                row.Item, row.Entry);
                for (ROWOWCarriedCutRow const& row : plan.MovedRows)
                    if (MWWorlds::GetItemWorld(row.Entry) != MW_WORLD_MIDGARD)
                        LOG_INFO("module.ROWOW", "Carried-set cut: identity {} (character {}): item {} (entry {}) is not a Midgard item and moves with the Ragnarok set "
                            "(research 19 3.4: the player moves it out)", plan.IdentityID, plan.CharacterGUID, row.Item, row.Entry);
            }
            if (CommitCharacterCarriedSetCut(group, now) == false)
            {
                LOG_ERROR("module.ROWOW", "Carried-set cut: character {} ({} identities): the transaction did not commit, so nothing changed (tried again at the next start)",
                    group.front().CharacterGUID, group.size());
                failCount += uint32(group.size());
                continue;
            }
            for (ROWOWCarriedCutPlan const& plan : group)
            {
                // A mismatch only logs, and the marker stays (review N4): a marker without all its pending rows is safer than pending rows with no marker while
                // the put away rows would still be read as live; the stowed rows are never touched, so nothing is lost either way
                std::string problems = CheckCommittedCut(plan);
                if (problems.empty() == false)
                    LOG_ERROR("module.ROWOW", "Carried-set cut: identity {} (character {}): committed, but its rows are not as planned:{} (.ro carried list shows them)",
                        plan.IdentityID, plan.CharacterGUID, problems);
                LOG_INFO("module.ROWOW", "Carried-set cut: identity {} (character {}, carried_set {}) cut, outcome {}: {} rows into the pending table, {} back into the bags, "
                    "{} left out", plan.IdentityID, plan.CharacterGUID, uint32(plan.StateFound), uint32(plan.Outcome), plan.MovedRows.size(), plan.ReturnedRows.size(),
                    plan.LeftOutRows.size());
                cutCount++;
                leftOutCount += uint32(plan.LeftOutRows.size());
                outcomeCounts[plan.Outcome]++;
            }
        }
        // MW-DEV chunk W3b phase B fix batch (Integrator): a clean run's lines never hold the word "failed"; a separate error line says it only when a
        // commit really failed.  MW-DEV chunk RO-H1b (R3-PROOF F-2, W3b F-4): nor "skipped" or "errors" (errgate's problem words); both counts stay in
        // the line, and each skipped identity and a failed commit still have their own ERROR line
        LOG_INFO("module.ROWOW", "Carried-set cut done: {} identities with no marker found, {} cut (outcome 1: {}, 2: {}, 3: {}; {} rows left out); problem "
            "identities: {} set aside unwritten, {} not committed ({} ms)", identities.size(), cutCount, outcomeCounts[1], outcomeCounts[2], outcomeCounts[3],
            leftOutCount, skipCount, failCount, getMSTimeDiff(startMSTime, getMSTime()));
        if (failCount != 0)
            LOG_ERROR("module.ROWOW", "Carried-set cut: {} identities failed to commit: nothing of theirs changed, and the next start tries them again", failCount);
    }

    void SendLine(ChatHandler* handler, std::string const& line)
    {
        handler->SendSysMessage(line);
    }
}

bool ROWOWMod::WaitForQueuedCharacterWrites()
{
    // The cut's waits (review S5), moved here unchanged by MW-DEV chunk R3's fix batch (R3-REVIEW S3) so FlushCharacterWrites can use them when
    // CharacterDatabase.WorkerThreads is not 1.  A waited transaction behind what is queued, again while the queue is not empty, at most 10 times
    for (uint32 round = 0; round < 10; round++)
    {
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        CharacterDatabasePreparedStatement* lockStmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
        lockStmt->SetData(0, uint32(0)); // No character has guid 0: a statement that waits its turn and changes nothing
        trans->Append(lockStmt);
        CharacterDatabase.AsyncCommitTransaction(trans).m_future.get();
        if (CharacterDatabase.QueueSize() == 0)
            return true;
    }
    return false;
}

void ROWOWMod::ReadCarriedSetCutStateLocked() const
{
    // Whether the new tables exist and any marker does.  Two reads, once per process (and again after the cut writes): the first gate to ask may be the
    // purge of deleted characters (Player::DeleteOldCharacters, inside SetInitialWorldSettings, after the database updater, before OnStartup: review M1)
    CarriedSetCutTablesState = false;
    CarriedSetCutMarkersState = false;
    if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) AS `n` FROM `information_schema`.`tables` WHERE `table_schema` = DATABASE() AND `table_name` IN "
        "('mod_rowow_identity_carried_migration', 'mod_rowow_identity_carried_pending', 'mod_rowow_identity_stowed_item', 'character_inventory')"))
        CarriedSetCutTablesState = result->Fetch()[0].Get<uint64>() == 4;
    if (CarriedSetCutTablesState == true)
        CarriedSetCutMarkersState = bool(CharacterDatabase.Query("SELECT 1 FROM `mod_rowow_identity_carried_migration` LIMIT 1"));
    IsCarriedSetCutStateRead = true;
}

bool ROWOWMod::AreCarriedSetCutTablesReady() const
{
    std::lock_guard<std::mutex> guard(CarriedSetCutStateMutex);
    if (IsCarriedSetCutStateRead == false)
        ReadCarriedSetCutStateLocked();
    return CarriedSetCutTablesState;
}

bool ROWOWMod::HasCarriedSetCutMarkers() const
{
    std::lock_guard<std::mutex> guard(CarriedSetCutStateMutex);
    if (IsCarriedSetCutStateRead == false)
        ReadCarriedSetCutStateLocked();
    return CarriedSetCutTablesState == true && CarriedSetCutMarkersState == true;
}

void ROWOWMod::NoteCarriedSetCutMarkerWritten() const
{
    // MW-DEV chunk W3b (review M3): SaveIdentity appended a new identity's marker.  From now the gates ask the database (a query that finds nothing until
    // the transaction commits answers "not cut", which for a new identity is the same: it has no old rows).  The state is read first when it was not yet,
    // so a later first read cannot put it back to "no markers" before the commit
    std::lock_guard<std::mutex> guard(CarriedSetCutStateMutex);
    if (IsCarriedSetCutStateRead == false)
        ReadCarriedSetCutStateLocked();
    if (CarriedSetCutTablesState == true)
        CarriedSetCutMarkersState = true;
}

void ROWOWMod::RunCarriedSetCut()
{
    // OnStartup, after LoadLastIdentityID: Main.cpp starts the network before OnStartup, but sessions are only added and logins handled in the world loop,
    // after it; a standby process waits inside SetInitialWorldSettings, before it.  So no character is loaded while this runs (the world thread).  Only
    // the cut needs ROWOW.Enabled: the gates' state is read whatever it says (review S1).  MW-DEV chunk W3b (plan 5.1): the cut runs at every start (the
    // switch ROWOW.CarriedSetCut is retired); after the first start that cut everything it plans nothing (one read finds no unmarked identity)
    if (IsEnabled == false)
        return;
    if (AreCarriedSetCutTablesReady() == false)
    {
        LOG_ERROR("module.ROWOW", "ROWOWMod::RunCarriedSetCut found no {} or {} table (the module's character database updates), so no identity is cut: an "
            "identity's old carried set is not read either, and a character with an unmarked identity in state 2 cannot log in", MIGRATION_TABLE, PENDING_TABLE);
        return;
    }
    if (sMWStandby->BesideOutgoing() == true || sMWStandby->Deferring() == true)
    {
        // MW-DEV chunk W3b (fix batch S1): refused LOUDLY, never silently.  W3b's activation is a stop-and-start (MW-DEVOPS); a rollover start does not
        // cut, so every character with an identity still in state 2 and unmarked (saved in Midgard on the old binary) is refused at login until a
        // stop-and-start: the count is logged here, and each refusal's line says this start did not cut
        CarriedSetCutSkipReason = "a rollover start: another process of the realm still had players";
        uint64 refusableCount = 0;
        if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) FROM `mod_rowow_identity` `i` WHERE (`i`.`carried_set` = {} AND NOT EXISTS (SELECT 1 FROM "
            "`mod_rowow_identity_carried_migration` `m` WHERE `m`.`identity` = `i`.`guid`)) OR `i`.`carried_set` NOT IN ({}, {}, {})", uint32(ROWOW_CARRIED_SET_RO),
            uint32(ROWOW_CARRIED_SET_NONE), uint32(ROWOW_CARRIED_SET_WOW), uint32(ROWOW_CARRIED_SET_RO)))
            refusableCount = result->Fetch()[0].Get<uint64>();
        LOG_ERROR("module.ROWOW", "Carried-set cut: SKIPPED at this start: another process of the realm still has players (a rollover window), and the cut rewrites "
            "character rows (SHARED.md section 9).  {} identities are unmarked in state 2 (or an unknown state): their characters are REFUSED at login until the "
            "server is stopped with no other process running and started again (W3b's activation must be a stop-and-start)", refusableCount);
    }
    else
        CutCarriedSets(ReadCarriedCutContext());
    {
        // The cut wrote markers: the gates read the state again (before any session)
        std::lock_guard<std::mutex> guard(CarriedSetCutStateMutex);
        ReadCarriedSetCutStateLocked();
    }
    LOG_INFO("module.ROWOW", "Carried-set cut: {}", HasCarriedSetCutMarkers() == true ? "identities are cut: the markers gate the old carried rows" :
        "no identity is cut");
}

bool ROWOWMod::IsIdentityCarriedSetCut(ObjectGuid::LowType identityID) const
{
    // Any thread (a load, a save, the mail's update, the purge): a plain read.  No query at all while no marker exists (HasCarriedSetCutMarkers)
    if (identityID == 0 || HasCarriedSetCutMarkers() == false)
        return false;
    return bool(CharacterDatabase.Query("SELECT 1 FROM `mod_rowow_identity_carried_migration` WHERE `identity` = {}", identityID));
}

void ROWOWMod::ReadCarriedSetCutMarkers(Player* player, ROWOWIdentity& identity) const
{
    // LoadIdentityRows, before its row (review M1 a: a reset deletes the row and keeps the marker).  The identity's own marker.  RecordedCarriedSet: the
    // marker's state_found until the row is read (S8: a reset's new identity writes the record back).  A marker with this ID but another character's guid
    // (review S6: an ID given out again before LoadLastIdentityID counted markers) is logged and STILL gates: the put away rows are keyed by the ID alone
    // (fail closed; W3b: no carried set is loaded from them in any case).  MW-DEV chunk W3b: the character's other markers are no longer asked (the
    // per-character swap gate went with the swap)
    identity.IsCarriedSetCut = false;
    identity.RecordedCarriedSet = ROWOW_CARRIED_SET_NONE;
    if (HasCarriedSetCutMarkers() == false)
        return;
    uint32 const guid = player->GetGUID().GetCounter();
    if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `state_found` FROM `mod_rowow_identity_carried_migration` WHERE `identity` = {}", identity.IdentityID))
    {
        Field* fields = result->Fetch();
        if (fields[0].Get<uint32>() != guid)
            LOG_ERROR("module.ROWOW", "ROWOWMod::ReadCarriedSetCutMarkers: identity {} of {} ({}) has a carried-set cut marker naming character {}: treated as cut all "
                "the same (an identity ID given out twice?)", identity.IdentityID, player->GetName(), guid, fields[0].Get<uint32>());
        identity.IsCarriedSetCut = true;
        identity.RecordedCarriedSet = fields[1].Get<uint8>();
    }
}

uint32 ROWOWMod::GetLoginRefusingCarriedIdentity(ObjectGuid::LowType guid, uint8& carriedSet) const
{
    // MW-DEV chunk W3b (plan 5.3, review S4): the cut skipped an identity (W3a's reasons: .ro carried list names it) and the next start has not cut it
    // yet.  In state 2 the stock places held its Ragnarok set and its put away rows the character's own bags, which nothing reads any more (the swap is
    // gone): the character would play without its own bags, and its saves would make the next cut's state 2 wrong.  An unknown carried_set is refused
    // too, marked or not (fail closed, plan 5.3 as written).  States 0 and 1 log in (their old rows wait, unread, for the next cut).  Every identity of
    // the character, as the planner lists them (ReadCutCharacterIdentityIDs: its guid, save slots, class links, placement rows, markers), in ONE query (fix
    // batch S2: no information_schema read per login; the slot, link and placement tables are the module's own, read unguarded elsewhere, and the
    // marker table is asked only when AreCarriedSetCutTablesReady, which is cached).  A database without the cut's tables: none is marked
    carriedSet = ROWOW_CARRIED_SET_NONE;
    if (guid == 0)
        return 0;
    bool const hasMarkerTable = AreCarriedSetCutTablesReady();
    std::string const markerIDsSql = hasMarkerTable == true ? Acore::StringFormat(" UNION SELECT `identity` FROM `mod_rowow_identity_carried_migration` WHERE "
        "`guid` = {}", guid) : "";
    std::string const unmarkedSql = hasMarkerTable == true ? " AND NOT EXISTS (SELECT 1 FROM `mod_rowow_identity_carried_migration` `m` WHERE "
        "`m`.`identity` = `i`.`guid`)" : "";
    if (QueryResult result = CharacterDatabase.Query("SELECT `i`.`guid`, `i`.`carried_set` FROM `mod_rowow_identity` `i` WHERE `i`.`guid` IN (SELECT {0} UNION "
        "SELECT `identity` FROM `mod_rowow_identity_slot` WHERE `guid` = {0} UNION SELECT `identity` FROM `mod_rowow_class_identity` WHERE `guid` = {0} UNION "
        "SELECT `identity` FROM `mod_rowow_identity_placement` WHERE `guid` = {0}{1}) AND ((`i`.`carried_set` = {2}{3}) OR `i`.`carried_set` NOT IN ({4}, {5}, {2})) "
        "ORDER BY `i`.`guid` LIMIT 1", guid, markerIDsSql, uint32(ROWOW_CARRIED_SET_RO), unmarkedSql, uint32(ROWOW_CARRIED_SET_NONE),
        uint32(ROWOW_CARRIED_SET_WOW)))
    {
        carriedSet = result->Fetch()[1].Get<uint8>();
        return result->Fetch()[0].Get<uint32>();
    }
    return 0;
}

bool ROWOWMod::IsLoginRefused(Player* player) const
{
    // MW-DEV chunk W3b (fix batch S0).  The first call for the Player object decides, from the database (kept per login: a startup cache is not safe,
    // review S2: an outgoing process in a rollover window still saves carried_set 2).  GetIdentity calls it before its first load, so no identity row is
    // read, no equipment set is put in use and no legacy worn row is moved for a refused character; the hooks that do the module's work ask it too
    if (IsEnabled == false || player == nullptr)
        return false;
    ROWOWLoginRefusal* refusal = player->CustomData.GetDefault<ROWOWLoginRefusal>("ROWOWLoginRefusal");
    if (refusal->IsChecked == true)
        return refusal->IsRefused;
    refusal->IsChecked = true;
    refusal->IdentityID = GetLoginRefusingCarriedIdentity(player->GetGUID().GetCounter(), refusal->CarriedSet);
    refusal->IsRefused = refusal->IdentityID != 0;
    if (refusal->IsRefused == true)
        LOG_ERROR("module.ROWOW", "{} ({}) is refused at login: its Ragnarok identity {} has no carried-set cut marker and carried_set {} (its own bags would be "
            "unreachable), so nothing of the module runs for it and it is kicked: {}", player->GetName(), player->GetGUID().GetCounter(), refusal->IdentityID,
            uint32(refusal->CarriedSet), CarriedSetCutSkipReason.empty() == true ? std::string("a Game Master repairs it (.ro carried list) and the next start cuts it") :
            "THIS START DID NOT CUT (" + CarriedSetCutSkipReason + "): stop the server with no other process of the realm running and start it again; that "
            "start cuts it");
    return refusal->IsRefused;
}

void ROWOWMod::KickRefusedLogin(Player* player) const
{
    // Once.  The arrival hook (OnPlayerSendInitialPacketsBeforeAddToMap) is the first one with the session ready for a line; the kick closes the socket and
    // the session's next update logs the character out (its save writes no identity row: SaveIdentity asks IsLoginRefused)
    ROWOWLoginRefusal* refusal = player != nullptr ? player->CustomData.Get<ROWOWLoginRefusal>("ROWOWLoginRefusal") : nullptr;
    if (refusal == nullptr || refusal->IsRefused == false || refusal->IsKicked == true || player->GetSession() == nullptr)
        return;
    refusal->IsKicked = true;
    ChatHandler(player->GetSession()).SendSysMessage("Your character's Ragnarok Online bags need a Game Master before you can play.");
    player->GetSession()->KickPlayer("ROWOW: an identity the carried-set cut could not mark");
}

bool ROWOWMod::IsItemHeldByModule(ObjectGuid::LowType characterGuid, ObjectGuid::LowType itemGuid, std::string& where) const
{
    // MW-DEV chunk W3b phase B (W2.7, PHASEB-PLAN 9; core W2a MWClassWorldHandler::IsItemHeldByModule).  The legacy import asks this for an item its own
    // SQL found in no core place: a pending row (any identity's: the table's key is the item) holds it, and so does a put away row of an identity the
    // cut has not marked (its set is still read from there by the next start's cut).  A cut identity's put away rows are a record, not a place.  One
    // blocking read; no module memory (the switch runs on the player's map thread).  No cut tables: nothing is held
    if (itemGuid == 0 || AreCarriedSetCutTablesReady() == false)
        return false;
    if (QueryResult result = CharacterDatabase.Query("SELECT 'pending' AS `kind`, `identity` FROM `mod_rowow_identity_carried_pending` WHERE `item` = {} UNION ALL SELECT "
        "'stowed' AS `kind`, `s`.`guid` AS `identity` FROM `mod_rowow_identity_stowed_item` `s` WHERE `s`.`item_guid` = {} AND NOT EXISTS (SELECT 1 FROM "
        "`mod_rowow_identity_carried_migration` `m` WHERE `m`.`identity` = `s`.`guid`) LIMIT 1", itemGuid, itemGuid))
    {
        bool const isPending = result->Fetch()[0].Get<std::string>() == "pending";
        uint32 const identityID = result->Fetch()[1].Get<uint32>();
        where = isPending == true ? Acore::StringFormat("a Ragnarok identity's set waiting for its class: identity {}", identityID) :
            Acore::StringFormat("an uncut Ragnarok put-away set: identity {}", identityID);
        LOG_INFO("module.ROWOW", "IsItemHeldByModule: character {}'s item {} is held by mod-rowow ({}): the legacy import leaves it", characterGuid, itemGuid, where);
        return true;
    }
    return false;
}

bool ROWOWMod::ReadAdoptableSet(ObjectGuid::LowType guid, ObjectGuid::LowType identityID, ROWOWAdoptableSet& set) const
{
    // MW-DEV chunk W3b phase B (research 19 3.4 step 2; PHASEB-PLAN 5.3 step 2; W3b-BUILD 9.4's rule).  The adoption's validity read, after its flush (the
    // session update: the world thread, the maps idle).  The places counted are a superset of the core's own ten (CHAR_SEL_MW_IMPORT_ITEM_CHECK, Lane
    // Core C-6) plus the module's tables, so no listed item can meet the core's per-item ERRORs in Prepare.  The pending table is not a place here (its
    // key is the item: only this row names it) and neither is a pre-rewrite EverQuest profile row (it does not hold the item: such an item is adopted, one
    // line names the overlap).  A put away row counts only for an identity with no marker (a cut identity's are a record)
    set = ROWOWAdoptableSet();
    if (AreCarriedSetCutTablesReady() == false)
        return false;
    if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `class_id`, `adopted_at` FROM `mod_rowow_identity_carried_migration` WHERE `identity` = {}", identityID))
    {
        set.HasMarker = true;
        set.MarkerGUID = result->Fetch()[0].Get<uint32>();
        set.ClassID = result->Fetch()[1].Get<uint16>();
        set.AdoptedAt = result->Fetch()[2].Get<uint32>();
    }
    if (set.HasMarker == false || set.AdoptedAt != 0)
        return true;
    if (set.MarkerGUID != guid)
        LOG_ERROR("module.ROWOW", "ReadAdoptableSet: identity {}'s marker names character {}, not {}: its pending items are tested against {} as their owner", identityID,
            set.MarkerGUID, guid, guid);
    ROWOWCarriedCutContext const context = ReadCarriedCutContext();
    if (QueryResult result = CharacterDatabase.Query("SELECT `p`.`item`, `p`.`bag`, `p`.`slot`, IF(`ii`.`guid` IS NULL, 0, 1) AS `has_item`, IFNULL(`ii`.`owner_guid`, 0) AS "
        "`owner`, IFNULL(`ii`.`itemEntry`, 0) AS `entry`, {} AS `other_places`, {} AS `profile_rows` FROM `mod_rowow_identity_carried_pending` `p` LEFT JOIN `item_instance` `ii` "
        "ON `ii`.`guid` = `p`.`item` WHERE `p`.`identity` = {} ORDER BY `p`.`bag`, `p`.`slot`, `p`.`item`", context.GetPlaceCountSql("`p`.`item`", { PENDING_TABLE,
        EVERQUEST_PROFILE_TABLE }), context.GetProfileCountSql("`p`.`item`"), identityID))
    {
        do
        {
            Field* fields = result->Fetch();
            ROWOWAdoptableRow row;
            row.Item = fields[0].Get<uint32>();
            row.Bag = fields[1].Get<uint8>();
            row.Slot = fields[2].Get<uint8>();
            row.Entry = uint32(fields[5].Get<uint64>()); // Read as W3a's cut reads them (IF, IFNULL: BIGINT)
            uint64 const otherPlaces = fields[6].Get<uint64>();
            row.IsInEverQuestProfile = fields[7].Get<uint64>() != 0;
            if (fields[3].Get<uint64>() == 0)
                row.Problem = "has no item_instance row";
            else if (uint32(fields[4].Get<uint64>()) != guid)
                row.Problem = Acore::StringFormat("is another character's (owner {})", fields[4].Get<uint64>());
            else if (otherPlaces != 0)
                row.Problem = Acore::StringFormat("is in {} other place(s)", otherPlaces);
            else if (sObjectMgr->GetItemTemplate(row.Entry) == nullptr)
                row.Problem = Acore::StringFormat("has no item template (entry {})", row.Entry);
            set.Rows.push_back(row);
        } while (result->NextRow());
    }
    return true;
}

bool ROWOWMod::GetPlayerDumpRefusingCharacter(std::vector<ObjectGuid::LowType> const& characterGuids, ObjectGuid::LowType& refusedGuid) const
{
    // MW-DEV chunk W3b phase B (S12): true when the dump is refused.  refusedGuid: the first of these characters with pending rows of an identity not
    // adopted yet (marker adopted_at 0); 0 with true: the read failed.  One blocking read (the command's thread).  No cut tables: none.  MW-DEV chunk W3b
    // phase B fix batch (review N3): fails closed.  An aggregate with no GROUP BY always gives one row, so no row means a database error
    refusedGuid = 0;
    std::vector<uint32> ids;
    for (ObjectGuid::LowType guid : characterGuids)
        if (guid != 0)
            ids.push_back(guid);
    if (ids.empty() == true || AreCarriedSetCutTablesReady() == false)
        return false;
    // MW-DEV O-295 fix 1 (Nathan, TODO T749): an EMPTY Adventurer's Bag (the start bag at a bag place, nothing pending inside it) does not block: the
    // destination gives fresh ones.  Any other pending row still does, and so does a row whose item_instance is gone (fails closed); with no start bag
    // template loaded every row blocks, as before
    QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) AS `n`, MIN(`m`.`guid`) AS `first` FROM `mod_rowow_identity_carried_migration` `m` WHERE `m`.`guid` IN ({}) "
        "AND `m`.`adopted_at` = 0 AND EXISTS (SELECT 1 FROM `mod_rowow_identity_carried_pending` `p` LEFT JOIN `item_instance` `ii` ON `ii`.`guid` = `p`.`item` "
        "WHERE `p`.`identity` = `m`.`identity` AND NOT (COALESCE(`ii`.`itemEntry`, 0) = {} AND {} <> 0 AND `p`.`bag` = 255 "
        "AND NOT EXISTS (SELECT 1 FROM `mod_rowow_identity_carried_pending` `c` WHERE `c`.`identity` = `p`.`identity` AND `c`.`bag` = `p`.`slot`)))",
        JoinIDs(ids), StartBagItemTemplateID, StartBagItemTemplateID);
    if (!result)
        return true;
    Field* fields = result->Fetch();
    if (fields[0].Get<uint64>() == 0)
        return false;
    refusedGuid = fields[1].Get<uint32>();
    return true;
}

void ROWOWMod::AppendCarriedSetItemsPurge(ObjectGuid::LowType identityID, ObjectGuid::LowType characterGUID, bool isCut, CharacterDatabaseTransaction trans) const
{
    // MW-DEV chunk W3b (review M1).  A character delete's purge of an identity's set.  A cut identity's set is its pending rows; adoption leaves an
    // invalid one there for good (an item in another place since: an EverQuest class's first import, a mail), so the purge must not take that item from
    // where it is.  An unmarked identity's set is its put away rows (W3a's uncut branch), which may name an item in a bag too (the cut's Q5 and Q8): the
    // same test.  An item is deleted only when it is the character's and no other place holds it: GetPlaceCountSql over every place table but the
    // set's own (fix batch N5: the put away table's key is item_guid, so no other identity's row can name the item: excepting the whole table excepts
    // only this identity's rows).  The kept ones lose their set row (logged by item guid, for a GM).
    // THE EVERQUEST PROFILE RULE (fix batch S3; one rule for the cut, the delete and the adoption).  A pre-rewrite EverQuest profile row does not hold
    // the item it names (W3a: mod-everquest reads it on this branch only, and the core's import checks each item itself):
    //  - the cut moves such an item like any other (the overlap is logged and counted: .ro carried check pending.eq_profile_overlap);
    //  - a purge never deletes it (GetPlaceCountSql counts the table); its row goes and the kept item is logged as an ERROR (a Game Master may recover
    //    it by its guid);
    //  - MW-DEV chunk W3b phase B: adoption's validity test excepts the profile table as the cut does (ReadAdoptableSet: GetPlaceCountSql(...,
    //    { PENDING_TABLE, EVERQUEST_PROFILE_TABLE })), so such an item IS adopted, with one log line naming the overlap.
    // MW-DEV chunk W3b phase B (O-162, PHASEB-PLAN 15.2): .ro identity reset no longer purges anything (it keeps the bags and items), so the reset's
    // half of this (a pending row kept with a profile-only item) is gone
    ROWOWCarriedCutContext const context = ReadCarriedCutContext();
    char const* const setTable = isCut == true ? PENDING_TABLE : STOWED_TABLE;
    if (context.Has(setTable) == false)
        return;
    char const* const setItemColumn = isCut == true ? "item" : "item_guid";
    char const* const setIdentityColumn = isCut == true ? "identity" : "guid";
    auto placeCountSql = [&context, setTable](std::string const& itemExpression)
    {
        return "(" + context.GetPlaceCountSql(itemExpression, { setTable }) + ")";
    };
    if (QueryResult result = CharacterDatabase.Query("SELECT `s`.`{}`, IF(`i`.`guid` IS NULL, 0, 1) AS `has_item`, IFNULL(`i`.`owner_guid`, 0) AS `owner`, {} AS "
        "`other_places`, {} AS `profile_rows` FROM `{}` `s` LEFT JOIN `item_instance` `i` ON `i`.`guid` = `s`.`{}` WHERE `s`.`{}` = {} ORDER BY `s`.`{}`", setItemColumn,
        placeCountSql(Acore::StringFormat("`s`.`{}`", setItemColumn)), context.GetProfileCountSql(Acore::StringFormat("`s`.`{}`", setItemColumn)), setTable,
        setItemColumn, setIdentityColumn, identityID, setItemColumn))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 const itemID = fields[0].Get<uint32>();
            bool const hasNoItemRow = fields[1].Get<uint64>() == 0;
            uint32 const ownerGUID = uint32(fields[2].Get<uint64>()); // Read as W3a's cut reads them (IF, IFNULL: BIGINT)
            uint64 const placeCount = fields[3].Get<uint64>();
            uint64 const profileRows = fields[4].Get<uint64>();
            if (hasNoItemRow == true)
                LOG_INFO("module.ROWOW", "Carried-set purge of identity {} (character {}): its {} row of item {} names no item: the row goes", identityID, characterGUID,
                    setTable, itemID);
            else if (ownerGUID != characterGUID)
                LOG_INFO("module.ROWOW", "Carried-set purge of identity {} (character {}): item {} is kept (character {}'s): only its {} row goes", identityID,
                    characterGUID, itemID, ownerGUID, setTable);
            else if (placeCount != 0 && placeCount == profileRows)
                LOG_ERROR("module.ROWOW", "Carried-set purge of identity {} (character {}): item {} is kept, but only an EverQuest profile row names it besides, and "
                    "its {} row goes: a Game Master may give it back by its guid", identityID, characterGUID, itemID, setTable);
            else if (placeCount != 0)
                LOG_INFO("module.ROWOW", "Carried-set purge of identity {} (character {}): item {} is kept (in {} other place(s)): only its {} row goes", identityID,
                    characterGUID, itemID, placeCount, setTable);
        } while (result->NextRow());
    }
    trans->Append("DELETE `instance` FROM `item_instance` `instance` JOIN `{}` `setrow` ON `setrow`.`{}` = `instance`.`guid` WHERE `setrow`.`{}` = {} AND "
        "`instance`.`owner_guid` = {} AND {} = 0", setTable, setItemColumn, setIdentityColumn, identityID, characterGUID, placeCountSql("`instance`.`guid`"));
    trans->Append("DELETE FROM `{}` WHERE `{}` = {}", setTable, setIdentityColumn, identityID);
}

bool ROWOWMod::HandleCarriedListCommand(ChatHandler* handler, std::string const& characterText)
{
    // .ro carried list <character name | #guid>: read only, one key=value line per fact (the proof diffs them).  Online or not: an online character's
    // memory may hold changes not saved yet
    if (AreCarriedSetCutTablesReady() == false)
    {
        SendLine(handler, "carried.tables_ready=0");
        return true;
    }
    // Review N5: a name may be all digits, so a guid is written #<guid>
    uint32 guid = 0;
    std::string name;
    bool const isGUIDText = characterText.size() > 1 && characterText[0] == '#' && std::all_of(characterText.begin() + 1, characterText.end(), [](char c)
        { return c >= '0' && c <= '9'; });
    if (isGUIDText == true)
        guid = uint32(std::strtoul(characterText.c_str() + 1, nullptr, 10));
    std::string escaped = characterText;
    CharacterDatabase.EscapeString(escaped);
    if (QueryResult result = isGUIDText == true ? CharacterDatabase.Query("SELECT `guid`, `name` FROM `characters` WHERE `guid` = {}", guid) :
        CharacterDatabase.Query("SELECT `guid`, `name` FROM `characters` WHERE `name` = '{}'", escaped))
    {
        guid = result->Fetch()[0].Get<uint32>();
        name = result->Fetch()[1].Get<std::string>();
    }
    else
    {
        handler->SendSysMessage("Use .ro carried list <character name | #guid> (no such character).");
        return true;
    }
    ROWOWCarriedCutContext context = ReadCarriedCutContext();
    uint32 activeInventory = 0;
    if (context.Has("mw_character") == true)
        if (QueryResult result = CharacterDatabase.Query("SELECT `active_inventory` FROM `mw_character` WHERE `guid` = {}", guid))
            activeInventory = result->Fetch()[0].Get<uint8>();
    SendLine(handler, Acore::StringFormat("character={} name={} in_use={} active_inventory={} markers={}", guid, name, FindIdentityInUse(context, guid),
        activeInventory, HasCarriedSetCutMarkers() == true ? 1 : 0));
    std::vector<std::pair<uint32, uint8>> unmarkedIdentities;
    for (uint32 identityID : ReadCutCharacterIdentityIDs(context, guid))
    {
        bool hasRow = false;
        uint8 carriedSet = 0;
        uint8 inForm = 0;
        if (QueryResult result = CharacterDatabase.Query("SELECT `carried_set`, `in_form` FROM `mod_rowow_identity` WHERE `guid` = {}", identityID))
        {
            hasRow = true;
            carriedSet = result->Fetch()[0].Get<uint8>();
            inForm = result->Fetch()[1].Get<uint8>();
        }
        uint64 const stowedRows = QueryCount(Acore::StringFormat("SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_stowed_item` WHERE `guid` = {}", identityID));
        uint64 const pendingRows = QueryCount(Acore::StringFormat("SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_carried_pending` WHERE `identity` = {}", identityID));
        std::string markerText = "none";
        if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `state_found`, `outcome`, `items_moved`, `items_returned`, `items_left_out`, `migrated_at`, `class_id`, "
            "`adopted_at` FROM `mod_rowow_identity_carried_migration` WHERE `identity` = {}", identityID))
        {
            Field* fields = result->Fetch();
            markerText = Acore::StringFormat("guid:{},state_found:{},outcome:{},moved:{},returned:{},left_out:{},migrated_at:{},class_id:{},adopted_at:{}", fields[0].Get<uint32>(),
                uint32(fields[1].Get<uint8>()), uint32(fields[2].Get<uint8>()), fields[3].Get<uint16>(), fields[4].Get<uint16>(), fields[5].Get<uint16>(), fields[6].Get<uint32>(),
                fields[7].Get<uint16>(), fields[8].Get<uint32>());
        }
        SendLine(handler, Acore::StringFormat("identity={} row={} carried_set={} in_form={} stowed_rows={} pending_rows={} marker={}", identityID, hasRow == true ? 1 : 0,
            uint32(carriedSet), uint32(inForm), stowedRows, pendingRows, markerText));
        // MW-DEV chunk W3b phase B (W3b-PLAN section 6): the linked class, its class inventory's rows (world 1, the class's record keys) and how many
        // Adventurer's Bags sit at its bag places
        if (context.Has("mod_rowow_class_identity") == true && context.Has("mw_character_class") == true && context.Has("mw_character_inventory") == true)
        {
            if (QueryResult result = CharacterDatabase.Query("SELECT `link`.`class_id`, (SELECT COUNT(*) FROM `mw_character_inventory` `ci` WHERE `ci`.`guid` = `link`.`guid` AND "
                "`ci`.`world` = {0} AND `ci`.`class_key` IN (SELECT `cc`.`class_key` FROM `mw_character_class` `cc` WHERE `cc`.`guid` = `link`.`guid` AND `cc`.`world` = {0} AND "
                "`cc`.`class_id` = `link`.`class_id`)) AS `class_rows`, (SELECT COUNT(*) FROM `mw_character_inventory` `ci` JOIN `item_instance` `ii` ON `ii`.`guid` = `ci`.`item` "
                "WHERE `ci`.`guid` = `link`.`guid` AND `ci`.`world` = {0} AND `ci`.`bag` = 0 AND `ci`.`slot` BETWEEN 19 AND 22 AND `ii`.`itemEntry` = {1} AND `ci`.`class_key` IN "
                "(SELECT `cc`.`class_key` FROM `mw_character_class` `cc` WHERE `cc`.`guid` = `link`.`guid` AND `cc`.`world` = {0} AND `cc`.`class_id` = `link`.`class_id`)) AS "
                "`start_bags` FROM `mod_rowow_class_identity` `link` WHERE `link`.`guid` = {2} AND `link`.`identity` = {3}", uint32(MW_WORLD_MIDGARD), StartBagItemTemplateID,
                guid, identityID))
                SendLine(handler, Acore::StringFormat("identity={} class={} class_rows={} adventurers_bags_at_bag_places={}", identityID,
                    result->Fetch()[0].Get<uint16>(), result->Fetch()[1].Get<uint64>(), result->Fetch()[2].Get<uint64>()));
            else
                SendLine(handler, Acore::StringFormat("identity={} class=none", identityID));
        }
        if (markerText == "none" && hasRow == true)
            unmarkedIdentities.push_back({ identityID, carriedSet });
    }
    // MW-DEV chunk W3b phase B (W3b-PLAN section 6, PHASEB-PLAN B22): an online character's adoption state, read from its memory (a console or chat
    // command: the world thread, the maps idle, as GM .mwclass info reads it)
    if (Player* online = ObjectAccessor::FindPlayerByLowGUID(guid))
    {
        if (ROWOWClassLinks const* links = online->CustomData.Get<ROWOWClassLinks>("ROWOWClassLinks"))
        {
            auto joinClassIDs = [](std::set<uint16> const& classIDs)
            {
                std::string text;
                for (uint16 classID : classIDs)
                    text += Acore::StringFormat("{}{}", text.empty() == true ? "" : ",", classID);
                return text.empty() == true ? std::string("none") : text;
            };
            std::string backOffText;
            uint32 const nowMS = getMSTime();
            for (auto const& retryPair : links->AdoptionRetryAtMS)
                backOffText += Acore::StringFormat("{}{}:{}ms", backOffText.empty() == true ? "" : ",", retryPair.first, int32(retryPair.second - nowMS) > 0 ?
                    retryPair.second - nowMS : 0);
            ROWOWIdentity const* identity = online->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
            SendLine(handler, Acore::StringFormat("online=1 adoption_pending={} adoption_back_off={} adoption_stopped={} adopted={} refill_pending={} start_store_pending={} "
                "start_store_items={}", joinClassIDs(links->AdoptionClassIDs), backOffText.empty() == true ? std::string("none") : backOffText,
                joinClassIDs(links->AdoptionStoppedClassIDs), joinClassIDs(links->AdoptedClassIDs), links->IsRefillPending == true ? 1 : 0,
                identity != nullptr && identity->IsStartStorePending == true ? 1 : 0, identity != nullptr ? identity->StartStoreItems.size() : 0));
        }
    }
    else
        SendLine(handler, "online=0");
    // What the cut would do now, with the character's identities planned together (all or none, review S2)
    for (std::vector<ROWOWCarriedCutPlan> const& group : PlanCarriedSetCuts(context, unmarkedIdentities))
    {
        for (ROWOWCarriedCutPlan const& plan : group)
        {
            if (plan.IsSkipped == true)
            {
                SendLine(handler, Acore::StringFormat("identity={} would=skip reason={}", plan.IdentityID, plan.SkipReason));
                continue;
            }
            SendLine(handler, Acore::StringFormat("identity={} would=cut outcome={} moved={} returned={} left_out={}", plan.IdentityID, uint32(plan.Outcome),
                plan.MovedRows.size(), plan.ReturnedRows.size(), plan.LeftOutRows.size()));
            for (ROWOWCarriedCutRow const& row : plan.LeftOutRows)
                SendLine(handler, Acore::StringFormat("identity={} left_out={} at={} entry={} why={}", plan.IdentityID, row.Item, GetRowPlaceText(row.FromBag, row.FromSlot),
                    row.Entry, row.Problem));
        }
    }
    return true;
}

bool ROWOWMod::HandleCarriedCheckCommand(ChatHandler* handler)
{
    // .ro carried check: research 19 3.4's counts (Q1 to Q5, as written there), the skip list's (Q6 to Q13), and the cut's invariants.  Read only.  Every
    // query is a whole-table read on the world thread (a console command runs there): for a copy or a quiet realm (review S7).  Each query and each
    // character planned counts as a world loop for the freeze detector, as the cut does
    if (AreCarriedSetCutTablesReady() == false)
    {
        SendLine(handler, "carried.tables_ready=0");
        return true;
    }
    ROWOWCarriedCutContext context = ReadCarriedCutContext();
    uint32 const startMSTime = getMSTime();
    SendLine(handler, Acore::StringFormat("carried.tables_ready=1 markers={}", HasCarriedSetCutMarkers() == true ? 1 : 0));
    SendLine(handler, "carried.note=whole-table reads on the world thread: run on a copy or a quiet realm");
    if (QueryResult result = CharacterDatabase.Query("SELECT `carried_set`, `in_form`, COUNT(*) AS `n` FROM `mod_rowow_identity` GROUP BY `carried_set`, `in_form` ORDER BY "
        "`carried_set`, `in_form`"))
    {
        do
            SendLine(handler, Acore::StringFormat("q1.carried_set_{}.in_form_{}={}", uint32(result->Fetch()[0].Get<uint8>()), uint32(result->Fetch()[1].Get<uint8>()),
                result->Fetch()[2].Get<uint64>()));
        while (result->NextRow());
    }
    if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(DISTINCT `guid`) AS `identities`, COUNT(*) AS `n` FROM `mod_rowow_identity_stowed_item`"))
        SendLine(handler, Acore::StringFormat("q2.identities={} q2.rows={}", result->Fetch()[0].Get<uint64>(), result->Fetch()[1].Get<uint64>()));
    auto sendCount = [handler](char const* key, std::string const& sql)
    {
        SendLine(handler, Acore::StringFormat("{}={}", key, QueryCount(sql)));
        ++World::m_worldLoopCounter;
    };
    sendCount("q3.non_ragnarok_in_put_away_sets", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_stowed_item` `s` JOIN `mod_rowow_identity` `i` ON `i`.`guid` = `s`.`guid` JOIN "
        "`item_instance` `ii` ON `ii`.`guid` = `s`.`item_guid` WHERE `i`.`carried_set` = 1 AND `ii`.`itemEntry` NOT BETWEEN 200000 AND 239999");
    sendCount("q4.ragnarok_items_in_mail", "SELECT COUNT(*) AS `n` FROM `mail_items` `mi` JOIN `item_instance` `ii` ON `ii`.`guid` = `mi`.`item_guid` WHERE `ii`.`itemEntry` BETWEEN "
        "200000 AND 239999");
    sendCount("q5.put_away_and_bag_row", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_stowed_item` `s` JOIN `character_inventory` `ci` ON `ci`.`item` = `s`.`item_guid`");
    sendCount("q5.unmarked_put_away_and_bag_row", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_stowed_item` `s` JOIN `character_inventory` `ci` ON `ci`.`item` = `s`.`item_guid` "
        "WHERE NOT EXISTS (SELECT 1 FROM `mod_rowow_identity_carried_migration` `m` WHERE `m`.`identity` = `s`.`guid`)");
    sendCount("q6.put_away_no_item", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_stowed_item` `s` LEFT JOIN `item_instance` `ii` ON `ii`.`guid` = `s`.`item_guid` WHERE "
        "`ii`.`guid` IS NULL");
    if (context.Has("mod_rowow_identity_slot") == true)
        sendCount("q7.put_away_other_owner", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_stowed_item` `s` JOIN `item_instance` `ii` ON `ii`.`guid` = `s`.`item_guid` LEFT JOIN "
            "`mod_rowow_identity_slot` `sl` ON `sl`.`identity` = `s`.`guid` WHERE `ii`.`owner_guid` <> IF(`s`.`guid` < 2147483648, `s`.`guid`, `sl`.`guid`)");
    // (Q8 of the identities the cut would still read: a cut identity's record rows name items that are in the pending table now)
    sendCount("q8.unmarked_put_away_elsewhere", Acore::StringFormat("SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_stowed_item` `s` WHERE {} <> 0 AND NOT EXISTS (SELECT 1 "
        "FROM `mod_rowow_identity_carried_migration` `m` WHERE `m`.`identity` = `s`.`guid`)", context.GetPlaceCountSql("`s`.`item_guid`", { "character_inventory", STOWED_TABLE,
        EVERQUEST_PROFILE_TABLE })));
    if (context.Has(EVERQUEST_PROFILE_TABLE) == true)
        sendCount("eq_profile_overlap.unmarked_put_away", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_stowed_item` `s` JOIN `mod_everquest_character_class_inventory` `e` ON "
            "`e`.`item` = `s`.`item_guid` WHERE NOT EXISTS (SELECT 1 FROM `mod_rowow_identity_carried_migration` `m` WHERE `m`.`identity` = `s`.`guid`)");
    sendCount("q9.state0_with_put_away_rows", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity` `i` WHERE `i`.`carried_set` = 0 AND EXISTS (SELECT 1 FROM "
        "`mod_rowow_identity_stowed_item` `s` WHERE `s`.`guid` = `i`.`guid`)");
    if (context.Has("mod_rowow_identity_slot") == true)
        sendCount("q10.characters_two_state2", "SELECT COUNT(*) AS `n` FROM (SELECT `g`, COUNT(*) AS `c` FROM (SELECT IF(`i`.`guid` < 2147483648, `i`.`guid`, `sl`.`guid`) AS `g` "
            "FROM `mod_rowow_identity` `i` LEFT JOIN `mod_rowow_identity_slot` `sl` ON `sl`.`identity` = `i`.`guid` WHERE `i`.`carried_set` = 2) `t` GROUP BY `g` HAVING "
            "COUNT(*) > 1) `u`");
    if (context.Has("mod_rowow_identity_slot") == true)
        sendCount("q11.orphan_identities", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity` `i` LEFT JOIN `characters` `c` ON `c`.`guid` = `i`.`guid` LEFT JOIN "
            "`mod_rowow_identity_slot` `sl` ON `sl`.`identity` = `i`.`guid` WHERE `c`.`guid` IS NULL AND `sl`.`guid` IS NULL");
    sendCount("q12.state2_bag_place_missing", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_stowed_item` `s` JOIN `mod_rowow_identity` `i` ON `i`.`guid` = `s`.`guid` WHERE "
        "`i`.`carried_set` = 2 AND `s`.`bag` BETWEEN 19 AND 22 AND NOT EXISTS (SELECT 1 FROM `mod_rowow_identity_stowed_item` `b` WHERE `b`.`guid` = `s`.`guid` AND `b`.`bag` = "
        "255 AND `b`.`slot` = `s`.`bag`)");
    if (context.Has("mod_rowow_identity_equipment") == true)
        sendCount("q13.legacy_worn_rows", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_equipment`");

    // A: every item in at most one place (a cut identity's record rows are not places)
    std::string placesSql;
    for (ROWOWItemPlaceTable const& table : ItemPlaceTables)
    {
        if (context.Has(table.Name) == false)
            continue;
        std::string const part = strcmp(table.Name, STOWED_TABLE) == 0 ? Acore::StringFormat("SELECT `s`.`item_guid` AS `item`, '{}' AS `src` FROM `{}` `s` WHERE NOT EXISTS "
            "(SELECT 1 FROM `mod_rowow_identity_carried_migration` `m` WHERE `m`.`identity` = `s`.`guid`)", table.Name, table.Name) :
            Acore::StringFormat("SELECT `{}` AS `item`, '{}' AS `src` FROM `{}`", table.ItemColumn, table.Name, table.Name);
        placesSql += (placesSql.empty() == true ? "" : " UNION ALL ") + part;
    }
    uint64 twoPlaceCount = 0;
    if (QueryResult result = CharacterDatabase.Query(Acore::StringFormat("SELECT `item`, COUNT(*) AS `n`, GROUP_CONCAT(`src` ORDER BY `src`) AS `srcs` FROM ({}) `x` GROUP BY `item` "
        "HAVING COUNT(*) > 1 ORDER BY `item`", placesSql)))
    {
        do
        {
            if (twoPlaceCount < 20)
                SendLine(handler, Acore::StringFormat("a.item={} places={}", result->Fetch()[0].Get<uint32>(), result->Fetch()[2].Get<std::string>()));
            twoPlaceCount++;
        } while (result->NextRow());
    }
    SendLine(handler, Acore::StringFormat("a.items_in_two_places={}", twoPlaceCount));
    ++World::m_worldLoopCounter;

    // The pending table and the markers
    if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) AS `n`, COUNT(DISTINCT `identity`) AS `identities` FROM `mod_rowow_identity_carried_pending`"))
        SendLine(handler, Acore::StringFormat("pending.rows={} pending.identities={}", result->Fetch()[0].Get<uint64>(), result->Fetch()[1].Get<uint64>()));
    sendCount("pending.no_item", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_carried_pending` `p` LEFT JOIN `item_instance` `ii` ON `ii`.`guid` = `p`.`item` WHERE `ii`.`guid` "
        "IS NULL");
    sendCount("pending.other_owner", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_carried_pending` `p` JOIN `item_instance` `ii` ON `ii`.`guid` = `p`.`item` JOIN "
        "`mod_rowow_identity_carried_migration` `m` ON `m`.`identity` = `p`.`identity` WHERE `ii`.`owner_guid` <> `m`.`guid`");
    sendCount("pending.no_marker", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_carried_pending` `p` LEFT JOIN `mod_rowow_identity_carried_migration` `m` ON `m`.`identity` = "
        "`p`.`identity` WHERE `m`.`identity` IS NULL");
    // Review M2: a pending item that a pre-rewrite EverQuest profile row names too (the core's import does not check the pending table: W3b adds it)
    if (context.Has(EVERQUEST_PROFILE_TABLE) == true)
        sendCount("pending.eq_profile_overlap", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_carried_pending` `p` JOIN `mod_everquest_character_class_inventory` `e` ON "
            "`e`.`item` = `p`.`item`");
    // Review S4: a pending row inside a bag place whose bag is not pending (0 since the fix: such rows are left out)
    sendCount("pending.bag_place_without_bag", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_carried_pending` `p` WHERE `p`.`bag` BETWEEN 19 AND 22 AND NOT EXISTS "
        "(SELECT 1 FROM `mod_rowow_identity_carried_pending` `b` WHERE `b`.`identity` = `p`.`identity` AND `b`.`bag` = 255 AND `b`.`slot` = `p`.`bag`)");
    // Review S8: characters with no marker holding an item a cut identity's record row names (their swap is refused until W3b)
    sendCount("record_named_items.unmarked_characters", "SELECT COUNT(DISTINCT `ci`.`guid`) AS `n` FROM `character_inventory` `ci` JOIN `mod_rowow_identity_stowed_item` `s` "
        "ON `s`.`item_guid` = `ci`.`item` JOIN `mod_rowow_identity_carried_migration` `m` ON `m`.`identity` = `s`.`guid` WHERE NOT EXISTS (SELECT 1 FROM "
        "`mod_rowow_identity_carried_migration` `m2` WHERE `m2`.`guid` = `ci`.`guid`)");
    sendCount("marked.total", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity_carried_migration`");
    if (QueryResult result = CharacterDatabase.Query("SELECT `state_found`, `outcome`, COUNT(*) AS `n` FROM `mod_rowow_identity_carried_migration` GROUP BY `state_found`, `outcome` "
        "ORDER BY `state_found`, `outcome`"))
    {
        do
            SendLine(handler, Acore::StringFormat("marked.state_{}.outcome_{}={}", uint32(result->Fetch()[0].Get<uint8>()), uint32(result->Fetch()[1].Get<uint8>()),
                result->Fetch()[2].Get<uint64>()));
        while (result->NextRow());
    }
    if (context.Has("mw_character") == true)
        sendCount("state2.active_inventory_nonzero", "SELECT COUNT(*) AS `n` FROM `mod_rowow_identity` `i` JOIN `mw_character` `mc` ON `mc`.`guid` = `i`.`guid` WHERE "
            "`i`.`carried_set` = 2 AND `mc`.`active_inventory` <> 0 AND NOT EXISTS (SELECT 1 FROM `mod_rowow_identity_carried_migration` `m` WHERE `m`.`identity` = `i`.`guid`)");

    // Every identity with no marker: what the cut would do now (the cut's own planner, a character whole or not at all)
    uint32 wouldCut = 0;
    uint32 wouldSkip = 0;
    std::map<uint8, uint32> wouldOutcomes;
    for (std::vector<ROWOWCarriedCutPlan> const& group : PlanCarriedSetCuts(context, ReadUnmarkedIdentities()))
    {
        for (ROWOWCarriedCutPlan const& plan : group)
        {
            if (plan.IsSkipped == true)
            {
                SendLine(handler, Acore::StringFormat("unmarked.skip={} character={} carried_set={} reason={}", plan.IdentityID, plan.CharacterGUID, uint32(plan.StateFound),
                    plan.SkipReason));
                wouldSkip++;
                continue;
            }
            wouldCut++;
            wouldOutcomes[plan.Outcome]++;
        }
    }
    SendLine(handler, Acore::StringFormat("unmarked.would_cut={} (outcome_1={} outcome_2={} outcome_3={}) unmarked.would_skip={}", wouldCut, wouldOutcomes[1], wouldOutcomes[2],
        wouldOutcomes[3], wouldSkip));
    SendLine(handler, Acore::StringFormat("carried.check_ms={}", getMSTimeDiff(startMSTime, getMSTime())));
    return true;
}

// MW-DEV4 O-295 (2) (TODO T749; O295-FEASIBILITY.md section 6 a): .ro pendingmail <character name>, an administrator's or the console's.  An OFFLINE
// character's waiting carried-set items (the pending rows of each identity whose marker is not adopted, adopted_at 0: the ones the .pdump guard,
// GetPlayerDumpRefusingCharacter, counts) go into mails to the character, which a player dump keeps (PlayerDump.cpp: mail, mail_items).  Only the rows
// ReadAdoptableSet accepts (an empty Problem) are mailed; a left-out row stays, and its identity's marker is stamped adopted (adopted_at now, class_id
// 0, as section 6 a says) so the guard no longer refuses it (RunAdoption reads a stamped marker as adopted).  The mail is the core's dormant class mail
// (PlayerClassSwitch.cpp AppendClassEquipmentMail): sent by the character to itself, the game master stationery, MAIL_CHECK_MASK_COPIED, ten years,
// at most MAX_MAIL_ITEMS items each.  ONE waited transaction; each mail_items row is taken FROM its pending row (INSERT ... SELECT) and that row deleted
// beside it, so an item is never mailed twice.  Offline only: nothing is put into memory (an online character's mail would have to be)
bool ROWOWMod::HandlePendingMailCommand(ChatHandler* handler, std::string const& characterText)
{
    if (IsEnabled == false)
    {
        handler->SendSysMessage("Refused: the Ragnarok Online module is off.");
        return true;
    }
    if (AreCarriedSetCutTablesReady() == false)
    {
        handler->SendSysMessage("Refused: the carried-set cut's tables are missing, so there are no waiting items to read.");
        return true;
    }
    std::string name = characterText;
    uint32 guid = 0;
    bool isOnline = false;
    if (normalizePlayerName(name) == true)
    {
        std::string escaped = name;
        CharacterDatabase.EscapeString(escaped);
        if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `online` FROM `characters` WHERE `name` = '{}'", escaped))
        {
            guid = result->Fetch()[0].Get<uint32>();
            isOnline = result->Fetch()[1].Get<uint8>() != 0;
        }
    }
    if (guid == 0)
    {
        handler->SendSysMessage(Acore::StringFormat("Refused: there is no character named '{}'. Use .ro pendingmail <character name>.", characterText));
        return true;
    }
    if (isOnline == true || ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(guid)) != nullptr)
    {
        handler->SendSysMessage(Acore::StringFormat("Refused: {} is online. Its mail would have to be put into memory too; log it out and try again.", name));
        return true;
    }
    // A character just logged out may still have its save queued: written first, so the reads below are current (ReadAdoptableSet's "after the flush")
    FlushCharacterWrites(guid);
    std::vector<uint32> identityIDs;
    if (QueryResult result = CharacterDatabase.Query("SELECT `m`.`identity` FROM `mod_rowow_identity_carried_migration` `m` WHERE `m`.`guid` = {} AND `m`.`adopted_at` = 0 "
        "AND EXISTS (SELECT 1 FROM `mod_rowow_identity_carried_pending` `p` WHERE `p`.`identity` = `m`.`identity`) ORDER BY `m`.`identity`", guid))
    {
        do
            identityIDs.push_back(result->Fetch()[0].Get<uint32>());
        while (result->NextRow());
    }
    std::vector<std::pair<uint32, uint32>> mailedItems; // (identity, item)
    std::vector<std::string> leftOutLines; // O295MAIL-REVIEW S1: shown to the GM
    std::vector<uint32> stampedIdentityIDs;
    for (uint32 identityID : identityIDs)
    {
        ROWOWAdoptableSet set;
        if (ReadAdoptableSet(guid, identityID, set) == false || set.HasMarker == false || set.AdoptedAt != 0)
            continue;
        bool hasLeftOut = false;
        for (ROWOWAdoptableRow const& row : set.Rows)
        {
            if (row.Problem.empty() == true)
                mailedItems.emplace_back(identityID, row.Item);
            else
            {
                hasLeftOut = true;
                // O295MAIL-REVIEW S1: the GM sees each left-out row too (the stamp lets .pdump pass; an owned left-out item travels with no place)
                leftOutLines.push_back(Acore::StringFormat("Left out: identity {}'s item {} (bag {}, slot {}): it {}", identityID, row.Item, uint32(row.Bag),
                    uint32(row.Slot), row.Problem));
                LOG_INFO("module.ROWOW", ".ro pendingmail: {} ({}): identity {}'s pending item {} (bag {}, slot {}) is left out: it {}", name, guid, identityID, row.Item,
                    uint32(row.Bag), uint32(row.Slot), row.Problem);
            }
        }
        if (hasLeftOut == true)
            stampedIdentityIDs.push_back(identityID);
    }
    if (mailedItems.empty() == true && stampedIdentityIDs.empty() == true)
    {
        handler->SendSysMessage(Acore::StringFormat("Nothing to do: {} has no waiting Ragnarok Online items.", name));
        return true;
    }
    uint32 const itemCount = uint32(mailedItems.size());
    uint32 const mailCount = (itemCount + MAX_MAIL_ITEMS - 1) / MAX_MAIL_ITEMS;
    uint32 const deliverTime = uint32(GameTime::GetGameTime().count());
    uint32 const expireTime = deliverTime + 3650 * DAY; // The dormant mail's ten years (PlayerClassSwitch.cpp: the mail system has no "never")
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    std::vector<uint32> mailIDs;
    for (uint32 m = 0; m < mailCount; m++)
    {
        mailIDs.push_back(sObjectMgr->GenerateMailID());
        uint8 index = 0;
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MAIL);
        stmt->SetData(index, mailIDs.back());
        stmt->SetData(++index, uint8(MAIL_NORMAL));
        stmt->SetData(++index, int8(MAIL_STATIONERY_GM));
        stmt->SetData(++index, uint16(0));
        stmt->SetData(++index, guid);
        stmt->SetData(++index, guid);
        stmt->SetData(++index, std::string(mailCount > 1 ? Acore::StringFormat("Your waiting Ragnarok items ({} of {})", m + 1, mailCount) :
            "Your waiting Ragnarok items"));
        stmt->SetData(++index, std::string("These Ragnarok Online items were waiting for your first Ragnarok class. A Game Master has sent them to you."));
        stmt->SetData(++index, true);
        stmt->SetData(++index, expireTime);
        stmt->SetData(++index, deliverTime);
        stmt->SetData(++index, uint32(0));
        stmt->SetData(++index, uint32(0));
        stmt->SetData(++index, uint8(MAIL_CHECK_MASK_COPIED));
        trans->Append(stmt);
    }
    for (uint32 i = 0; i < itemCount; i++)
    {
        uint32 const identityID = mailedItems[i].first;
        uint32 const itemID = mailedItems[i].second;
        trans->Append("INSERT INTO `mail_items` (`mail_id`, `item_guid`, `receiver`) SELECT {}, `item`, {} FROM `mod_rowow_identity_carried_pending` WHERE `identity` = {} "
            "AND `item` = {}", mailIDs[i / MAX_MAIL_ITEMS], guid, identityID, itemID);
        // (O295MAIL-REVIEW N1: no owner fix-up; ReadAdoptableSet accepts only the character's own items, and a fix-up could take another's)
        trans->Append("DELETE FROM `mod_rowow_identity_carried_pending` WHERE `identity` = {} AND `item` = {}", identityID, itemID);
    }
    for (uint32 identityID : stampedIdentityIDs)
        trans->Append("UPDATE `mod_rowow_identity_carried_migration` SET `adopted_at` = UNIX_TIMESTAMP(), `class_id` = 0 WHERE `identity` = {} AND `adopted_at` = 0",
            identityID);
    if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
    {
        handler->SendSysMessage(Acore::StringFormat("Failed: the transaction for {} did not commit; nothing was changed.", name));
        LOG_ERROR("module.ROWOW", ".ro pendingmail: {} ({}): the transaction did not commit ({} items in {} mails, {} identities to stamp): nothing changed", name, guid,
            itemCount, mailCount, uint32(stampedIdentityIDs.size()));
        return true;
    }
    handler->SendSysMessage(Acore::StringFormat("{}: {} items in {} mails, {} identities stamped, {} rows left out.", name, itemCount, mailCount,
        uint32(stampedIdentityIDs.size()), uint32(leftOutLines.size())));
    for (std::string const& line : leftOutLines)
        handler->SendSysMessage(line);
    LOG_INFO("module.ROWOW", ".ro pendingmail: {} ({}): {} waiting items mailed in {} mails (first mail id {}), {} identities with left-out rows stamped adopted", name,
        guid, itemCount, mailCount, mailIDs.empty() == true ? 0 : mailIDs.front(), uint32(stampedIdentityIDs.size()));
    return true;
}

// MW-DEV chunk W3b phase B (S12; Integrator I-2; Lane Core's MUST: P-S12b): .pdump write and .pdump copy refused for a character whose Ragnarok set waits
// for adoption.  The core asks this after it parsed the command and before it runs it, for chat, the console and SOAP alike.  The console and SOAP
// have no session: the session is never read.  MW-DEV chunk W3b phase B fix batch (review S1): every invoker is checked, whatever its security (the
// command's level comes from the command table, which a realm may lower).  The command matches as the core matches it (each word a prefix of a
// command's name, case ignored: "pd wr" is .pdump write).  The target is read from the arguments as PlayerIdentifier reads them (a name, a guid, or a
// player link); every argument is tried (write's file name, copy's account and new name included), so a word that names another character with an
// unadopted set refuses too: it fails closed.  Fix batch (review M1): a guid is parsed as the core parses it (StringTo base 0: decimal, 0x hex, 0b
// binary), and the same word is tried as a name too.  Fix batch (review N3): a failed read refuses.  Nothing else is changed
class ROWOW_PlayerDumpCommandScript : public AllCommandScript
{
public:
    ROWOW_PlayerDumpCommandScript() : AllCommandScript("ROWOW_PlayerDumpCommandScript", { ALLCOMMANDHOOK_ON_TRY_EXECUTE_COMMAND }) {}

    bool OnTryExecuteCommand(ChatHandler& handler, std::string_view cmdStr) override
    {
        if (ROWOW->IsEnabled == false)
            return true;
        std::vector<std::string> words;
        std::string word;
        for (char c : cmdStr)
        {
            if (c == ' ')
            {
                if (word.empty() == false)
                    words.push_back(word);
                word.clear();
            }
            else
                word += c;
        }
        if (word.empty() == false)
            words.push_back(word);
        if (words.size() < 3)
            return true;
        if (words[0].empty() == false && words[0][0] == '.')
            words[0].erase(0, 1);
        auto isPrefixOf = [](std::string const& text, char const* name)
        {
            if (text.empty() == true || text.size() > strlen(name))
                return false;
            for (size_t i = 0; i < text.size(); i++)
                if (std::tolower(static_cast<unsigned char>(text[i])) != name[i])
                    return false;
            return true;
        };
        if (isPrefixOf(words[0], "pdump") == false || (isPrefixOf(words[1], "write") == false && isPrefixOf(words[1], "copy") == false))
            return true;
        std::vector<ObjectGuid::LowType> guids;
        std::vector<std::string> names;
        for (size_t index = 2; index < words.size(); index++)
        {
            std::string argument = words[index];
            // A player link: |Hplayer:Name|h[Name]|h
            if (size_t linkIndex = argument.find("Hplayer:"); linkIndex != std::string::npos)
            {
                argument = argument.substr(linkIndex + 8);
                if (size_t barIndex = argument.find('|'); barIndex != std::string::npos)
                    argument = argument.substr(0, barIndex);
            }
            // As ChatCommandArgs.h reads a numeric PlayerIdentifier (StringTo<T>(token, 0)); then as a name as well
            if (Optional<ObjectGuid::LowType> value = Acore::StringTo<ObjectGuid::LowType>(argument, 0))
            {
                guids.push_back(*value);
                names.push_back(argument);
            }
            if (normalizePlayerName(argument) == false)
                continue;
            if (ObjectGuid guid = sCharacterCache->GetCharacterGuidByName(argument))
            {
                guids.push_back(guid.GetCounter());
                names.push_back(argument);
            }
        }
        ObjectGuid::LowType refusedGuid = 0;
        if (ROWOW->GetPlayerDumpRefusingCharacter(guids, refusedGuid) == false)
            return true;
        if (refusedGuid == 0)
        {
            handler.SendSysMessage("Refused: the Ragnarok Online adoption state could not be read (a database error), so the player dump is not run. Try again.");
            LOG_ERROR("module.ROWOW", "A player dump was refused: the Ragnarok Online adoption state could not be read ({}: {})", handler.IsConsole() == true ?
                "the console or SOAP" : "in game", std::string(cmdStr));
            return false;
        }
        std::string refusedName = std::to_string(refusedGuid);
        for (size_t index = 0; index < guids.size(); index++)
            if (guids[index] == refusedGuid)
                refusedName = names[index];
        // MW-DEV chunk RO-H1b (W3b-PHASEB-PROOF-W2b F-8): true also for an identity linked to no class (it adopts only after a link) or not made yet
        handler.SendSysMessage(Acore::StringFormat("Refused: {}'s Ragnarok Online bags are not adopted yet (a player dump would leave them out). They are adopted "
            "while the character is logged in, once its identity is made and linked to a Ragnarok class; then dump it.", refusedName));
        LOG_INFO("module.ROWOW", "A player dump of character {} ({}) was refused: its Ragnarok Online bags are not adopted yet ({}: {})", refusedName, refusedGuid,
            handler.IsConsole() == true ? "the console or SOAP" : "in game", std::string(cmdStr));
        return false;
    }
};

void AddROWOWCarriedSetCutScripts()
{
    new ROWOW_PlayerDumpCommandScript();
}
