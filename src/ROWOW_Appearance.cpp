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

// MW-DEV4 chunk 66g-1 (66g-PLAN 2.1; 66e design E4, E8, E15, D706, D801, D807): world 1's (Midgard) appearance handler on the core's 66c registry, so
// Ragnarok items are learned (the core's binding sites, the store test and the first-login pass) and listed by .appearance list.  Rule G3: an RO item is
// a look of Midgard only (this handler answers only Midgard-world items, and the core's stock handler refuses every Midgard-world item, Q-L6).
//
// MW-DEV4 66g-2 (66g2-PLAN 1; G7 server half): of the four virtuals 66g-1 left at the core's defaults, IsLookOfferedTo and OnAppliedLooksChanged are
// answered here; GetPreviewValue (0: the client uses Item.dbc) and BuildPreviewBody (nothing: "Shown when you are in Midgard", D815 step 3) keep the
// defaults on purpose (E19; a sprite builder is a later row).  The applied and hidden slots are drawn on the sprite by ROWOW_Illusion.cpp, read by
// IsLookHidden (ROWOW_Identity.cpp, which retires HiddenLookMask) and the 18.16 snapshot (ROWOW_LookSnapshot.cpp, source 1)
//
// Slots (E8): the stock EQUIPMENT_SLOT_* R8b wears RO gear in (ROWOW_WorldEquipment.cpp's slot table, GetROEquipGroupOfLocations): upper headgear
// Head 0, middle Neck 1, lower Shoulders 2, garment Back 14, weapon Main Hand 15, shield Off Hand 16.
//
// Threads: every answer is a lookup over the RO item rows (ItemsByItemTemplateID, LoadStatusData) and the item looks (ItemVisualsByItemID,
// LoadIllusionData), both loaded once in OnWorldDataLoaded (OnStartup before ROWOW (b)) before any session exists and only read after (no lock).  Registered from OnAfterConfigLoad,
// before those loads: nothing asks a handler before a player loads.  IsLookOfferedTo and OnAppliedLooksChanged also read the player: its own thread

#include "Item.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "MWAppearance.h"
#include "MWWorlds.h"
#include "Player.h"

#include "ROWOW.h"

namespace
{
    constexpr uint32 ROWOWLookSlotMask = (1u << EQUIPMENT_SLOT_HEAD) | (1u << EQUIPMENT_SLOT_NECK) | (1u << EQUIPMENT_SLOT_SHOULDERS) |
        (1u << EQUIPMENT_SLOT_BACK) | (1u << EQUIPMENT_SLOT_MAINHAND) | (1u << EQUIPMENT_SLOT_OFFHAND);
    constexpr uint32 ROWOWHeadLookSlotMask = (1u << EQUIPMENT_SLOT_HEAD) | (1u << EQUIPMENT_SLOT_NECK) | (1u << EQUIPMENT_SLOT_SHOULDERS);

    // Every head position, normal and costume: each one an item has is a slot it is offered in (D706 as amended: every covered slot), by R8b's table
    constexpr uint32 ROWOWHeadPositions[] =
    {
        ROWOW_EQUIP_POSITION_HEAD_TOP, ROWOW_EQUIP_POSITION_COSTUME_HEAD_TOP, ROWOW_EQUIP_POSITION_HEAD_MID, ROWOW_EQUIP_POSITION_COSTUME_HEAD_MID,
        ROWOW_EQUIP_POSITION_HEAD_LOW, ROWOW_EQUIP_POSITION_COSTUME_HEAD_LOW,
    };

    class ROWOWAppearanceHandler : public MWAppearanceHandler
    {
    public:
        char const* GetName() const override { return "mod-rowow Midgard"; }

        uint32 GetSlotMask() const override { return ROWOWLookSlotMask; }

        uint32 GetItemSlotMask(ItemTemplate const* proto) const override
        {
            ROWOWItem const* roItem = GetLookROItem(proto);
            if (roItem == nullptr)
                return 0;
            uint32 mask = 0;
            auto visualIter = ROWOW->ItemVisualsByItemID.find(proto->ItemId);
            if (visualIter != ROWOW->ItemVisualsByItemID.end())
            {
                // A headgear or garment is a look only with a drawn look (its view's aura); the slots are its RO positions' (a costume piece's too)
                uint8 const visualType = visualIter->second.VisualType;
                if (visualType >= ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_TOP && visualType <= ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_LOW)
                    mask |= GetHeadSlotMask(roItem->Locations);
                else if (visualType == ROWOW_ITEM_VISUAL_TYPE_GARMENT
                    && (roItem->Locations & (ROWOW_EQUIP_POSITION_GARMENT | ROWOW_EQUIP_POSITION_COSTUME_GARMENT)) != 0)
                    mask |= GetSlotBitOfLocations(ROWOW_EQUIP_POSITION_GARMENT);
            }
            // D807: a weapon's look is its type's sprites (Main Hand only, a two-handed weapon too: the RO body draws the right hand's weapon); a type
            // no job has a sprite for (fist, instrument, whip, book) is no look.  A shield's look is its shield type (Off Hand)
            if (roItem->IsWeapon == true && (roItem->Locations & ROWOW_EQUIP_POSITION_HAND_R) != 0
                && ROWOWMod::GetWeaponSpriteLookKey(roItem->WeaponType) != 0)
                mask |= GetSlotBitOfLocations(ROWOW_EQUIP_POSITION_HAND_R);
            else if (roItem->IsArmor == true && (roItem->Locations & ROWOW_EQUIP_POSITION_HAND_L) != 0)
                mask |= GetSlotBitOfLocations(ROWOW_EQUIP_POSITION_HAND_L);
            return mask & ROWOWLookSlotMask;
        }

        // E4: same key in a slot, same draw.  The one rule is ROWOWMod::GetMidgardLookKey (ROWOW_LookSnapshot.cpp), shared with 18.16's Midgard look
        // snapshot: headgear and garment (VisualType << 24) | ViewID, weapon its type's sprite list (GetWeaponSpriteLookKey), shield (5 << 24) | the
        // shield type GetIllusionDisplayIDForPlayer draws
        uint32 GetLookKey(ItemTemplate const* proto, uint8 slot) const override
        {
            return ROWOW->GetMidgardLookKey(proto, slot);
        }

        // D706: a headgear offered in several head slots draws over the others when applied in one of them
        uint32 GetCoveredSlotMask(ItemTemplate const* proto, uint8 slot) const override
        {
            if (slot >= MW_APPEARANCE_SLOTS || ((1u << slot) & ROWOWHeadLookSlotMask) == 0)
                return 0;
            return GetItemSlotMask(proto) & ROWOWHeadLookSlotMask & ~(1u << slot);
        }

        // D801 (Integrator U1, 2026-12-15): learned at store only when it can't be passed on at all: NoTrade AND NoMail AND NoAuction (itemdb_isrestricted:
        // the item's own flag or a compounded card's), so one piece gives the look to one character.  Everything else (costume pieces too) is learned by
        // consuming (66d): RO never binds an item
        bool IsUntradable(Item const* item) const override
        {
            if (item == nullptr || GetLookROItem(item->GetTemplate()) == nullptr)
                return false;
            return ROWOW->ItemDBIsRestricted(item, &ROWOWItem::IsNoTrade) == true && ROWOW->ItemDBIsRestricted(item, &ROWOWItem::IsNoMail) == true &&
                ROWOW->ItemDBIsRestricted(item, &ROWOWItem::IsNoAuction) == true;
        }

        // MW-DEV4 66g-2 (D807, Q21, Q6): a weapon look only where the Midgard job sprite draws its type, a shield look only for a job that holds shields;
        // with no RO job yet, yes.  Asked by the apply, the outfit use and the list (66e-2); memory only
        bool IsLookOfferedTo(Player const* player, ItemTemplate const* proto, uint8 slot) const override
        {
            return ROWOW->IsMidgardLookOfferedTo(player, proto, slot);
        }

        // MW-DEV4 66g-2 (66e design 6.3, E17): while an RO illusion is on, the sprite redrawn from the applied rows now (any cause: apply, outfit, GM).
        // Memory only: RefreshIllusionDisplay writes no database and makes no class switch (its hidden dummy auras and SetDisplayId are memory); the
        // 18.16 snapshot is written at the next save, logout or trip off the RO world, never here
        void OnAppliedLooksChanged(Player* player, uint32 /*changedSlots*/, uint8 /*cause*/) override
        {
            // MW-DEV4 T1284: and while the sprite's look is kept under another world's identity (GetKeptLookIllusion), its headgear following the rows too
            if (player != nullptr && (ROWOW->GetActiveIllusion(player) != nullptr || ROWOW->GetKeptLookIllusion(player) != nullptr))
                ROWOW->RefreshIllusionDisplay(player);
        }

        char const* GetSlotName(uint8 slot) const override
        {
            switch (slot)
            {
                case EQUIPMENT_SLOT_HEAD:       return "Upper Headgear";
                case EQUIPMENT_SLOT_NECK:       return "Middle Headgear";
                case EQUIPMENT_SLOT_SHOULDERS:  return "Lower Headgear";
                case EQUIPMENT_SLOT_BACK:       return "Garment";
                case EQUIPMENT_SLOT_MAINHAND:   return "Weapon";
                case EQUIPMENT_SLOT_OFFHAND:    return "Shield";
                default:                        return nullptr;
            }
        }

    private:
        // Rule G3 (D806): only a Midgard-world template with an RO item row; a WoW, EQ or CoH item is never a Midgard look
        static ROWOWItem const* GetLookROItem(ItemTemplate const* proto)
        {
            if (proto == nullptr || proto->World != MW_WORLD_MIDGARD)
                return nullptr;
            return ROWOW->GetROItemByItemTemplateID(proto->ItemId);
        }

        // R8b's slot table: the stock slot (group) of one position
        static uint32 GetSlotBitOfLocations(uint32 position)
        {
            uint8 const group = ROWOWMod::GetROEquipGroupOfLocations(position);
            return group < MW_APPEARANCE_SLOTS ? (1u << group) : 0;
        }

        static uint32 GetHeadSlotMask(uint32 locations)
        {
            uint32 mask = 0;
            for (uint32 position : ROWOWHeadPositions)
                if ((locations & position) != 0)
                    mask |= GetSlotBitOfLocations(position);
            return mask & ROWOWHeadLookSlotMask;
        }
    };

    ROWOWAppearanceHandler AppearanceHandler;
}

void ROWOWMod::RegisterAppearanceHandler()
{
    // Startup (OnAfterConfigLoad, not on a reload), only when the module is on: without it world 1 has no transmog (66e design 5.2)
    MWAppearance::RegisterHandler(MW_WORLD_MIDGARD, &AppearanceHandler);
}
