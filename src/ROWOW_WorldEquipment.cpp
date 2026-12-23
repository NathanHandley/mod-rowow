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

// Where the RO equipment worn is (MergedWorlds world equipment, the core's PlayerWorldEquipment.cpp; E:\MW\SHARED.md "World containers").  An item
// worn leaves the bags for world ROWOW_MAP_WORLD's equipment container, one slot per RO equipment position bit (ROWOW.h's ROWOW_EQUIP_POSITION_*:
// the slot is the bit's number).  An item worn in several positions (a two-handed weapon, a headgear covering two) is in the slot of its lowest
// bit, the others stay empty.  Each save slot's identity has its own set (its IdentityID), the one in use being the identity's.  The identity's
// ItemGUIDsByEquipPosition stays the index of what's worn where, built from the container (RebuildWornEquipment) and kept by equip and unequip.
//
// The client's drags on the slots (the RO_Identity addon's buttons pick up and drop on container 61) come here through ROWOWWorldEquipmentHandler.
// The staging container isn't used by Ragnarok: every drag on it is refused

#include "Bag.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "Player.h"
#include "ScriptMgr.h"

#include "ROWOW.h"

namespace
{
    // MW-DEV4 chunk R8b-6 (R8b-PLAN 3.12, E5): world 1's equipment container takes no client wear, take-off or move any more.  RO gear is worn in its
    // Ragnarok class's equipment groups (C12's cells, the stock slots and the class containers) through the core's own paths; the container is still
    // registered because the migration reads its kind 0 rows (D763).  Every drag on it is refused, with no change
    class ROWOWWorldEquipmentHandler : public WorldEquipmentHandler
    {
    public:
        InventoryResult OnClientWear(Player* /*player*/, uint8 /*world*/, uint8 /*block*/, uint8 /*slot*/, Item* /*item*/) override
        {
            return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
        }

        InventoryResult OnClientTakeOff(Player* /*player*/, uint8 /*world*/, uint8 /*block*/, uint8 /*slot*/, uint8 /*bag*/, uint8 /*bagSlot*/) override
        {
            return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
        }

        InventoryResult OnClientMove(Player* /*player*/, uint8 /*world*/, uint8 /*fromBlock*/, uint8 /*fromSlot*/, uint8 /*toBlock*/, uint8 /*toSlot*/) override
        {
            return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
        }
    };

    ROWOWWorldEquipmentHandler WorldEquipmentHandlerInstance;

    // MW-DEV4 chunk R8b-1: the slot table (R8b-PLAN section 2), each group's RO positions, a group's own position first.  Head, Neck, Shoulder lead, so the
    // builder meets a headgear's group before the groups it covers
    struct ROWOWEquipGroupPositions
    {
        uint8 Group;
        uint32 Position;    // The group's own position
        uint32 Positions;   // Every position an item worn in the group may hold (its costume position too)
    };

    constexpr ROWOWEquipGroupPositions ROWOWEquipGroups[] =
    {
        { 0,                        ROWOW_EQUIP_POSITION_HEAD_TOP,  ROWOW_EQUIP_POSITION_HEAD_TOP | ROWOW_EQUIP_POSITION_COSTUME_HEAD_TOP },
        { 1,                        ROWOW_EQUIP_POSITION_HEAD_MID,  ROWOW_EQUIP_POSITION_HEAD_MID | ROWOW_EQUIP_POSITION_COSTUME_HEAD_MID },
        { 2,                        ROWOW_EQUIP_POSITION_HEAD_LOW,  ROWOW_EQUIP_POSITION_HEAD_LOW | ROWOW_EQUIP_POSITION_COSTUME_HEAD_LOW },
        { 4,                        ROWOW_EQUIP_POSITION_ARMOR,     ROWOW_EQUIP_POSITION_ARMOR },
        { 7,                        ROWOW_EQUIP_POSITION_SHOES,     ROWOW_EQUIP_POSITION_SHOES },
        { 12,                       ROWOW_EQUIP_POSITION_ACC_L,     ROWOW_EQUIP_POSITION_ACC_L },
        { 13,                       ROWOW_EQUIP_POSITION_ACC_R,     ROWOW_EQUIP_POSITION_ACC_R },
        { 14,                       ROWOW_EQUIP_POSITION_GARMENT,   ROWOW_EQUIP_POSITION_GARMENT | ROWOW_EQUIP_POSITION_COSTUME_GARMENT },
        { 15,                       ROWOW_EQUIP_POSITION_HAND_R,    ROWOW_EQUIP_POSITION_HAND_R },
        { 16,                       ROWOW_EQUIP_POSITION_HAND_L,    ROWOW_EQUIP_POSITION_HAND_L },
        { ROWOW_EQUIP_GROUP_AMMO,   ROWOW_EQUIP_POSITION_AMMO,      ROWOW_EQUIP_POSITION_AMMO },
    };
    constexpr uint8 ROWOWHeadGroupCount = 3;

    constexpr uint32 GetROWOWEquipGroupsMask()
    {
        uint32 mask = 0;
        for (ROWOWEquipGroupPositions const& entry : ROWOWEquipGroups)
            mask |= uint32(1) << entry.Group;
        return mask;
    }
    static_assert(GetROWOWEquipGroupsMask() == ROWOW_EQUIP_GROUP_MASK, "R8b-PLAN section 2: the slot table's groups are the Ragnarok group mask");

    ROWOWEquipGroupPositions const* FindROWOWEquipGroup(uint8 group)
    {
        for (ROWOWEquipGroupPositions const& entry : ROWOWEquipGroups)
            if (entry.Group == group)
                return &entry;
        return nullptr;
    }
}

void ROWOWMod::RegisterWorldEquipment()
{
    // At startup (OnAfterConfigLoad), before any session exists
    Player::RegisterWorldEquipment(ROWOW_MAP_WORLD, ROWOW_WORN_SLOT_COUNT, &WorldEquipmentHandlerInstance);
}

uint8 ROWOWMod::GetWornSlot(uint32 equipPosition)
{
    for (uint8 slot = 0; slot < ROWOW_WORN_SLOT_COUNT; slot++)
        if ((equipPosition & (uint32(1) << slot)) != 0)
            return slot;
    return ROWOW_WORN_SLOT_COUNT;
}

uint32 ROWOWMod::GetWornEquipPosition(uint8 slot, ROWOWItem const* roItem)
{
    // Derived, never stored: the item's own positions, but only the slot's position for one that chooses between positions (an accessory, a weapon
    // held in the left hand) or whose positions don't hold its slot
    uint32 slotPosition = uint32(1) << slot;
    uint32 locations = roItem != nullptr ? roItem->Locations : 0;
    if (locations == 0 || locations == ROWOW_EQUIP_POSITION_ACC || (locations & slotPosition) == 0)
        return slotPosition;
    // The lowest position an item covers is its slot: anything else would be a place PCEquipItem never puts it
    if (GetWornSlot(locations) != slot)
        return slotPosition;
    return locations;
}

Item* ROWOWMod::GetWornItem(Player* player, ObjectGuid::LowType itemGUID) const
{
    // MW-DEV4 chunk R8b-1 (R8b-PLAN 3.2): once the index is the class's groups', a worn item is in a stock equipment slot or in effect in a class
    // container (group 21, ammunition), never in world equipment
    if (IsWornIndexFromClass() == true)
    {
        ObjectGuid guid = ObjectGuid::Create<HighGuid::Item>(itemGUID);
        if (Item* item = player->GetItemByGuid(guid); item != nullptr && item->IsEquipped() == true)
            return item;
        if (Item* item = player->GetClassContainerItemInEffect(ROWOW_EQUIP_GROUP_AMMO); item != nullptr && item->GetGUID() == guid)
            return item;
        return nullptr;
    }
    return player->GetWorldEquipmentItemByGuid(ROWOW_MAP_WORLD, ObjectGuid::Create<HighGuid::Item>(itemGUID));
}

Item* ROWOWMod::GetWornOrCarriedItem(Player* player, ObjectGuid::LowType itemGUID) const
{
    if (Item* item = GetWornItem(player, itemGUID))
        return item;
    return player->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGUID));
}

uint32 ROWOWMod::GetFreeCarriedPlaces(Player* player, ItemTemplate const* proto) const
{
    // The free places an item taken off can go to.  MW-DEV chunk W3b (research 19 X6): the take-off stores in the selected inventory, then "anywhere" down
    // the overflow order (Player::TakeOffWorldEquipmentItem), so the count is the core's for the same item (Player::GetFreeInventorySpace(proto)), never
    // the stock slots alone
    return player->GetFreeInventorySpace(proto);
}

std::vector<Item*> ROWOWMod::GetCarriedItems(Player const* player) const
{
    // MW-DEV chunk W3b (research 19 X6, W3b review N1): the core's walk (Player::ForEachCarriedItem), the selected inventory first, then the held ones
    std::vector<Item*> items;
    auto visit = [player, &items](Item* item, uint8 /*inventory*/)
    {
        if (item == nullptr || player->IsHeldCarriedBag(item) == true)
            return;
        if (item->GetBagSlot() == INVENTORY_SLOT_BAG_0 && item->GetSlot() >= INVENTORY_SLOT_BAG_START && item->GetSlot() < INVENTORY_SLOT_BAG_END)
            return; // A stock bag place's bag
        items.push_back(item);
    };
    player->ForEachCarriedItem(uint8(1u << player->GetSelectedCarriedInventory()), visit);
    player->ForEachCarriedItem(player->GetHeldCarriedInventoryMask(), visit);
    return items;
}

uint8 ROWOWMod::GetROEquipGroupOfLocations(uint32 locations)
{
    // In the table's order: a headgear's highest head position (TOP > MID > LOW, T810 Q-INT2) wins, an accessory worn on either side is Trinket 1's, a
    // weapon for both hands (or either) is Main Hand's
    for (ROWOWEquipGroupPositions const& entry : ROWOWEquipGroups)
        if ((locations & entry.Positions) != 0)
            return entry.Group;
    return ROWOW_EQUIP_GROUP_NONE;
}

uint32 ROWOWMod::GetROCoveredGroupMaskOfLocations(uint32 locations)
{
    // Only a headgear covers (its other head positions' groups): 0x0300 in Head covers Neck, 0x0301 (full face) Neck and Shoulder, 0x0201 in Neck
    // Shoulder.  A two-handed weapon's off hand is the stock INVTYPE_2HWEAPON's, ammunition covers nothing (R8b-PLAN section 2).  MW-DEV4 chunk R8b-3
    // (review NIT 3): only the real head positions cover (each group's own Position), so a costume 0x0C00 in Head covers nothing and never leaves a
    // real Neck item out.  The class handler's GetCoveredGroupMask answers this to the core
    uint8 group = GetROEquipGroupOfLocations(locations);
    uint32 coveredMask = 0;
    for (uint8 head = 0; head < ROWOWHeadGroupCount; head++)
        if (ROWOWEquipGroups[head].Group != group && group < ROWOWEquipGroups[ROWOWHeadGroupCount].Group && (locations & ROWOWEquipGroups[head].Position) != 0)
            coveredMask |= uint32(1) << ROWOWEquipGroups[head].Group;
    return coveredMask;
}

uint32 ROWOWMod::GetROEquipPositionOfGroup(uint8 group, uint32 locations)
{
    // As GetWornEquipPosition for a slot: the item's own positions, but only the group's position for one that chooses between positions (an accessory,
    // a weapon held in the left hand), whose positions don't hold the group's, or (a headgear) whose own group is another
    ROWOWEquipGroupPositions const* entry = FindROWOWEquipGroup(group);
    if (entry == nullptr)
        return 0;
    uint32 groupLocations = locations & entry->Positions;
    if (groupLocations == 0)
        return entry->Position;
    if (locations == ROWOW_EQUIP_POSITION_ACC || GetROEquipGroupOfLocations(locations) != group)
        return groupLocations;
    return locations;
}

uint8 ROWOWMod::GetWornClassSlot(Player const* player, ROWOWIdentity const& identity)
{
    if (identity.ClassID == 0)
        return MAX_MW_CLASS_SLOTS;
    for (uint8 classSlot = MW_CLASS_SLOT_PRIMARY; classSlot < MAX_MW_CLASS_SLOTS; classSlot++)
    {
        MWActiveClass const& cls = classSlot == MW_CLASS_SLOT_PRIMARY ? player->GetPrimaryClass() : (classSlot == MW_CLASS_SLOT_SECONDARY ?
            player->GetSecondaryClass() : player->GetBonusClass());
        if (cls.IsSet() && cls.cls.world == MW_WORLD_MIDGARD && cls.cls.id == identity.ClassID)
            return classSlot;
    }
    return MAX_MW_CLASS_SLOTS;
}

uint8 ROWOWMod::GetWornItemClassSlot(Player const* player, Item const* item)
{
    // MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): the class slot that wears a worn item, by its group's choice (derived, never
    // stored): a stock slot's item is its group's (a stock slot's number is its group's), the ammunition in effect group 21's.  MAX_MW_CLASS_SLOTS for
    // an item worn nowhere or in a group no class chose
    if (player == nullptr || item == nullptr)
        return MAX_MW_CLASS_SLOTS;
    uint8 group = ROWOW_EQUIP_GROUP_NONE;
    if (item->IsEquipped() == true && item->GetBagSlot() == INVENTORY_SLOT_BAG_0 && item->GetSlot() < EQUIPMENT_SLOT_END)
        group = item->GetSlot();
    else if (player->GetClassContainerItemInEffect(ROWOW_EQUIP_GROUP_AMMO) == item)
        group = ROWOW_EQUIP_GROUP_AMMO;
    if (group == ROWOW_EQUIP_GROUP_NONE)
        return MAX_MW_CLASS_SLOTS;
    uint8 const choice = player->GetEquipmentChoice(group);
    if (choice == MW_EQUIP_CHOICE_NONE || choice > MAX_MW_CLASS_SLOTS)
        return MAX_MW_CLASS_SLOTS;
    return uint8(choice - 1);
}

uint16 ROWOWMod::GetWornItemClassID(Player const* player, Item const* item)
{
    // MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): the Ragnarok class (MWClassId::id of world Midgard) seated in the slot that wears
    // the item; 0 when no class does or the class is of another world
    uint8 const classSlot = GetWornItemClassSlot(player, item);
    if (classSlot >= MAX_MW_CLASS_SLOTS)
        return 0;
    MWActiveClass const& cls = classSlot == MW_CLASS_SLOT_PRIMARY ? player->GetPrimaryClass() : (classSlot == MW_CLASS_SLOT_SECONDARY ?
        player->GetSecondaryClass() : player->GetBonusClass());
    return cls.IsSet() && cls.cls.world == MW_WORLD_MIDGARD ? cls.cls.id : uint16(0);
}

bool ROWOWMod::IsOwnWornItem(Player const* player, ROWOWIdentity const& identity, Item const* item)
{
    // MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): whether the identity's own class wears the item (its group chosen by the identity's
    // class slot).  An item whose wearer can't be told (no choice, not found) counts as the identity's own, so it is judged as before the correction
    uint8 const owner = GetWornItemClassSlot(player, item);
    return owner >= MAX_MW_CLASS_SLOTS || owner == GetWornClassSlot(player, identity);
}

void ROWOWMod::RebuildWornIndexFromClass(Player* player, ROWOWIdentity& identity) const
{
    // MW-DEV4 chunk R8b-1 (R8b-PLAN 3.2): the derived index.  A group the worn headgear covers, or an item whose positions are already taken, is left
    // out with an error (the core refuses both from R8a on: A1, INVTYPE_2HWEAPON).  MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): what
    // every group's choice wears counts, whichever class slot (the Primary, the Secondary or the Bonus) chose it, as the core's WoW stats do; the
    // identity's class must still be seated.  Each entry's wearing class is derived from its group's choice (GetWornItemClassSlot)
    identity.ItemGUIDsByEquipPosition.clear();
    // MW-DEV4 chunk R8b-3: every build is the baseline OnPlayerUpdate's backstop compares with (CheckWornIndexFromClass)
    identity.WornIndexSignature = GetWornIndexSignature(player, identity);
    identity.IsWornIndexBuilt = true;
    uint8 classSlot = GetWornClassSlot(player, identity);
    if (classSlot >= MAX_MW_CLASS_SLOTS)
        return;
    uint32 coveredGroupMask = 0;
    uint32 takenPositions = 0;
    for (ROWOWEquipGroupPositions const& entry : ROWOWEquipGroups)
    {
        // MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): any class's choice, not only this class's slot
        if (player->GetEquipmentChoice(entry.Group) == MW_EQUIP_CHOICE_NONE)
            continue;
        Item* item = entry.Group < MW_EQUIP_GROUP_NO_STOCK_FIRST ? player->GetItemByPos(INVENTORY_SLOT_BAG_0, entry.Group) :
            player->GetClassContainerItemInEffect(entry.Group);
        if (item == nullptr)
            continue;
        ROWOWItem const* roItem = GetROItem(item);
        // MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): an item that is no Ragnarok item has no RO data and is left out silently (no
        // error line on every rebuild); its WoW stats are the core's.  No RO/non-RO mixed pair can reach here: Midgard seats only Ragnarok classes
        // (DIRECTION 2026-12-15, Integrator ruling on Q1), so a non-RO item in a group is a stray one, not another world's class's choice
        if (roItem == nullptr)
            continue;
        uint32 locations = roItem != nullptr ? roItem->Locations : 0;
        uint32 equipPosition = GetROEquipPositionOfGroup(entry.Group, locations);
        if (roItem == nullptr || (coveredGroupMask & (uint32(1) << entry.Group)) != 0 || (takenPositions & equipPosition) != 0)
        {
            LOG_ERROR("module.ROWOW", "RebuildWornIndexFromClass: {} wears item {} (entry {}, positions {:#x}) in group {}, which {}: left out of the status", player->GetName(),
                item->GetGUID().GetCounter(), item->GetEntry(), locations, entry.Group, roItem == nullptr ? "isn't a Ragnarok item" : ((coveredGroupMask & (uint32(1) <<
                entry.Group)) != 0 ? "the headgear worn covers" : "another worn item already holds"));
            continue;
        }
        if ((locations & FindROWOWEquipGroup(entry.Group)->Positions) == 0 && !(entry.Group == 16 && locations == ROWOW_EQUIP_POSITION_HAND_R))
            LOG_ERROR("module.ROWOW", "RebuildWornIndexFromClass: {} wears item {} (entry {}) in group {}, which isn't one of its positions ({:#x})", player->GetName(),
                item->GetGUID().GetCounter(), item->GetEntry(), entry.Group, locations);
        takenPositions |= equipPosition;
        coveredGroupMask |= GetROCoveredGroupMaskOfLocations(equipPosition);
        identity.ItemGUIDsByEquipPosition[equipPosition] = item->GetGUID().GetCounter();
    }
}

uint64 ROWOWMod::GetWornIndexSignature(Player const* player, ROWOWIdentity const& identity)
{
    // MW-DEV4 chunk R8b-3 (R8b-PLAN 3.3, the backstop): what RebuildWornIndexFromClass reads, as one number (11 groups; cheap enough for each update).
    // MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): every group's choice and its worn item, whichever class chose it, so a choice
    // flip is seen even when neither side's item is an RO item (MarkWornIndexDirty ignores those)
    uint8 classSlot = GetWornClassSlot(player, identity);
    uint64 signature = 0x9E3779B97F4A7C15ull ^ classSlot;
    if (classSlot >= MAX_MW_CLASS_SLOTS)
        return signature;
    for (ROWOWEquipGroupPositions const& entry : ROWOWEquipGroups)
    {
        Item const* item = nullptr;
        uint8 const choice = player->GetEquipmentChoice(entry.Group);
        if (choice != MW_EQUIP_CHOICE_NONE)
            item = entry.Group < MW_EQUIP_GROUP_NO_STOCK_FIRST ? player->GetItemByPos(INVENTORY_SLOT_BAG_0, entry.Group) :
                player->GetClassContainerItemInEffect(entry.Group);
        signature = (signature * 1000003ull) ^ choice;
        signature = (signature * 1000003ull) ^ (item != nullptr ? uint64(item->GetGUID().GetCounter()) : 0ull);
    }
    return signature;
}

Item* ROWOWMod::GetWornItemOfSlot(Player* player, ROWOWIdentity const& identity, uint8 slot) const
{
    uint32 equipPosition = GetWornEquipPositionOfSlot(identity, slot);
    auto itemGUIDIter = equipPosition != 0 ? identity.ItemGUIDsByEquipPosition.find(equipPosition) : identity.ItemGUIDsByEquipPosition.end();
    return itemGUIDIter != identity.ItemGUIDsByEquipPosition.end() ? GetWornItem(player, itemGUIDIter->second) : nullptr;
}

InventoryResult ROWOWMod::TakeWornItemOffFromClass(Player* player, Item* item, bool isAsked, uint8 bag, uint8 bagSlot)
{
    // MW-DEV4 chunk R8b-3 (R8b-PLAN 3.5): MoveWornItemOff's rule for the class's equipment.  Group 21 (ammunition, in effect in its class container):
    // the core's take-off (it may refuse, e.g. in combat: then the stack stays worn).  A stock slot: the place asked (else, forced, anywhere), the
    // player's ask also by the stock unequip rules (CanUnequipItem: combat, the hooks); forced with no room, by mail (the core's own covered take-off
    // pattern, Player::_AutoUnequipCoveredIfNeed).  The caller holds the forced scope for a forced one
    if (item == nullptr)
        return EQUIP_ERR_ITEM_NOT_FOUND;
    // MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16), Integrator ruling on Q2: a forced take-off of an item another class's choice
    // wears (the Secondary's, the Bonus's) sends it to that class's own container, never to the selected inventory's bags: the core's choice change
    // to none (SetEquipmentChoice: the item to its own class's container, the group's choice then 0, as the core's own send-home does).  The core
    // may refuse it (dead, a class switch, armor in combat, a running arena: CanUnequipItem); then the take-off below, as before, logged
    if (isAsked == false)
    {
        uint8 const owner = GetWornItemClassSlot(player, item);
        uint8 const group = item->IsEquipped() == true ? item->GetSlot() : uint8(ROWOW_EQUIP_GROUP_AMMO);
        if (owner < MAX_MW_CLASS_SLOTS && owner != GetWornClassSlot(player, *GetIdentity(player)))
        {
            ROWOWForcedEquipScope forcedScope(player);
            std::string reason;
            InventoryResult homeResult = player->SetEquipmentChoice(group, MW_EQUIP_CHOICE_NONE, &reason);
            if (homeResult == EQUIP_ERR_OK && GetWornItem(player, item->GetGUID().GetCounter()) == nullptr)
            {
                LOG_INFO("module.ROWOW", "TakeWornItemOffFromClass: {}'s worn item {} (entry {}) came off group {} to its own class slot {}'s container; the group's choice is now 0",
                    player->GetName(), item->GetGUID().GetCounter(), item->GetEntry(), uint32(group), uint32(owner));
                return EQUIP_ERR_OK;
            }
            if (homeResult != EQUIP_ERR_OK)
                LOG_INFO("module.ROWOW", "TakeWornItemOffFromClass: {}'s worn item {} (entry {}) of class slot {} could not go to its own container ({}{}{}): taken off as before",
                    player->GetName(), item->GetGUID().GetCounter(), item->GetEntry(), uint32(owner), uint32(homeResult), reason.empty() ? "" : ": ", reason);
        }
    }
    if (item->IsEquipped() == false)
    {
        // MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): group 21's own class slot (its choice), not the identity's
        uint8 classSlot = GetWornItemClassSlot(player, item);
        if (classSlot >= MAX_MW_CLASS_SLOTS || player->GetClassContainerItemInEffect(ROWOW_EQUIP_GROUP_AMMO) != item)
            return EQUIP_ERR_ITEM_NOT_FOUND;
        InventoryResult result = player->TakeOffClassEquipmentItem(classSlot, ROWOW_EQUIP_GROUP_AMMO, bag, bagSlot);
        if (result != EQUIP_ERR_OK && isAsked == false && bag != NULL_BAG)
            result = player->TakeOffClassEquipmentItem(classSlot, ROWOW_EQUIP_GROUP_AMMO);
        if (result != EQUIP_ERR_OK && isAsked == false)
            LOG_INFO("module.ROWOW", "TakeWornItemOffFromClass: {}'s worn ammunition {} (entry {}) could not come off ({}): it stays worn", player->GetName(),
                item->GetGUID().GetCounter(), item->GetEntry(), uint32(result));
        return result;
    }
    uint8 const slot = item->GetSlot();
    ItemPosCountVec dest;
    InventoryResult result = player->CanStoreItem(bag, bagSlot, dest, item, false);
    if (result != EQUIP_ERR_OK && isAsked == false && bag != NULL_BAG)
    {
        dest.clear();
        result = player->CanStoreItem(NULL_BAG, NULL_SLOT, dest, item, false);
    }
    if (result == EQUIP_ERR_OK && isAsked == true)
        result = player->CanUnequipItem(item->GetPos(), false);
    // Review N1: RemoveItem and MoveItemFromInventory fire no OnPlayerUnequip, so it is fired here, as the core's own take-offs do by hand
    // (Player::WearClassEquipmentItem).  The core's covered take-off tries _SendStockItemHome before the mail; that is private to the core
    if (result == EQUIP_ERR_OK)
    {
        player->RemoveItem(INVENTORY_SLOT_BAG_0, slot, true);
        sScriptMgr->OnPlayerUnequip(player, item);
        player->StoreItem(dest, item, true);
        return EQUIP_ERR_OK;
    }
    if (isAsked == true)
        return result;
    std::string itemName = item->GetTemplate()->Name1;
    LOG_INFO("module.ROWOW", "TakeWornItemOffFromClass: {}'s worn item {} (entry {}) came off stock slot {} with no room in the bags, sent by mail", player->GetName(),
        item->GetGUID().GetCounter(), item->GetEntry(), slot);
    player->MoveItemFromInventory(INVENTORY_SLOT_BAG_0, slot, true);
    sScriptMgr->OnPlayerUnequip(player, item);
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    item->DeleteFromInventoryDB(trans);
    item->SaveToDB(trans);
    MailDraft draft("Ragnarok Online", "Your bags had no room for this when it came off, so it was sent to you here.");
    draft.AddItem(item);
    // T1369 (the owner, 2026-12-23: "10 years"): the core's life of a letter with the character's own gear, in place of the 30 days of a system mail
    draft.SendMailTo(trans, MailReceiver(player), MailSender(MAIL_NORMAL, 0, MAIL_STATIONERY_GM), MAIL_CHECK_MASK_NONE, 0, MW_KEPT_MAIL_LIFE_DAYS);
    CharacterDatabase.CommitTransaction(trans);
    ChatHandler(player->GetSession()).SendSysMessage(fmt::format("Your {} came off and was sent to you by mail: there was no room in your bags.", itemName));
    return EQUIP_ERR_OK;
}

void ROWOWMod::RebuildWornEquipment(Player* player, ROWOWIdentity& identity) const
{
    // MW-DEV4 chunk R8b-1: from the class's groups once the Ragnarok group mask is set (R8a); until then from world equipment, as before
    if (IsWornIndexFromClass() == true)
    {
        RebuildWornIndexFromClass(player, identity);
        return;
    }
    identity.ItemGUIDsByEquipPosition.clear();
    for (uint8 slot = 0; slot < ROWOW_WORN_SLOT_COUNT; slot++)
    {
        Item* item = player->GetWorldEquipmentItem(ROWOW_MAP_WORLD, slot);
        if (item == nullptr)
            continue;
        ROWOWItem const* roItem = GetROItem(item);
        uint32 equipPosition = GetWornEquipPosition(slot, roItem);
        if (roItem == nullptr || (roItem->Locations & equipPosition) == 0)
            LOG_ERROR("module.ROWOW", "RebuildWornEquipment: {} wears item {} (entry {}) in slot {}, which isn't one of its positions ({:#x})", player->GetName(),
                item->GetGUID().GetCounter(), item->GetEntry(), slot, roItem != nullptr ? roItem->Locations : 0);
        identity.ItemGUIDsByEquipPosition[equipPosition] = item->GetGUID().GetCounter();
    }
}

void ROWOWMod::ActivateIdentityEquipment(Player* player, ROWOWIdentity& identity)
{
    // The identity's set goes in use (the set of the identity before it is put away), then what mod_rowow_identity_equipment had worn from before
    // world equipment is put in it (once: the rows go with the next save of the inventory).  The core loads the sets with the inventory; an
    // identity loaded before that waits (GetIdentity does this at its next call).  MW-DEV chunk W3b (fix batch S0): never for a character refused at
    // login (no set put in use, no legacy worn row moved: it is kicked with its rows as they were)
    if (IsLoginRefused(player) == true)
        return;
    if (player->IsWorldEquipmentLoaded() == false)
    {
        identity.IsWorldEquipmentActivationPending = true;
        return;
    }
    identity.IsWorldEquipmentActivationPending = false;
    // MW-DEV chunk R3 (R3-DESIGN-CHECK S2; K1): the empty identity (ID 0) takes this branch too, and never puts a set keyed by 0 in use
    if (identity.Exists == false || identity.IdentityID == 0)
    {
        // An identity not made yet (or the empty one) wears nothing: the identity before it keeps its set, put away
        player->DeactivateWorldEquipmentSet(ROWOW_MAP_WORLD);
        identity.ItemGUIDsByEquipPosition.clear();
        return;
    }
    InventoryResult result = player->ActivateWorldEquipmentSet(ROWOW_MAP_WORLD, identity.IdentityID);
    if (result != EQUIP_ERR_OK)
        LOG_ERROR("module.ROWOW", "ActivateIdentityEquipment: {}'s identity {} equipment couldn't be put in use ({})", player->GetName(), identity.IdentityID, uint32(result));
    // MW-DEV4 chunk R8b-5 (design check S15): a legacy row moved into the world-1 set is the worn-gear migration's next (until R8b-6 closes the handler)
    if (MigrateLegacyEquipmentRows(player, identity) == true)
        if (ROWOWClassLinks* links = player->CustomData.Get<ROWOWClassLinks>("ROWOWClassLinks"))
            links->IsWornMigrationPending = true;
    RebuildWornEquipment(player, identity);
}

bool ROWOWMod::MigrateLegacyEquipmentRows(Player* player, ROWOWIdentity& identity)
{
    // Migration: each item where it is (the bags) into its slot, unless that's taken.  Nothing is ever displaced.  MW-DEV chunk W3b: no identity has a
    // put away list any more (a cut identity's set waits in the pending table, an unmarked one's in its old rows), so an item found nowhere keeps its
    // legacy rows, for every identity: its class inventory can still bring it.  MW-DEV chunk W3b phase B (G24, S13, PHASEB-PLAN 5.6; Lane Core C-4
    // default): WearWorldEquipmentSetItem takes an item only from a stock carried position, so one found in a HELD inventory (ForEachCarriedItem(0xF)) is
    // not worn either; both kinds stay in memory (this runs again after an adoption of the identity in use: RunAdoption) and their rows stay.  An entry
    // whose slot is taken, whose item is worn already, or whose item is found but refused, leaves memory (as before).  The rows' DELETE (every row of the
    // identity) is asked only when no entry is left.  True when an item was put on
    if (identity.LegacyEquipmentRows.empty() == true)
        return false;
    bool isMoved = false;
    for (auto legacyIter = identity.LegacyEquipmentRows.begin(); legacyIter != identity.LegacyEquipmentRows.end();)
    {
        uint32 const equipPosition = legacyIter->first;
        ObjectGuid::LowType const itemLowGUID = legacyIter->second;
        uint8 slot = GetWornSlot(equipPosition);
        ObjectGuid itemGUID = ObjectGuid::Create<HighGuid::Item>(itemLowGUID);
        if (slot >= ROWOW_WORN_SLOT_COUNT || player->GetWorldEquipmentItem(ROWOW_MAP_WORLD, slot) != nullptr || GetWornItem(player, itemLowGUID) != nullptr)
        {
            legacyIter = identity.LegacyEquipmentRows.erase(legacyIter);
            continue;
        }
        // Held (an inventory that is not selected: Player::GetItemByGuid finds such an item too, and the wear would refuse it) is kept, as not found is
        bool isHeld = false;
        player->ForEachCarriedItem(player->GetHeldCarriedInventoryMask(), [&isHeld, itemLowGUID](Item* carriedItem, uint8 /*inventory*/)
        {
            if (carriedItem->GetGUID().GetCounter() != itemLowGUID)
                return true;
            isHeld = true;
            return false;
        });
        InventoryResult migrateResult = EQUIP_ERR_ITEM_NOT_FOUND;
        if (isHeld == false)
            if (Item* item = player->GetItemByGuid(itemGUID))
                migrateResult = player->WearWorldEquipmentItem(ROWOW_MAP_WORLD, slot, item);
        LOG_INFO("module.ROWOW", "MigrateLegacyEquipmentRows: {}'s identity {}: worn item {} (position {:#x}) {}", player->GetName(), identity.IdentityID, itemLowGUID,
            equipPosition, migrateResult == EQUIP_ERR_OK ? std::string("moved to its equipment slot") : (migrateResult == EQUIP_ERR_ITEM_NOT_FOUND ? (isHeld == true ?
            std::string("is in a carried inventory that is not selected: kept until it is in the selected one") : std::string("is not in the bags (its set may still "
            "wait to be adopted): kept")) : fmt::format("left where it is ({})", uint32(migrateResult))));
        if (migrateResult == EQUIP_ERR_OK)
            isMoved = true;
        if (migrateResult == EQUIP_ERR_ITEM_NOT_FOUND)
            ++legacyIter;
        else
            legacyIter = identity.LegacyEquipmentRows.erase(legacyIter);
    }
    if (identity.LegacyEquipmentRows.empty() == true)
        identity.IsLegacyEquipmentDeletePending = true;
    return isMoved;
}

void ROWOWMod::MailWornItem(Player* player, uint8 slot)
{
    // In one transaction: out of the world equipment's and the inventory's rows, into a mail.  Whenever the server stops it's in one place
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    Item* item = player->RemoveWorldEquipmentItem(ROWOW_MAP_WORLD, slot, trans);
    if (item == nullptr)
        return;
    if (item->GetState() == ITEM_UNCHANGED)
        item->FSetState(ITEM_CHANGED); // Its item_instance row as it is now
    item->SaveToDB(trans);
    std::string itemName = item->GetTemplate()->Name1;
    LOG_INFO("module.ROWOW", "MailWornItem: {}'s worn item {} (entry {}) came off with no room in the bags, sent by mail", player->GetName(),
        item->GetGUID().GetCounter(), item->GetEntry());
    MailDraft draft("Ragnarok Online", "Your bags had no room for this when it came off, so it was sent to you here.");
    draft.AddItem(item);
    // T1369 (the owner, 2026-12-23: "10 years"): the core's life of a letter with the character's own gear, in place of the 30 days of a system mail
    draft.SendMailTo(trans, MailReceiver(player), MailSender(MAIL_NORMAL, 0, MAIL_STATIONERY_GM), MAIL_CHECK_MASK_NONE, 0, MW_KEPT_MAIL_LIFE_DAYS);
    CharacterDatabase.CommitTransaction(trans);
    ChatHandler(player->GetSession()).SendSysMessage(fmt::format("Your {} came off and was sent to you by mail: there was no room in your bags.", itemName));
}

InventoryResult ROWOWMod::MoveWornItemOff(Player* player, uint8 slot, bool isAsked, uint8 bag, uint8 bagSlot)
{
    // The one destination rule for an item coming off: a place in the bags (the one asked, else anywhere: the selected inventory, then the overflow
    // order), else (only when it's forced) the mail.  MW-DEV chunk W3b (D587): asked only while the gear is wearable; forced (a job change, an equip
    // that displaced it) always tries the bags first (the bags no longer change with a form or a page)
    if (player->GetWorldEquipmentItem(ROWOW_MAP_WORLD, slot) == nullptr)
        return EQUIP_ERR_OK;
    if (isAsked == false || IsROGearWearable(player) == true)
    {
        InventoryResult result = player->TakeOffWorldEquipmentItem(ROWOW_MAP_WORLD, slot, bag, bagSlot);
        if (result == EQUIP_ERR_OK || isAsked == true)
            return result;
        if (bag != NULL_BAG && player->TakeOffWorldEquipmentItem(ROWOW_MAP_WORLD, slot) == EQUIP_ERR_OK)
            return EQUIP_ERR_OK;
    }
    else if (isAsked == true)
        return EQUIP_ERR_CANT_DO_RIGHT_NOW;
    MailWornItem(player, slot);
    return EQUIP_ERR_OK;
}

void ROWOWMod::RunWornItemScripts(Player* player, Item* item, bool isEquip)
{
    // The item's EquipScript or UnEquipScript, then its cards'
    ROWOWItem const* roItem = GetROItem(item);
    if (roItem == nullptr)
        return;
    RunItemScript(player, isEquip == true ? roItem->EquipScript.get() : roItem->UnEquipScript.get(), item);
    for (uint8 slot = 0; slot < ROWOW_MAX_SLOTS; slot++)
    {
        auto cardTemplateIDIter = ItemTemplateIDsByItemID.find(GetItemCard(item, slot));
        auto cardIter = cardTemplateIDIter != ItemTemplateIDsByItemID.end() ? ItemsByItemTemplateID.find(cardTemplateIDIter->second) : ItemsByItemTemplateID.end();
        if (cardIter != ItemsByItemTemplateID.end())
            RunItemScript(player, isEquip == true ? cardIter->second.EquipScript.get() : cardIter->second.UnEquipScript.get(), item);
    }
}

uint32 ROWOWMod::GetWornEquipPositionOfSlot(ROWOWIdentity const& identity, uint8 slot) const
{
    for (auto const& itemGUIDByEquipPosition : identity.ItemGUIDsByEquipPosition)
        if (GetWornSlot(itemGUIDByEquipPosition.first) == slot)
            return itemGUIDByEquipPosition.first;
    return 0;
}

uint32 ROWOWMod::GetWornItemCount(Player* player, uint32 itemTemplateID) const
{
    uint32 count = 0;
    // MW-DEV4 chunk R8b-3 (R8b-PLAN 3.5): from the class's equipment, by the index
    if (IsWornIndexFromClass() == true)
    {
        if (ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity"))
            for (auto const& itemGUIDByEquipPosition : identity->ItemGUIDsByEquipPosition)
                if (Item* item = GetWornItem(player, itemGUIDByEquipPosition.second); item != nullptr && item->GetEntry() == itemTemplateID)
                    count += item->GetCount();
        return count;
    }
    for (uint8 slot = 0; slot < ROWOW_WORN_SLOT_COUNT; slot++)
        if (Item* item = player->GetWorldEquipmentItem(ROWOW_MAP_WORLD, slot))
            if (item->GetEntry() == itemTemplateID)
                count += item->GetCount();
    return count;
}

uint32 ROWOWMod::GetCarriedROItemCount(Player* player, uint32 itemTemplateID, bool isTradeSkipped) const
{
    // MW-DEV4 chunk R8b-3 (review M3): the core's GetItemCount counts stock slots 0-18 too, which the class's equipment index (GetWornItemCount) has
    if (IsWornIndexFromClass() == false)
        return player->GetItemCount(itemTemplateID);
    uint32 count = 0;
    for (Item* item : GetCarriedItems(player))
        if (item->GetEntry() == itemTemplateID && (isTradeSkipped == false || item->IsInTrade() == false))
            count += item->GetCount();
    return count;
}

void ROWOWMod::DestroyWornItemCount(Player* player, uint32 itemTemplateID, uint32 count)
{
    // What's worn of a kind, used up (a script's delitem past what the bags hold): each taken off in place through the unequip path, then destroyed
    ROWOWIdentity* identity = GetIdentity(player);
    std::vector<uint32> equipPositions;
    for (auto const& itemGUIDByEquipPosition : identity->ItemGUIDsByEquipPosition)
        equipPositions.push_back(itemGUIDByEquipPosition.first);
    for (uint32 equipPosition : equipPositions)
    {
        if (count == 0)
            break;
        // MW-DEV4 chunk R8b-3 (R8b-PLAN 3.5): the class's equipment by the index; worn ammunition (a class container item) is used up by the core
        Item* item = IsWornIndexFromClass() == true ? GetIdentityEquippedItem(player, equipPosition) :
            player->GetWorldEquipmentItem(ROWOW_MAP_WORLD, GetWornSlot(equipPosition));
        if (item == nullptr || item->GetEntry() != itemTemplateID)
            continue;
        uint32 itemCount = std::min(count, item->GetCount());
        count -= itemCount;
        if (IsWornIndexFromClass() == true && item->IsEquipped() == false)
        {
            player->ConsumeClassContainerItemInEffect(ROWOW_EQUIP_GROUP_AMMO, itemCount);
            UpdateWornIndexFromClass(player, *identity);
            continue;
        }
        if (itemCount == item->GetCount())
            PCUnequipItem(player, equipPosition, 1 | ROWOW_UNEQUIP_IN_PLACE);
        player->DestroyItemCount(item, itemCount, true);
    }
}

bool ROWOWMod::TopUpWornAmmo(Player* player, Item* ammo)
{
    // Ammo of the worn stack's kind joins it, up to a full stack (D6): from the item given, or from the bags.  True when any did.  MW-DEV4 chunk R8b-3
    // (R8a-5 W6): not for the class's equipment: the worn stack is a class container item the module never writes; the core's same-entry drop tops
    // it up (WearClassEquipmentItem), and no top-up from the bags (WoW's ammo is not refilled either)
    if (IsWornIndexFromClass() == true)
        return false;
    Item* wornAmmo = GetIdentityEquippedItem(player, ROWOW_EQUIP_POSITION_AMMO);
    if (wornAmmo == nullptr)
        return false;
    uint32 maxCount = wornAmmo->GetMaxStackCount();
    bool isTopped = false;
    auto topUpFrom = [&](Item* source)
    {
        if (source == nullptr || source == wornAmmo || source->GetEntry() != wornAmmo->GetEntry() || wornAmmo->GetCount() >= maxCount)
            return;
        uint32 count = std::min(source->GetCount(), maxCount - wornAmmo->GetCount());
        if (count == 0)
            return;
        wornAmmo->SetCount(wornAmmo->GetCount() + count);
        wornAmmo->SetState(ITEM_CHANGED, player);
        player->DestroyItemCount(source, count, true);
        isTopped = true;
    };
    if (ammo != nullptr)
    {
        topUpFrom(ammo);
        return isTopped;
    }
    // MW-DEV chunk W3b (research 19 X6): every carried inventory, the selected one first (GetCarriedItems); each take is by the object found
    for (Item* item : GetCarriedItems(player))
    {
        if (wornAmmo->GetCount() >= maxCount)
            break;
        topUpFrom(item);
    }
    return isTopped;
}
