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

// MW-DEV4 chunk 18.16 (RO-QUEUE row 15; Integrator ruling 2026-12-15, Lane Two's SCOPE-D4 "18.16 Midgard look v1"): the Midgard look snapshot.  The
// look of a character's Ragnarok body as last seen in a MIDGARD session (the RO form on, on an RO map; MW-DEV4 T1316: until the first one, the
// one its creation or a character service described, AppendOfflineLookSnapshot), kept in mod_rowow_look_snapshot and sent in
// the framed character list as looks[guidLow][MW_WORLD_MIDGARD] (never another world's entry), so Lane Two's character select (18.15f-3) can draw it.
//
// The bytes (v1, 62, little endian):
//   u8 version 1, u8 sex (ROWOWGetOwnGender: the world 1 identity's), u16 jobID (GetIdentityLookJob), u32 bodyDisplayID (the in-game illusion's
//   display: GetIdentityLookIllusionSpellID(player, false), its weapon and shield as GetIllusionDisplayIDForPlayer draws them; mount look off),
//   u8 hairStyle, u8 hairColor (the identity's, mod_rowow_head's keys), u16 clothColor (0: RO identities have no cloth palette yet),
//   u8 slotCount 6, u8 slotStride 8, then per slot in the order 0, 1, 2, 14, 15, 16 (66g-1's Midgard look slots):
//   u8 lookSlot, u8 source (0 worn, 1 applied look, 2 hidden), u16 viewKey (GetMidgardLookViewKey), u32 itemEntry (0 when empty or hidden).
//   MW-DEV4 66g-2 (66g2-PLAN 2.5): source 1 is now written (world 1's applied look, the format unchanged: v1 reserved it), and 2 means a hidden slot on
//   the core (HiddenLookMask is retired).
//
// Threads: built and written on the thread that owns the player (its save, its teleport, the form's end); the last bytes written are the player's own
// CustomData entry.  The character list's read runs on the world thread (OnPlayerCharEnumLooks)

#include "Chat.h"
#include "DatabaseEnv.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "MWWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QueryResult.h"
#include "Timer.h"

#include "ROWOW.h"

namespace
{
    constexpr uint8 ROWOWLookSnapshotVersion = 1;
    constexpr std::size_t ROWOWLookSnapshotHeaderBytes = 14;
    constexpr uint8 ROWOWLookSnapshotSlotCount = 6;
    constexpr uint8 ROWOWLookSnapshotSlotStride = 8;
    constexpr std::size_t ROWOWLookSnapshotBytes = ROWOWLookSnapshotHeaderBytes + std::size_t(ROWOWLookSnapshotSlotCount) * ROWOWLookSnapshotSlotStride;
    static_assert(ROWOWLookSnapshotBytes == 62, "18.16 v1: the Midgard look snapshot is 62 bytes");

    // 66g-1's Midgard look slots (E8, R8b's slot table): upper, middle and lower headgear, garment, weapon, shield
    constexpr uint8 ROWOWLookSnapshotSlots[ROWOWLookSnapshotSlotCount] =
    {
        EQUIPMENT_SLOT_HEAD, EQUIPMENT_SLOT_NECK, EQUIPMENT_SLOT_SHOULDERS, EQUIPMENT_SLOT_BACK, EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND,
    };

    constexpr uint8 ROWOWLookSourceWorn = 0;
    constexpr uint8 ROWOWLookSourceApplied = 1;  // MW-DEV4 66g-2: world 1's applied look
    constexpr uint8 ROWOWLookSourceHidden = 2;

    // The last bytes written for the character this session, so an unchanged look is not written again (lost at logout: the next session's first
    // write goes through once)
    struct ROWOWLookSnapshotState : public DataMap::Base
    {
        std::vector<uint8> LastWrittenBytes;
    };

    void PutU16(std::vector<uint8>& bytes, uint16 value)
    {
        bytes.push_back(uint8(value & 0xFF));
        bytes.push_back(uint8(value >> 8));
    }

    void PutU32(std::vector<uint8>& bytes, uint32 value)
    {
        for (uint8 i = 0; i < 4; ++i)
            bytes.push_back(uint8((value >> (8 * i)) & 0xFF));
    }

    uint16 GetU16(std::vector<uint8> const& bytes, std::size_t offset)
    {
        return uint16(bytes[offset] | (uint16(bytes[offset + 1]) << 8));
    }

    uint32 GetU32(std::vector<uint8> const& bytes, std::size_t offset)
    {
        return uint32(bytes[offset]) | (uint32(bytes[offset + 1]) << 8) | (uint32(bytes[offset + 2]) << 16) | (uint32(bytes[offset + 3]) << 24);
    }

    std::string ToHex(std::vector<uint8> const& bytes)
    {
        static char const digits[] = "0123456789ABCDEF";
        std::string text;
        text.reserve(bytes.size() * 2);
        for (uint8 value : bytes)
        {
            text.push_back(digits[value >> 4]);
            text.push_back(digits[value & 0x0F]);
        }
        return text;
    }
}

// The Midgard look key (66e design E4: same key in a slot, same draw), the one rule for 66g-1's ROWOWAppearanceHandler::GetLookKey (which returns it)
// and the snapshot's viewKey.  Rule G3: a Midgard-world template with an RO item row, else 0.  Headgear and garment: (VisualType << 24) | ViewID.  Weapon: its type's sprite list (GetWeaponSpriteLookKey).  Shield:
// (5 << 24) | the shield type GetIllusionDisplayIDForPlayer draws
uint32 ROWOWMod::GetMidgardLookKey(ItemTemplate const* proto, uint8 slot) const
{
    if (proto == nullptr || proto->World != MW_WORLD_MIDGARD)
        return 0;
    ROWOWItem const* roItem = GetROItemByItemTemplateID(proto->ItemId);
    if (roItem == nullptr)
        return 0;
    auto visualIter = ItemVisualsByItemID.find(proto->ItemId);
    ROWOWItemVisual const* visual = visualIter != ItemVisualsByItemID.end() ? &visualIter->second : nullptr;
    switch (slot)
    {
        case EQUIPMENT_SLOT_MAINHAND:
            return GetWeaponSpriteLookKey(roItem->WeaponType);
        case EQUIPMENT_SLOT_OFFHAND:
        {
            uint32 shieldType = ROWOW_RO_SHIELD_TYPE_SHIELD;
            if (visual != nullptr && visual->VisualType == ROWOW_ITEM_VISUAL_TYPE_SHIELD && visual->ViewID >= ROWOW_RO_SHIELD_TYPE_GUARD
                && visual->ViewID <= ROWOW_RO_SHIELD_TYPE_MIRROR_SHIELD)
                shieldType = visual->ViewID;
            return (uint32(ROWOW_ITEM_VISUAL_TYPE_SHIELD) << 24) | shieldType;
        }
        default:
            return visual != nullptr ? (uint32(visual->VisualType) << 24) | (visual->ViewID & 0x00FFFFFFu) : 0;
    }
}

// The snapshot's u16 view of a look key (the one projection, 18.16 v1): the weapon's key holds its sprite choices a byte each from bit 16 down (two at
// most today), so its first two choices (key >> 8); every other slot's low 16 bits (the headgear's or robe's ViewID, the shield type; the visual type
// is the slot's, and the item entry rides beside it)
uint16 ROWOWMod::GetMidgardLookViewKey(uint32 lookKey, uint8 slot)
{
    if (slot == EQUIPMENT_SLOT_MAINHAND)
        return uint16((lookKey >> 8) & 0xFFFF);
    return uint16(lookKey & 0xFFFF);
}

bool ROWOWMod::BuildLookSnapshot(Player* player, std::vector<uint8>& bytes, std::string& reason)
{
    bytes.clear();
    ROWOWIdentity* identity = player != nullptr ? player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") : nullptr;
    if (identity == nullptr || identity->Exists == false)
    {
        reason = "no Ragnarok identity made";
        return false;
    }
    ROWOWJob const* job = GetIdentityLookJob(player);
    if (job == nullptr)
    {
        reason = "no job shown";
        return false;
    }
    uint8 const sex = ROWOWGetOwnGender(player);
    if (sex != GENDER_MALE && sex != GENDER_FEMALE)
    {
        reason = Acore::StringFormat("gender {} is neither 0 nor 1", uint32(sex));
        return false;
    }
    // The body the game draws for the job's sprite in that gender, on foot (the riding body is never the snapshot's)
    uint32 const illusionSpellID = GetIdentityLookIllusionSpellID(player, false);
    auto illusionIter = IllusionsBySpellID.find(illusionSpellID);
    if (illusionSpellID == 0 || illusionIter == IllusionsBySpellID.end())
    {
        reason = Acore::StringFormat("job {} has no illusion in gender {}", job->JobID, uint32(sex));
        return false;
    }
    uint32 const bodyDisplayID = GetIllusionDisplayIDForPlayer(player, illusionIter->second);
    if (bodyDisplayID == 0)
    {
        reason = Acore::StringFormat("illusion {} has no display", illusionSpellID);
        return false;
    }

    bytes.reserve(ROWOWLookSnapshotBytes);
    bytes.push_back(ROWOWLookSnapshotVersion);
    bytes.push_back(sex);
    PutU16(bytes, job->JobID);
    PutU32(bytes, bodyDisplayID);
    bytes.push_back(identity->HairStyle);
    bytes.push_back(identity->HairColor);
    PutU16(bytes, 0);   // clothColor: no RO cloth palette is kept yet
    bytes.push_back(ROWOWLookSnapshotSlotCount);
    bytes.push_back(ROWOWLookSnapshotSlotStride);
    for (uint8 slot : ROWOWLookSnapshotSlots)
    {
        // R8b wears the RO gear in the stock slot.  Only a Midgard-world RO item counts (G3); anything else is an empty slot.  MW-DEV4 66g-2 (66g2-PLAN
        // 2.5; D804, D805): a hidden slot of world 1 (or a worn item taking any hidden slot, IsLookHidden) is source 2, with no item; else world 1's
        // applied look is source 1 (a weapon or shield look only over a worn one); else the worn item, source 0
        uint8 source = ROWOWLookSourceWorn;
        uint16 viewKey = 0;
        uint32 itemEntry = 0;
        Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        ItemTemplate const* proto = item != nullptr ? item->GetTemplate() : nullptr;
        ROWOWItem const* roItem = proto != nullptr && proto->World == MW_WORLD_MIDGARD ? GetROItemByItemTemplateID(proto->ItemId) : nullptr;
        MWAppliedLook const look = player->GetAppliedLook(MW_WORLD_MIDGARD, slot);
        bool const isWeaponSlot = slot == EQUIPMENT_SLOT_MAINHAND || slot == EQUIPMENT_SLOT_OFFHAND;
        ItemTemplate const* appliedProto = look.hidden == false && look.item != 0 && (isWeaponSlot == false || roItem != nullptr)
            ? sObjectMgr->GetItemTemplate(look.item) : nullptr;
        if (look.hidden == true || (roItem != nullptr && IsLookHidden(player, roItem->Locations) == true))
            source = ROWOWLookSourceHidden;
        else if (appliedProto != nullptr)
        {
            source = ROWOWLookSourceApplied;
            itemEntry = appliedProto->ItemId;
            viewKey = GetMidgardLookViewKey(GetMidgardLookKey(appliedProto, slot), slot);
        }
        else if (roItem != nullptr)
        {
            itemEntry = proto->ItemId;
            viewKey = GetMidgardLookViewKey(GetMidgardLookKey(proto, slot), slot);
        }
        bytes.push_back(slot);
        bytes.push_back(source);
        PutU16(bytes, viewKey);
        PutU32(bytes, itemEntry);
    }
    return bytes.size() == ROWOWLookSnapshotBytes;
}

bool ROWOWMod::BuildOfflineLookSnapshot(uint16 jobID, bool isNew, uint8 sex, uint8 hairStyle, uint8 hairColor, std::vector<uint8>& bytes,
    std::string& reason) const
{
    // MW-DEV4 T1316 B2: what the character's next Midgard save would write (BuildLookSnapshot), from the startup data only.  An identity made at its first
    // arrival (isNew) is a Novice (InitNewIdentity) whatever its class, wearing StartItems: only the start weapon shows in v1's six slots and on the
    // body.  A made one's gear is not read here (its next Midgard session writes it)
    bytes.clear();
    ROWOWJob const* job = GetJob(jobID);
    if (job == nullptr || (sex != GENDER_MALE && sex != GENDER_FEMALE))
    {
        reason = job == nullptr ? Acore::StringFormat("no job {}", jobID) : Acore::StringFormat("gender {} is neither 0 nor 1", uint32(sex));
        return false;
    }
    auto illusionSpellIter = IllusionSpellIDsByJobKey.find(GetIllusionJobKey(job->IllusionJobKey, sex == GENDER_MALE));
    auto illusionIter = illusionSpellIter != IllusionSpellIDsByJobKey.end() ? IllusionsBySpellID.find(illusionSpellIter->second) : IllusionsBySpellID.end();
    if (illusionIter == IllusionsBySpellID.end())
    {
        reason = Acore::StringFormat("job {} has no illusion in gender {}", job->JobID, uint32(sex));
        return false;
    }
    ROWOWIllusion const& illusion = illusionIter->second;
    ItemTemplate const* weaponProto = nullptr;
    uint32 weaponTypeID = 0;
    for (ROWOWStartItem const& startItem : StartItems)
    {
        ROWOWItem const* roItem = isNew == true && (startItem.EquipPosition & ROWOW_EQUIP_POSITION_HAND_R) != 0 ? GetROItemByItemTemplateID(startItem.ItemTemplateID) : nullptr;
        if (roItem == nullptr || roItem->IsWeapon == false || roItem->WeaponType >= ROWOW_WEAPON_TYPE_MAX)
            continue;
        weaponProto = sObjectMgr->GetItemTemplate(startItem.ItemTemplateID);
        weaponTypeID = GetIllusionWeaponSpriteTypeID(illusion, roItem->WeaponType);
        break;
    }
    auto displayIter = illusion.DisplayIDsByKey.find(ROWOWIllusion::GetIllusionDisplayKey(weaponTypeID, 0));
    if (displayIter == illusion.DisplayIDsByKey.end())
        displayIter = illusion.DisplayIDsByKey.find(ROWOWIllusion::GetIllusionDisplayKey(0, 0));
    if (displayIter == illusion.DisplayIDsByKey.end() || displayIter->second == 0)
    {
        reason = Acore::StringFormat("illusion {} has no display", illusionSpellIter->second);
        return false;
    }

    bytes.reserve(ROWOWLookSnapshotBytes);
    bytes.push_back(ROWOWLookSnapshotVersion);
    bytes.push_back(sex);
    PutU16(bytes, job->JobID);
    PutU32(bytes, displayIter->second);
    bytes.push_back(hairStyle);
    bytes.push_back(hairColor);
    PutU16(bytes, 0);   // clothColor, as BuildLookSnapshot
    bytes.push_back(ROWOWLookSnapshotSlotCount);
    bytes.push_back(ROWOWLookSnapshotSlotStride);
    for (uint8 slot : ROWOWLookSnapshotSlots)
    {
        ItemTemplate const* proto = slot == EQUIPMENT_SLOT_MAINHAND ? weaponProto : nullptr;
        bytes.push_back(slot);
        bytes.push_back(ROWOWLookSourceWorn);
        PutU16(bytes, proto != nullptr ? GetMidgardLookViewKey(GetMidgardLookKey(proto, slot), slot) : uint16(0));
        PutU32(bytes, proto != nullptr ? proto->ItemId : 0);
    }
    return bytes.size() == ROWOWLookSnapshotBytes;
}

void ROWOWMod::AppendOfflineLookSnapshot(ObjectGuid::LowType guid, uint16 jobID, bool isNew, uint8 sex, uint8 hairStyle, uint8 hairColor,
    CharacterDatabaseTransaction trans) const
{
    // MW-DEV4 T1316 B2 (Nathan 2026-12-22): the character list asked for right after the creation (or the service) draws the sprite, before the next login.
    // Never a reason for either to fail: nothing without the table or a body to draw.  Over a row there: the same version, gender and job (the first 4
    // bytes) keeps its body and gear and takes the new head (bytes 9 and 10); anything else is written whole
    if (IsLookSnapshotReady == false)
        return;
    std::vector<uint8> bytes;
    std::string reason;
    if (BuildOfflineLookSnapshot(jobID, isNew, sex, hairStyle, hairColor, bytes, reason) == false)
    {
        LOG_INFO("module.ROWOW", "look snapshot for the offline character {}: not written: {}", guid, reason);
        return;
    }
    trans->Append("INSERT INTO `mod_rowow_look_snapshot` (`guid`, `version`, `look`, `updated_at`) VALUES ({}, {}, 0x{}, UNIX_TIMESTAMP()) "
        "ON DUPLICATE KEY UPDATE `look` = IF(LEFT(`look`, 4) = LEFT(VALUES(`look`), 4), CONCAT(LEFT(`look`, 8), SUBSTRING(VALUES(`look`), 9, 2), SUBSTRING(`look`, 11)), "
        "VALUES(`look`)), `version` = VALUES(`version`), `updated_at` = VALUES(`updated_at`)", guid, uint32(ROWOWLookSnapshotVersion), ToHex(bytes));
    LOG_DEBUG("module.ROWOW", "look snapshot for the offline character {}: job {}{}, gender {}, head {}/{}, display {}", guid, jobID, isNew == true ? " (new)" : "",
        uint32(sex), uint32(hairStyle), uint32(hairColor), GetU32(bytes, 4));
}

bool ROWOWMod::IsLookSnapshotValid(std::vector<uint8> const& bytes)
{
    return bytes.size() == ROWOWLookSnapshotBytes && bytes[0] == ROWOWLookSnapshotVersion && bytes[1] <= GENDER_FEMALE &&
        bytes[12] == ROWOWLookSnapshotSlotCount && bytes[13] == ROWOWLookSnapshotSlotStride;
}

void ROWOWMod::CheckLookSnapshotTable()
{
    // At startup: without the table (mod_rowow_look_snapshot.sql not applied) the feature is off, with one error line: no writes, no reads.  Never a
    // character's save or delete: the snapshot's statements are always their own
    IsLookSnapshotReady = false;
    if (!CharacterDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = 'mod_rowow_look_snapshot'"))
    {
        LOG_ERROR("module.ROWOW", "ROWOWMod::CheckLookSnapshotTable found no mod_rowow_look_snapshot table, so no Midgard look is kept or sent to the character list (apply mod_rowow_look_snapshot.sql)");
        return;
    }
    IsLookSnapshotReady = true;
}

void ROWOWMod::DeleteLookSnapshot(ObjectGuid::LowType guidLow)
{
    // A character delete: its own statement, outside the delete's transaction
    if (IsLookSnapshotReady == true)
        CharacterDatabase.Execute("DELETE FROM `mod_rowow_look_snapshot` WHERE `guid` = {}", guidLow);
}

void ROWOWMod::WriteLookSnapshot(Player* player, char const* when)
{
    // A Midgard session only: the RO form on, on an RO map.  Never for a character refused at login (its rows stay as they were).  Its own asynchronous
    // statement, never inside the character's save transaction
    if (IsEnabled == false || IsLookSnapshotReady == false || player == nullptr || IsInROForm(player) == false || IsROMap(player->GetMapId()) == false || IsLoginRefused(player) == true)
        return;
    std::vector<uint8> bytes;
    std::string reason;
    if (BuildLookSnapshot(player, bytes, reason) == false)
    {
        LOG_DEBUG("module.ROWOW", "look snapshot for {} ({}): not written at {}: {}", player->GetName(), player->GetGUID().GetCounter(), when, reason);
        return;
    }
    ROWOWLookSnapshotState* state = player->CustomData.GetDefault<ROWOWLookSnapshotState>("ROWOWLookSnapshot");
    if (state->LastWrittenBytes == bytes)
        return;
    std::string const sql = Acore::StringFormat("INSERT INTO `mod_rowow_look_snapshot` (`guid`, `version`, `look`, `updated_at`) VALUES ({}, {}, 0x{}, UNIX_TIMESTAMP()) "
        "ON DUPLICATE KEY UPDATE `version` = VALUES(`version`), `look` = VALUES(`look`), `updated_at` = VALUES(`updated_at`)",
        player->GetGUID().GetCounter(), uint32(ROWOWLookSnapshotVersion), ToHex(bytes));
    CharacterDatabase.Execute(sql);
    state->LastWrittenBytes = bytes;
    LOG_DEBUG("module.ROWOW", "look snapshot for {} ({}): job {}, display {}, {} bytes ({})", player->GetName(), player->GetGUID().GetCounter(), GetU16(bytes, 2),
        GetU32(bytes, 4), bytes.size(), when);
}

void ROWOWMod::AddLookSnapshotsToEnum(std::vector<ObjectGuid> const& guids, std::unordered_map<uint32, std::map<uint8, std::vector<uint8>>>& looks)
{
    // FALLBACK (18.16 step 1): the core's phase 1 (MWEnumQueryHolder::AddModuleQuery) takes a CharacterDatabasePreparedStatement, and a module has no
    // statement of its own in CharacterDatabaseStatements, so this list's rows are read here, at phase 2, as mod-everquest's character list read does
    // (a blocking read on the world thread, one per framed list, of at most the account's characters).  Moves to phase 1 once the core has a statement
    if (IsEnabled == false || IsLookSnapshotReady == false || guids.empty() == true)
        return;
    // Lane Core's terms: ONE query per list, only the listed guids in an IN list, by the table's PRIMARY KEY (guid) (an index lookup), no other query
    // here, and one DEBUG line per list with the row count and the time taken.  A later core seam (a shared mw_character_look (guid, world, look)
    // table read by MWEnumQueryHolder) may replace this
    uint32 const startMSTime = getMSTime();
    std::string guidList;
    for (ObjectGuid const& guid : guids)
        guidList += Acore::StringFormat("{}{}", guidList.empty() == true ? "" : ",", guid.GetCounter());
    uint32 rows = 0;
    uint32 sent = 0;
    if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `look` FROM `mod_rowow_look_snapshot` WHERE `guid` IN ({})", guidList))
    {
        do
        {
            ++rows;
            Field* fields = result->Fetch();
            std::vector<uint8> bytes = fields[1].Get<Binary>();
            if (IsLookSnapshotValid(bytes) == false)
                continue;   // Not v1 (counted in the line below as rows - sent)
            looks[fields[0].Get<uint32>()][MW_WORLD_MIDGARD] = std::move(bytes);
            ++sent;
        } while (result->NextRow());
    }
    LOG_DEBUG("module.ROWOW", "look snapshot: char list of {} characters: {} rows, {} sent as Midgard looks ({} not v1), {} ms", guids.size(), rows, sent,
        rows - sent, GetMSTimeDiffToNow(startMSTime));
}

std::vector<uint8> ROWOWMod::ReadStoredLookSnapshot(ObjectGuid::LowType guidLow)
{
    // GM .ro looksnapshot only (a blocking read)
    if (IsLookSnapshotReady == false)
        return std::vector<uint8>();
    QueryResult result = CharacterDatabase.Query("SELECT `look` FROM `mod_rowow_look_snapshot` WHERE `guid` = {}", guidLow);
    if (result == nullptr)
        return std::vector<uint8>();
    return result->Fetch()[0].Get<Binary>();
}

std::vector<std::string> ROWOWMod::DescribeLookSnapshot(std::vector<uint8> const& bytes)
{
    std::vector<std::string> lines;
    if (IsLookSnapshotValid(bytes) == false)
    {
        lines.push_back(Acore::StringFormat("  invalid: {} bytes (v1 is 62) {}", bytes.size(), ToHex(bytes)));
        return lines;
    }
    lines.push_back(Acore::StringFormat("  v{} sex {} job {} display {} hair {}/{} cloth {}", uint32(bytes[0]), uint32(bytes[1]), GetU16(bytes, 2), GetU32(bytes, 4),
        uint32(bytes[8]), uint32(bytes[9]), GetU16(bytes, 10)));
    for (uint8 i = 0; i < ROWOWLookSnapshotSlotCount; ++i)
    {
        std::size_t const offset = ROWOWLookSnapshotHeaderBytes + std::size_t(i) * ROWOWLookSnapshotSlotStride;
        uint8 const source = bytes[offset + 1];
        lines.push_back(Acore::StringFormat("  slot {}: {} view {} item {}", uint32(bytes[offset]), source == ROWOWLookSourceWorn ? "worn" :
            (source == ROWOWLookSourceHidden ? "hidden" : (source == ROWOWLookSourceApplied ? "applied" : "?")), GetU16(bytes, offset + 2), GetU32(bytes, offset + 4)));
    }
    lines.push_back(Acore::StringFormat("  {}", ToHex(bytes)));
    return lines;
}

std::vector<uint8> ROWOWMod::GetLastWrittenLookSnapshot(Player* player)
{
    ROWOWLookSnapshotState const* state = player != nullptr ? player->CustomData.Get<ROWOWLookSnapshotState>("ROWOWLookSnapshot") : nullptr;
    return state != nullptr ? state->LastWrittenBytes : std::vector<uint8>();
}
