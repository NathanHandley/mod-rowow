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
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "MWAppearance.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "QueryResult.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "WorldPacket.h"

#include "ROWOW.h"

using namespace std;

// RO illusions: the job sprite displays (by weapon and shield held) and the head and headgear auras of a player transformed into an RO job

namespace
{
    // The weapon sprite types (the converter's RoPlayerWeaponSprite IDs) shown for each RO weapon type, the first one the job has.  The
    // classic sprites have none for instruments, whips and books
    std::vector<uint32> const WeaponSpriteTypeIDsByWeaponType[ROWOW_WEAPON_TYPE_MAX] =
    {
        { }, { 1, 2 }, { 2, 1 }, { 3, 2 }, { 4, 5 }, { 5, 4 }, { 6, 7 }, { 7, 6 }, { 8 }, { 8 }, { 9 }, { 10 }, { 12, 11 }, { }, { }, { },
        { 11, 12 }, { 13 }, { 14 }, { 16 }, { 15 }, { 14 }, { 17 }, { 9 },
    };
}

uint32 ROWOWMod::GetWeaponSpriteLookKey(uint8 weaponType)
{
    // One byte per choice, first choice highest (the lists hold at most two; three fit, a fourth would not count)
    if (weaponType >= ROWOW_WEAPON_TYPE_MAX)
        return 0;
    uint32 key = 0;
    std::vector<uint32> const& spriteTypeIDs = WeaponSpriteTypeIDsByWeaponType[weaponType];
    for (size_t i = 0; i < spriteTypeIDs.size() && i < 3; i++)
        key |= (spriteTypeIDs[i] & 0xFF) << (16 - 8 * i);
    return key;
}

uint32 ROWOWMod::GetIllusionWeaponSpriteTypeID(ROWOWIllusion const& illusion, uint8 weaponType)
{
    // MW-DEV4 66g-2: the search GetIllusionDisplayIDForPlayer makes (the type's sprites in order, the first this job draws), shared with
    // IsMidgardLookOfferedTo so a weapon look is offered exactly where it is drawn (D807, Q21)
    if (weaponType >= ROWOW_WEAPON_TYPE_MAX)
        return 0;
    for (uint32 weaponSpriteTypeID : WeaponSpriteTypeIDsByWeaponType[weaponType])
        if (illusion.DisplayIDsByKey.find(ROWOWIllusion::GetIllusionDisplayKey(weaponSpriteTypeID, 0)) != illusion.DisplayIDsByKey.end())
            return weaponSpriteTypeID;
    return 0;
}

bool ROWOWMod::IsMidgardLookOfferedTo(Player const* player, ItemTemplate const* proto, uint8 slot) const
{
    // MW-DEV4 66g-2 (66g2-PLAN 1; D807, Q21; research 20: "a job without a sprite for the type is not offered it"): headgear and garment always.  The
    // weapon and shield by the illusion of the job sprite the character shows in Midgard (the picked sprite job, else the job of the identity in use),
    // on foot, in its RO gender: GetIdentityLookIllusionSpellID's choice.  Memory only (the handler's contract): the identity as loaded, never
    // GetIdentity (which loads one on a first call); not loaded, or no job yet: offered (Q6: the draw falls back, and a character with no Ragnarok
    // character yet keeps the whole tab)
    if (slot != EQUIPMENT_SLOT_MAINHAND && slot != EQUIPMENT_SLOT_OFFHAND)
        return true;
    ROWOWIdentity const* identity = player != nullptr ? player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") : nullptr;
    if (identity == nullptr || identity->IsLoaded == false || identity->AreRowsLoaded == false)
        return true;
    uint32 const illusionSpellID = GetIdentityLookIllusionSpellID(player, GetIdentityLookJob(player, *identity), false);
    auto illusionIter = IllusionsBySpellID.find(illusionSpellID);
    if (illusionSpellID == 0 || illusionIter == IllusionsBySpellID.end())
        return true;
    ROWOWIllusion const& illusion = illusionIter->second;
    // The shield: any type draws on a job that holds shields (the draw falls back among the four, GetIllusionDisplayIDForPlayer)
    if (slot == EQUIPMENT_SLOT_OFFHAND)
        return illusion.ShieldTypeIDs.empty() == false;
    ROWOWItem const* roItem = proto != nullptr ? GetROItemByItemTemplateID(proto->ItemId) : nullptr;
    return roItem != nullptr && roItem->IsWeapon == true && GetIllusionWeaponSpriteTypeID(illusion, roItem->WeaponType) != 0;
}

void ROWOWMod::LoadIllusionData()
{
    IllusionsBySpellID.clear();
    IllusionSpellIDsByJobKey.clear();
    ItemVisualsByItemID.clear();
    HeadSpellIDsByKey.clear();
    HeadSpellIDs.clear();
    OptionLookSpellIDsByKey.clear();
    OptionLookSpellIDs.clear();
    GarmentSpellIDsByKey.clear();
    GarmentSpellIDs.clear();
    HatEffectSpellIDsByName.clear();
    HatEffectSpellIDs.clear();
    ScriptLookSoundIDsByName.clear();
    if (IsEnabled == false)
        return;

    // The converter creates these tables, so they may not exist yet on a server that hasn't had the ROWOW SQL applied
    QueryResult tableResult = WorldDatabase.Query("SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name IN ('mod_rowow_illusion', 'mod_rowow_illusion_display', 'mod_rowow_item_visual')");
    if (!tableResult || tableResult->Fetch()[0].Get<uint64>() < 3)
    {
        LOG_INFO("module.ROWOW", "ROWOWMod::LoadIllusionData found no RO illusion tables, so RO illusions show without weapons or headgear");
        return;
    }
    if (QueryResult result = WorldDatabase.Query("SELECT `SpellID`, `FormCreatureTemplateID`, `IsMale`, `JobKey` FROM `mod_rowow_illusion`"))
    {
        do
        {
            Field* fields = result->Fetch();
            ROWOWIllusion illusion;
            illusion.SpellID = fields[0].Get<uint32>();
            illusion.FormCreatureTemplateID = fields[1].Get<uint32>();
            illusion.IsMale = fields[2].Get<uint8>() != 0;
            std::string jobKey = fields[3].Get<std::string>();
            illusion.IsRiding = jobKey.size() > 7 && jobKey.compare(jobKey.size() - 7, 7, "_riding") == 0;
            IllusionsBySpellID[illusion.SpellID] = illusion;
            IllusionSpellIDsByJobKey[GetIllusionJobKey(jobKey, illusion.IsMale)] = illusion.SpellID;
        } while (result->NextRow());
    }
    if (QueryResult result = WorldDatabase.Query("SELECT `SpellID`, `WeaponTypeID`, `ShieldTypeID`, `DisplayID` FROM `mod_rowow_illusion_display`"))
    {
        do
        {
            Field* fields = result->Fetch();
            auto illusionIter = IllusionsBySpellID.find(fields[0].Get<uint32>());
            if (illusionIter == IllusionsBySpellID.end())
                continue;
            uint32 shieldTypeID = fields[2].Get<uint32>();
            illusionIter->second.DisplayIDsByKey[ROWOWIllusion::GetIllusionDisplayKey(fields[1].Get<uint32>(), shieldTypeID)] = fields[3].Get<uint32>();
            if (shieldTypeID != 0)
                illusionIter->second.ShieldTypeIDs.insert(shieldTypeID);
        } while (result->NextRow());
    }
    QueryResult weaponTableResult = WorldDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = 'mod_rowow_illusion_weapon'");
    if (weaponTableResult)
    {
        if (QueryResult result = WorldDatabase.Query("SELECT `SpellID`, `ItemSubclass`, `WeaponTypeID` FROM `mod_rowow_illusion_weapon`"))
        {
            do
            {
                Field* fields = result->Fetch();
                auto illusionIter = IllusionsBySpellID.find(fields[0].Get<uint32>());
                if (illusionIter != IllusionsBySpellID.end())
                    illusionIter->second.WeaponTypeIDsByItemSubclass[fields[1].Get<uint8>()] = fields[2].Get<uint32>();
            } while (result->NextRow());
        }
    }
    if (QueryResult result = WorldDatabase.Query("SELECT `ItemTemplateID`, `VisualType`, `ViewID`, `VisualSpellID` FROM `mod_rowow_item_visual`"))
    {
        do
        {
            Field* fields = result->Fetch();
            ROWOWItemVisual itemVisual;
            itemVisual.VisualType = fields[1].Get<uint8>();
            itemVisual.ViewID = fields[2].Get<uint32>();
            itemVisual.VisualSpellID = fields[3].Get<uint32>();
            ItemVisualsByItemID[fields[0].Get<uint32>()] = itemVisual;
        } while (result->NextRow());
    }
    QueryResult headgearTableResult = WorldDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = 'mod_rowow_headgear'");
    if (headgearTableResult)
    {
        if (QueryResult result = WorldDatabase.Query("SELECT `ViewID`, `VisualType`, `IsMale`, `SpellID` FROM `mod_rowow_headgear`"))
        {
            do
            {
                Field* fields = result->Fetch();
                uint32 spellID = fields[3].Get<uint32>();
                HeadgearSpellIDsByKey[GetHeadgearKey(fields[0].Get<uint32>(), fields[1].Get<uint8>(), fields[2].Get<uint8>() != 0)] = spellID;
                HeadgearSpellIDs.insert(spellID);
            } while (result->NextRow());
        }
    }
    QueryResult headTableResult = WorldDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = 'mod_rowow_head'");
    if (headTableResult)
    {
        if (QueryResult result = WorldDatabase.Query("SELECT `Style`, `Color`, `IsMale`, `SpellID` FROM `mod_rowow_head`"))
        {
            do
            {
                Field* fields = result->Fetch();
                uint32 spellID = fields[3].Get<uint32>();
                HeadSpellIDsByKey[GetHeadKey(fields[0].Get<uint32>(), fields[1].Get<uint32>(), fields[2].Get<uint8>() != 0)] = spellID;
                HeadSpellIDs.insert(spellID);
            } while (result->NextRow());
        }
    }
    ScriptLookSpellIDsByKey.clear();
    QueryResult scriptLookTableResult = WorldDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = 'mod_rowow_script_look'");
    if (scriptLookTableResult)
    {
        // The sounds' own IDs came later (R9.6, for map-wide sounds), so a table without them still loads
        QueryResult soundColumnResult = WorldDatabase.Query("SELECT 1 FROM information_schema.columns WHERE table_schema = DATABASE() AND table_name = 'mod_rowow_script_look' AND column_name = 'SoundEntryID'");
        if (QueryResult result = WorldDatabase.Query(soundColumnResult ? "SELECT `Kind`, `Name`, `SpellID`, `SoundEntryID` FROM `mod_rowow_script_look`"
            : "SELECT `Kind`, `Name`, `SpellID`, 0 FROM `mod_rowow_script_look`"))
        {
            do
            {
                Field* fields = result->Fetch();
                uint8 kind = fields[0].Get<uint8>();
                std::string name = fields[1].Get<std::string>();
                ScriptLookSpellIDsByKey[GetScriptLookKey(kind, name)] = fields[2].Get<uint32>();
                if (kind == ROWOW_SCRIPT_LOOK_SOUND && fields[3].Get<uint32>() != 0)
                    ScriptLookSoundIDsByName[name] = fields[3].Get<uint32>();
            } while (result->NextRow());
        }
    }
    QueryResult garmentTableResult = WorldDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = 'mod_rowow_garment'");
    if (garmentTableResult)
    {
        if (QueryResult result = WorldDatabase.Query("SELECT `ViewID`, `IsMale`, `SpellID` FROM `mod_rowow_garment`"))
        {
            do
            {
                Field* fields = result->Fetch();
                uint32 spellID = fields[2].Get<uint32>();
                GarmentSpellIDsByKey[GetGarmentKey(fields[0].Get<uint32>(), fields[1].Get<uint8>() != 0)] = spellID;
                GarmentSpellIDs.insert(spellID);
            } while (result->NextRow());
        }
    }
    QueryResult hatEffectTableResult = WorldDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = 'mod_rowow_hat_effect'");
    if (hatEffectTableResult)
    {
        if (QueryResult result = WorldDatabase.Query("SELECT `Name`, `SpellID` FROM `mod_rowow_hat_effect`"))
        {
            do
            {
                Field* fields = result->Fetch();
                uint32 spellID = fields[1].Get<uint32>();
                HatEffectSpellIDsByName[fields[0].Get<std::string>()] = spellID;
                HatEffectSpellIDs.insert(spellID);
            } while (result->NextRow());
        }
    }
    QueryResult optionLookTableResult = WorldDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = 'mod_rowow_option_look'");
    if (optionLookTableResult)
    {
        if (QueryResult result = WorldDatabase.Query("SELECT `Kind`, `Look`, `SpellID` FROM `mod_rowow_option_look`"))
        {
            do
            {
                Field* fields = result->Fetch();
                uint32 spellID = fields[2].Get<uint32>();
                OptionLookSpellIDsByKey[GetOptionLookKey(fields[0].Get<uint8>(), fields[1].Get<uint32>())] = spellID;
                OptionLookSpellIDs.insert(spellID);
            } while (result->NextRow());
        }
    }
    LOG_INFO("module.ROWOW", "ROWOWMod::LoadIllusionData loaded {} RO illusions, {} item visuals, {} headgear auras, {} head auras, {} option look auras, {} script looks, "
        "{} garment auras and {} hat effect auras", IllusionsBySpellID.size(), ItemVisualsByItemID.size(), HeadgearSpellIDs.size(), HeadSpellIDs.size(), OptionLookSpellIDs.size(),
        ScriptLookSpellIDsByKey.size(), GarmentSpellIDs.size(), HatEffectSpellIDs.size());
}

ROWOWIllusion const* ROWOWMod::GetActiveIllusion(Player* player) const
{
    // The transform shown is the most recent one, which the core tracks by its spell
    uint32 transformSpellID = player->getTransForm();
    if (transformSpellID == 0)
        return nullptr;
    auto illusionIter = IllusionsBySpellID.find(transformSpellID);
    if (illusionIter == IllusionsBySpellID.end())
        return nullptr;
    return &illusionIter->second;
}

uint32 ROWOWMod::GetIllusionDisplayIDForPlayer(Player* player, ROWOWIllusion const& illusion) const
{
    // The weapon drawn while ready and attacking: in the RO form the RO weapon worn in the right hand, otherwise the main hand's, or with
    // none there the ranged slot's.  A weapon this job has no sprite for shows no weapon
    // MW-DEV4 T1316 B3: on an RO map before the form comes on (GetComingFormLookSpellID) the character still wears another world's weapon: none drawn
    bool isInROForm = IsInROForm(player);
    bool const isFormComing = isInROForm == false && IsROMap(player->GetMapId()) == true;
    uint32 weaponTypeID = 0;
    if (isInROForm == true)
    {
        // MW-DEV4 66g-2 (66g2-PLAN 2.3; D804, D805, Q20, Q21): world 1's weapon slot.  Hidden: no weapon drawn.  Applied: drawn only over a worn RO weapon,
        // as the applied item's type, falling back to the worn one's when this job has no sprite for it (the job changed since the apply)
        MWAppliedLook const weaponLook = player->GetAppliedLook(MW_WORLD_MIDGARD, EQUIPMENT_SLOT_MAINHAND);
        ROWOWItem const* roWeapon = GetROItem(GetIdentityEquippedItem(player, ROWOW_EQUIP_POSITION_HAND_R));
        if (weaponLook.hidden == false && roWeapon != nullptr && roWeapon->IsWeapon == true && roWeapon->WeaponType < ROWOW_WEAPON_TYPE_MAX)
        {
            ROWOWItem const* appliedWeapon = weaponLook.item != 0 ? GetROItemByItemTemplateID(weaponLook.item) : nullptr;
            if (appliedWeapon != nullptr && appliedWeapon->IsWeapon == true)
                weaponTypeID = GetIllusionWeaponSpriteTypeID(illusion, appliedWeapon->WeaponType);
            if (weaponTypeID == 0)
                weaponTypeID = GetIllusionWeaponSpriteTypeID(illusion, roWeapon->WeaponType);
        }
    }
    else if (isFormComing == false)
    {
        Item* weaponItem = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        if (weaponItem == nullptr || weaponItem->GetTemplate()->Class != ITEM_CLASS_WEAPON)
            weaponItem = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED);
        if (weaponItem != nullptr && weaponItem->GetTemplate()->Class == ITEM_CLASS_WEAPON)
        {
            auto weaponTypeIter = illusion.WeaponTypeIDsByItemSubclass.find(weaponItem->GetTemplate()->SubClass);
            if (weaponTypeIter != illusion.WeaponTypeIDsByItemSubclass.end())
                weaponTypeID = weaponTypeIter->second;
        }
    }

    // The shield drawn while ready: in the RO form the RO shield worn in the left hand, otherwise the off hand's.  An RO shield shows its
    // own type (guard, buckler, shield or mirror shield), and any other the plain shield, each falling back to the types this job has
    uint32 shieldTypeID = 0;
    Item* offHandItem = nullptr;
    bool isShield = false;
    uint32 appliedShieldItemID = 0;
    if (isInROForm == true)
    {
        offHandItem = GetIdentityEquippedItem(player, ROWOW_EQUIP_POSITION_HAND_L);
        ROWOWItem const* roOffHand = GetROItem(offHandItem);
        isShield = roOffHand != nullptr && roOffHand->IsArmor == true;
        // MW-DEV4 66g-2 (66g2-PLAN 2.3): world 1's shield slot.  Hidden: no shield drawn.  Applied (only over a worn RO shield, D805): its type first
        MWAppliedLook const shieldLook = player->GetAppliedLook(MW_WORLD_MIDGARD, EQUIPMENT_SLOT_OFFHAND);
        if (shieldLook.hidden == true)
            isShield = false;
        else if (isShield == true)
            appliedShieldItemID = shieldLook.item;
    }
    else if (isFormComing == false)
    {
        offHandItem = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
        isShield = offHandItem != nullptr && offHandItem->GetTemplate()->Class == ITEM_CLASS_ARMOR && offHandItem->GetTemplate()->SubClass == ITEM_SUBCLASS_ARMOR_SHIELD;
    }
    if (isShield == true && illusion.ShieldTypeIDs.empty() == false)
    {
        uint32 wantedShieldTypeID = ROWOW_RO_SHIELD_TYPE_SHIELD;
        for (uint32 shieldItemID : { appliedShieldItemID, offHandItem->GetEntry() })
        {
            auto itemVisualIter = shieldItemID != 0 ? ItemVisualsByItemID.find(shieldItemID) : ItemVisualsByItemID.end();
            if (itemVisualIter != ItemVisualsByItemID.end() && itemVisualIter->second.VisualType == ROWOW_ITEM_VISUAL_TYPE_SHIELD
                && itemVisualIter->second.ViewID >= ROWOW_RO_SHIELD_TYPE_GUARD && itemVisualIter->second.ViewID <= ROWOW_RO_SHIELD_TYPE_MIRROR_SHIELD)
            {
                wantedShieldTypeID = itemVisualIter->second.ViewID;
                break;
            }
        }
        uint32 candidateShieldTypeIDs[5] = { wantedShieldTypeID, ROWOW_RO_SHIELD_TYPE_SHIELD, ROWOW_RO_SHIELD_TYPE_GUARD, ROWOW_RO_SHIELD_TYPE_BUCKLER,
            ROWOW_RO_SHIELD_TYPE_MIRROR_SHIELD };
        for (uint32 candidateShieldTypeID : candidateShieldTypeIDs)
        {
            if (illusion.ShieldTypeIDs.find(candidateShieldTypeID) != illusion.ShieldTypeIDs.end())
            {
                shieldTypeID = candidateShieldTypeID;
                break;
            }
        }
    }

    // The display for the weapon and shield, falling back to holding nothing
    auto displayIter = illusion.DisplayIDsByKey.find(ROWOWIllusion::GetIllusionDisplayKey(weaponTypeID, shieldTypeID));
    if (displayIter != illusion.DisplayIDsByKey.end())
        return displayIter->second;
    displayIter = illusion.DisplayIDsByKey.find(ROWOWIllusion::GetIllusionDisplayKey(0, 0));
    if (displayIter != illusion.DisplayIDsByKey.end())
        return displayIter->second;
    return 0;
}

bool ROWOWMod::IsDruidFormSpell(SpellInfo const* spellInfo)
{
    if (spellInfo == nullptr || spellInfo->SpellFamilyName != SPELLFAMILY_DRUID)
        return false;
    bool isForm = false;
    for (uint8 effectIndex = 0; effectIndex < MAX_SPELL_EFFECTS; effectIndex++)
    {
        if (spellInfo->Effects[effectIndex].ApplyAuraName != SPELL_AURA_MOD_SHAPESHIFT)
            continue;
        int32 form = spellInfo->Effects[effectIndex].MiscValue;
        if (form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC)
            return false;
        isForm = true;
    }
    return isForm;
}

void ROWOWMod::UpdateDruidShiftCost(Player* player)
{
    // Kept to the form every update, whichever way it was entered or left (a passive isn't saved with the character).  Druids only: the client is
    // sent the modifier as class mask bits alone, which it would apply to another class's own spells
    if (DruidShiftCostSpellID == 0)
        return;
    bool isWanted = IsEnabled == true && player->getClass() == CLASS_DRUID && IsInROForm(player) == true;
    if (isWanted == player->HasAura(DruidShiftCostSpellID))
        return;
    if (isWanted == true)
        player->AddAura(DruidShiftCostSpellID, player);
    else
        player->RemoveAurasDueToSpell(DruidShiftCostSpellID);
}

void ROWOWMod::UpdateDruidForm(Player* player, uint32 diff)
{
    if (IsEnabled == false || player->IsAlive() == false || IsInROForm(player) == false)
        return;
    ROWOWIdentity* identity = GetIdentity(player);

    // The core gives a form its own attack speed, and the weapon's when it goes: the RO identity's attack delay is what it attacks at either way
    bool isInDruidForm = false;
    for (AuraEffect const* shapeshift : player->GetAuraEffectsByType(SPELL_AURA_MOD_SHAPESHIFT))
        isInDruidForm = isInDruidForm || IsDruidFormSpell(shapeshift->GetSpellInfo());
    if ((isInDruidForm == true || identity->WasInDruidForm == true) && identity->Status.AttackDelay > 0 && player->GetAttackTime(BASE_ATTACK) != uint32(identity->Status.AttackDelay))
        player->SetAttackTime(BASE_ATTACK, uint32(identity->Status.AttackDelay));
    identity->WasInDruidForm = isInDruidForm;

    // The core's regen is off in the RO form (SP is RO's), which would leave a Cat Form without energy and a Bear Form keeping its rage: as the
    // core's own, 10 energy a second, and while not fighting 2 rage lost every 2 seconds
    Powers power = player->getPowerType();
    if (power != POWER_ENERGY && power != POWER_RAGE)
        return;
    identity->DruidFormPowerTimer += diff;
    uint32 interval = power == POWER_ENERGY ? 1000 : 2000;
    if (identity->DruidFormPowerTimer < interval)
        return;
    identity->DruidFormPowerTimer = 0;
    if (power == POWER_ENERGY)
        player->ModifyPower(POWER_ENERGY, 10);
    else if (player->IsInCombat() == false && player->GetVictim() == nullptr) // Warcraft's combat (an RO melee by the character puts it there, 21AC-PROOF), or an RO victim
        player->ModifyPower(POWER_RAGE, -20); // Rage is kept tenfold
}

void ROWOWMod::RefreshIllusionDisplay(Player* player)
{
    if (IsEnabled == false || player == nullptr)
        return;
    ROWOWIllusion const* illusion = GetActiveIllusion(player);
    // MW-DEV4 T1284 (PLAN-T1284 K1): with another world's identity shown in Midgard the illusion is off, and its look auras are kept on under the override
    // (lookIllusion) for hiding viewers only (K3); the display set below stays the active illusion's alone, so the server's display is the override's
    ROWOWIllusion const* keptIllusion = illusion == nullptr ? GetKeptLookIllusion(player) : nullptr;
    ROWOWIllusion const* lookIllusion = illusion != nullptr ? illusion : keptIllusion;

    // A Druid form taken in the RO form (Midgard Worldwalker) shows as itself, with none of the sprite's head and wear on it
    uint32 druidFormDisplayID = 0;
    if (lookIllusion != nullptr && IsInROForm(player) == true)
    {
        for (AuraEffect const* shapeshift : player->GetAuraEffectsByType(SPELL_AURA_MOD_SHAPESHIFT))
        {
            if (IsDruidFormSpell(shapeshift->GetSpellInfo()) == false)
                continue;
            druidFormDisplayID = player->GetModelForForm(player->GetShapeshiftForm(), shapeshift->GetId());
            break;
        }
    }
    if (druidFormDisplayID != 0)
    {
        illusion = nullptr;
        keptIllusion = nullptr;
        lookIllusion = nullptr;
    }

    // MW-DEV4 T1284 (K2, K3): the kept look published.  When it starts or ends the look auras are already on the unit, so no aura packet would reach the
    // viewers that must drop or regain them: the five come off (every viewer is told) and go on again below (each viewer through CanPacketSend's filter),
    // with the subject set changed first.  A change of the sprite's display (its weapon) sends the body fields again, which hiding viewers get patched
    ROWOWWorldIdentityState* worldState = player->CustomData.Get<ROWOWWorldIdentityState>("ROWOWWorldIdentity");
    uint32 keptDisplayID = keptIllusion != nullptr && worldState != nullptr ? GetIllusionDisplayIDForPlayer(player, *keptIllusion) : 0;
    if (worldState != nullptr && worldState->KeptLookSpriteDisplayID != keptDisplayID)
    {
        bool isTransition = (worldState->KeptLookSpriteDisplayID != 0) != (keptDisplayID != 0);
        worldState->KeptLookSpriteDisplayID = keptDisplayID;
        if (isTransition == true)
        {
            SetKeptLookSubject(player, keptDisplayID != 0);
            RefreshIllusionHead(player, nullptr);
            RefreshIllusionHeadgear(player, nullptr);
            RefreshIllusionOptionLooks(player, nullptr);
            RefreshIllusionGarment(player, nullptr);
            RefreshIllusionHatEffects(player, nullptr);
        }
        player->ForceValuesUpdateAtIndex(UNIT_FIELD_DISPLAYID);
        player->ForceValuesUpdateAtIndex(UNIT_FIELD_NATIVEDISPLAYID);
        player->ForceValuesUpdateAtIndex(UNIT_FIELD_FLAGS_2);
        LOG_DEBUG("module.ROWOW", "kept look: {} ({}) sprite display {}{}", player->GetName(), player->GetGUID().GetCounter(), keptDisplayID,
            isTransition == true ? " (the look auras sent again)" : "");
    }

    RefreshIllusionHead(player, lookIllusion);
    RefreshIllusionHeadgear(player, lookIllusion);
    RefreshIllusionOptionLooks(player, lookIllusion);
    RefreshIllusionGarment(player, lookIllusion);
    RefreshIllusionHatEffects(player, lookIllusion);
    if (druidFormDisplayID != 0 && player->GetDisplayId() != druidFormDisplayID)
        player->SetDisplayId(druidFormDisplayID);
    if (illusion == nullptr)
        return;

    // The illusion's displays share one sprite model and differ in their weapon and shield textures, which the client swaps on the
    // sprite shown
    uint32 displayID = GetIllusionDisplayIDForPlayer(player, *illusion);
    if (displayID != 0 && player->GetDisplayId() != displayID)
        player->SetDisplayId(displayID);
}

// The headgear spots (bit 0 upper, 1 middle, 2 lower) the costume positions given cover
static uint8 GetCostumeHeadgearSpots(uint32 equipPositions)
{
    return ((equipPositions & ROWOW_EQUIP_POSITION_COSTUME_HEAD_TOP) != 0 ? 0x1 : 0) | ((equipPositions & ROWOW_EQUIP_POSITION_COSTUME_HEAD_MID) != 0 ? 0x2 : 0)
        | ((equipPositions & ROWOW_EQUIP_POSITION_COSTUME_HEAD_LOW) != 0 ? 0x4 : 0);
}

void ROWOWMod::RefreshIllusionHeadgear(Player* player, ROWOWIllusion const* illusion)
{
    if (HeadgearSpellIDs.empty() == true)
        return;

    // The headgear auras wanted: one for each headgear worn, while in an RO illusion.  The RO form shows its RO headgear (upper, middle
    // and lower, a costume over the one in its spot, and one covering several spots shown once, as its own spot), and otherwise the RO headgear
    // worn in the head, neck and shoulder slots (the head unless the helm is hidden), each in its own visual's spot
    uint32 wantedSpellIDs[3] = { 0, 0, 0 };
    if (illusion != nullptr && IsInROForm(player) == true)
    {
        ROWOWIdentity* identity = GetIdentity(player);
        // The costumes are kept apart and then shown over every spot they cover (rAthena's pc_equipitem: a costume sets the look of each
        // spot it covers, the lower spots of one covering several to none), so the normal headgear under any of their spots doesn't show
        uint32 costumeSpellIDs[3] = { 0, 0, 0 };
        uint8 costumeSpots = 0;
        bool isNoCostume = HasMapFlag(player, "nocostume"); // A map that shows no costumes (rAthena's mapflag nocostume)
        for (bool isCostume : { false, true })
        {
            for (auto const& itemGUIDByEquipPosition : identity->ItemGUIDsByEquipPosition)
            {
                uint32 headgearPositions = isCostume == true ? (ROWOW_EQUIP_POSITION_COSTUME_HEAD_TOP | ROWOW_EQUIP_POSITION_COSTUME_HEAD_MID | ROWOW_EQUIP_POSITION_COSTUME_HEAD_LOW)
                    : (ROWOW_EQUIP_POSITION_HEAD_TOP | ROWOW_EQUIP_POSITION_HEAD_MID | ROWOW_EQUIP_POSITION_HEAD_LOW);
                if ((itemGUIDByEquipPosition.first & headgearPositions) == 0 || IsLookHidden(player, itemGUIDByEquipPosition.first) == true)
                    continue;
                if (isCostume == true && isNoCostume == true)
                    continue;
                Item* item = GetWornItem(player, itemGUIDByEquipPosition.second);
                if (item == nullptr)
                    continue;
                if (isCostume == true)
                    costumeSpots |= GetCostumeHeadgearSpots(itemGUIDByEquipPosition.first);
                auto itemVisualIter = ItemVisualsByItemID.find(item->GetEntry());
                if (itemVisualIter == ItemVisualsByItemID.end() || itemVisualIter->second.VisualType < ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_TOP
                    || itemVisualIter->second.VisualType > ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_LOW)
                    continue;
                auto spellIter = HeadgearSpellIDsByKey.find(GetHeadgearKey(itemVisualIter->second.ViewID, itemVisualIter->second.VisualType, illusion->IsMale));
                if (spellIter == HeadgearSpellIDsByKey.end())
                    continue;
                uint8 spotIndex = itemVisualIter->second.VisualType - ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_TOP;
                if (isCostume == true)
                {
                    costumeSpellIDs[spotIndex] = spellIter->second;
                    costumeSpots |= 1 << spotIndex;
                }
                else
                    wantedSpellIDs[spotIndex] = spellIter->second;
            }
        }
        for (uint8 i = 0; i < 3; ++i)
            if ((costumeSpots & (1 << i)) != 0)
                wantedSpellIDs[i] = costumeSpellIDs[i];

        // MW-DEV4 66g-2 (66g2-PLAN 2.1; 66e design 6.4; D706, D713, D804): then world 1's applied looks, over the worn items and costumes (not on a
        // nocostume map).  Each sets its slot and every head slot it covers, as a costume does: its aura at its own visual's spot, every other spot it
        // writes none.  The slots are Head 0, Neck 1 and Shoulders 2, the spots' own order
        MWAppearanceHandler const* midgardHandler = MWAppearance::GetHandler(MW_WORLD_MIDGARD);
        for (uint8 lookSlot = EQUIPMENT_SLOT_HEAD; lookSlot <= EQUIPMENT_SLOT_SHOULDERS && isNoCostume == false; ++lookSlot)
        {
            MWAppliedLook const look = player->GetAppliedLook(MW_WORLD_MIDGARD, lookSlot);
            if (look.hidden == true || look.item == 0)
                continue;
            auto itemVisualIter = ItemVisualsByItemID.find(look.item);
            if (itemVisualIter == ItemVisualsByItemID.end() || itemVisualIter->second.VisualType < ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_TOP
                || itemVisualIter->second.VisualType > ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_LOW)
                continue;
            uint8 const spotIndex = itemVisualIter->second.VisualType - ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_TOP;
            uint32 writtenSpots = (1u << lookSlot) | (1u << spotIndex);
            if (midgardHandler != nullptr)
                writtenSpots |= midgardHandler->GetCoveredSlotMask(sObjectMgr->GetItemTemplate(look.item), lookSlot);
            for (uint8 i = 0; i < 3; ++i)
                if ((writtenSpots & (1u << i)) != 0)
                    wantedSpellIDs[i] = 0;
            auto spellIter = HeadgearSpellIDsByKey.find(GetHeadgearKey(itemVisualIter->second.ViewID, itemVisualIter->second.VisualType, illusion->IsMale));
            if (spellIter != HeadgearSpellIDsByKey.end())
                wantedSpellIDs[spotIndex] = spellIter->second;
        }
        // A hidden slot draws nothing, whatever covers it (D804)
        for (uint8 lookSlot = EQUIPMENT_SLOT_HEAD; lookSlot <= EQUIPMENT_SLOT_SHOULDERS; ++lookSlot)
            if (player->GetAppliedLook(MW_WORLD_MIDGARD, lookSlot).hidden == true)
                wantedSpellIDs[lookSlot] = 0;
    }
    else if (illusion != nullptr && (IsWorldIdentityLookAura(player, illusion->SpellID) == true || GetWorldIdentityState(player)->LookSpellIDBeingAdded == illusion->SpellID))
    {
        // The Ragnarok identity shown out of the RO world (Nathan 2026-11-09): its Ragnarok Online character's headgear, as the form shows it.  Its
        // items are put away with the form's carried set (or on the character while the Ragnarok page shows them)
        ROWOWIdentity* identity = GetIdentity(player);
        // The costumes are kept apart and then shown over every spot they cover (rAthena's pc_equipitem: a costume sets the look of each
        // spot it covers, the lower spots of one covering several to none), so the normal headgear under any of their spots doesn't show
        uint32 costumeSpellIDs[3] = { 0, 0, 0 };
        uint8 costumeSpots = 0;
        for (bool isCostume : { false, true })
        {
            for (auto const& itemGUIDByEquipPosition : identity->ItemGUIDsByEquipPosition)
            {
                uint32 headgearPositions = isCostume == true ? (ROWOW_EQUIP_POSITION_COSTUME_HEAD_TOP | ROWOW_EQUIP_POSITION_COSTUME_HEAD_MID | ROWOW_EQUIP_POSITION_COSTUME_HEAD_LOW)
                    : (ROWOW_EQUIP_POSITION_HEAD_TOP | ROWOW_EQUIP_POSITION_HEAD_MID | ROWOW_EQUIP_POSITION_HEAD_LOW);
                if ((itemGUIDByEquipPosition.first & headgearPositions) == 0 || IsLookHidden(player, itemGUIDByEquipPosition.first) == true)
                    continue;
                Item* item = GetWornItem(player, itemGUIDByEquipPosition.second); // World equipment's, which stays on the character (W3b: the only place looked)
                if (item == nullptr)
                    continue;
                if (isCostume == true)
                    costumeSpots |= GetCostumeHeadgearSpots(itemGUIDByEquipPosition.first);
                auto itemVisualIter = ItemVisualsByItemID.find(item->GetEntry());
                if (itemVisualIter == ItemVisualsByItemID.end() || itemVisualIter->second.VisualType < ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_TOP
                    || itemVisualIter->second.VisualType > ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_LOW)
                    continue;
                auto spellIter = HeadgearSpellIDsByKey.find(GetHeadgearKey(itemVisualIter->second.ViewID, itemVisualIter->second.VisualType, illusion->IsMale));
                if (spellIter == HeadgearSpellIDsByKey.end())
                    continue;
                uint8 spotIndex = itemVisualIter->second.VisualType - ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_TOP;
                if (isCostume == true)
                {
                    costumeSpellIDs[spotIndex] = spellIter->second;
                    costumeSpots |= 1 << spotIndex;
                }
                else
                    wantedSpellIDs[spotIndex] = spellIter->second;
            }
        }
        for (uint8 i = 0; i < 3; ++i)
            if ((costumeSpots & (1 << i)) != 0)
                wantedSpellIDs[i] = costumeSpellIDs[i];
    }
    else if (illusion != nullptr)
    {
        // Any other RO illusion: the RO headgear worn in the stock slots.  MW-DEV4 chunk R8b-4 (R8b-PLAN 3.5; research 20 D700 / 15e D653: Head = upper,
        // Neck = middle, Shoulder = lower): since R8b a Ragnarok class's headgear is worn there (a headgear in its highest head position's group, a
        // costume piece in its headgear's), so each item is shown in the spot of its own visual (upper, middle or lower; the form's rule), not the
        // slot's, and only a headgear visual counts (the old test had no upper bound).  The head is skipped while the helm is hidden
        // Fix 1 (review N4): the visual's spot only with the class's equipment (E1); the dark build keeps the slot's spot and the old test
        bool const isByVisualSpot = IsWornIndexFromClass();
        uint8 const headgearSlots[3] = { EQUIPMENT_SLOT_HEAD, EQUIPMENT_SLOT_NECK, EQUIPMENT_SLOT_SHOULDERS };
        for (uint8 i = 0; i < 3; ++i)
        {
            uint8 const headgearSlot = headgearSlots[i];
            if (headgearSlot == EQUIPMENT_SLOT_HEAD && player->HasPlayerFlag(PLAYER_FLAGS_HIDE_HELM) == true)
                continue;
            Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, headgearSlot);
            if (item == nullptr)
                continue;
            auto itemVisualIter = ItemVisualsByItemID.find(item->GetEntry());
            if (itemVisualIter == ItemVisualsByItemID.end() || itemVisualIter->second.VisualType < ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_TOP
                || (isByVisualSpot == true && itemVisualIter->second.VisualType > ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_LOW))
                continue;
            auto spellIter = HeadgearSpellIDsByKey.find(GetHeadgearKey(itemVisualIter->second.ViewID, itemVisualIter->second.VisualType, illusion->IsMale));
            if (isByVisualSpot == false)
            {
                if (spellIter != HeadgearSpellIDsByKey.end())
                    wantedSpellIDs[i] = spellIter->second;
                continue;
            }
            uint8 const spotIndex = itemVisualIter->second.VisualType - ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_TOP;
            if (spellIter != HeadgearSpellIDsByKey.end() && wantedSpellIDs[spotIndex] == 0)
                wantedSpellIDs[spotIndex] = spellIter->second;
        }
    }

    // Take off the headgear auras that aren't wanted (they're dummy auras, so only that list needs checking)
    std::vector<uint32> spellIDsToRemove;
    for (AuraEffect const* auraEffect : player->GetAuraEffectsByType(SPELL_AURA_DUMMY))
    {
        uint32 spellID = auraEffect->GetId();
        if (HeadgearSpellIDs.find(spellID) == HeadgearSpellIDs.end())
            continue;
        if (spellID != wantedSpellIDs[0] && spellID != wantedSpellIDs[1] && spellID != wantedSpellIDs[2])
            spellIDsToRemove.push_back(spellID);
    }
    for (uint32 spellID : spellIDsToRemove)
        player->RemoveAurasDueToSpell(spellID);

    // Put on the wanted ones
    for (uint8 i = 0; i < 3; ++i)
        if (wantedSpellIDs[i] != 0 && player->HasAura(wantedSpellIDs[i]) == false)
            player->AddAura(wantedSpellIDs[i], player);
}

void ROWOWMod::RefreshIllusionGarment(Player* player, ROWOWIllusion const* illusion)
{
    if (GarmentSpellIDs.empty() == true)
        return;

    // The garment aura wanted: in the RO form's illusion, the robe of the garment worn, a costume garment over the garment (RO's clif_changelook
    // LOOK_ROBE, the costume's view first)
    uint32 wantedSpellID = 0;
    // MW-DEV4 66g-2 (66g2-PLAN 2.2; D804, D713): world 1's garment slot first.  Hidden: no garment.  Applied (not on a nocostume map): its type-6 view
    MWAppliedLook const garmentLook = illusion != nullptr && IsInROForm(player) == true ? player->GetAppliedLook(MW_WORLD_MIDGARD, EQUIPMENT_SLOT_BACK) : MWAppliedLook();
    if (illusion != nullptr && IsInROForm(player) == true && garmentLook.hidden == false && garmentLook.item != 0 && HasMapFlag(player, "nocostume") == false)
    {
        auto itemVisualIter = ItemVisualsByItemID.find(garmentLook.item);
        if (itemVisualIter != ItemVisualsByItemID.end() && itemVisualIter->second.VisualType == ROWOW_ITEM_VISUAL_TYPE_GARMENT)
        {
            auto spellIter = GarmentSpellIDsByKey.find(GetGarmentKey(itemVisualIter->second.ViewID, illusion->IsMale));
            if (spellIter != GarmentSpellIDsByKey.end())
                wantedSpellID = spellIter->second;
        }
    }
    if (wantedSpellID == 0 && garmentLook.hidden == false && illusion != nullptr && IsInROForm(player) == true)
    {
        for (uint32 garmentPosition : { ROWOW_EQUIP_POSITION_COSTUME_GARMENT, ROWOW_EQUIP_POSITION_GARMENT })
        {
            Item* item = GetIdentityEquippedItem(player, garmentPosition);
            if (item == nullptr || IsLookHidden(player, garmentPosition) == true)
                continue;
            if (garmentPosition == ROWOW_EQUIP_POSITION_COSTUME_GARMENT && HasMapFlag(player, "nocostume") == true)
                continue; // A map that shows no costumes (rAthena's mapflag nocostume)
            auto itemVisualIter = ItemVisualsByItemID.find(item->GetEntry());
            if (itemVisualIter == ItemVisualsByItemID.end() || itemVisualIter->second.VisualType != ROWOW_ITEM_VISUAL_TYPE_GARMENT)
                continue;
            auto spellIter = GarmentSpellIDsByKey.find(GetGarmentKey(itemVisualIter->second.ViewID, illusion->IsMale));
            if (spellIter != GarmentSpellIDsByKey.end())
            {
                wantedSpellID = spellIter->second;
                break;
            }
        }
    }

    // Take off the garment auras that aren't wanted (dummy auras, like the headgear's), and put on the wanted one
    std::vector<uint32> spellIDsToRemove;
    for (AuraEffect const* auraEffect : player->GetAuraEffectsByType(SPELL_AURA_DUMMY))
    {
        uint32 spellID = auraEffect->GetId();
        if (spellID != wantedSpellID && GarmentSpellIDs.find(spellID) != GarmentSpellIDs.end())
            spellIDsToRemove.push_back(spellID);
    }
    for (uint32 spellID : spellIDsToRemove)
        player->RemoveAurasDueToSpell(spellID);
    if (wantedSpellID != 0 && player->HasAura(wantedSpellID) == false)
        player->AddAura(wantedSpellID, player);
}

void ROWOWMod::RefreshIllusionHatEffects(Player* player, ROWOWIllusion const* illusion)
{
    if (HatEffectSpellIDs.empty() == true)
        return;

    // The hat effect auras wanted: in the RO form's illusion, every hat effect of the items worn (rAthena's clif_hat_effects, from the
    // items' HatEffects)
    std::unordered_set<uint32> wantedSpellIDs;
    if (illusion != nullptr && IsInROForm(player) == true)
    {
        ROWOWIdentity* identity = GetIdentity(player);
        for (auto const& itemGUIDByEquipPosition : identity->ItemGUIDsByEquipPosition)
        {
            if (IsLookHidden(player, itemGUIDByEquipPosition.first) == true)
                continue; // A hidden slot's item shows no hat effect either
            ROWOWItem const* roItem = GetROItem(GetWornItem(player, itemGUIDByEquipPosition.second));
            if (roItem == nullptr)
                continue;
            for (std::string const& hatEffectName : roItem->HatEffectNames)
            {
                auto spellIter = HatEffectSpellIDsByName.find(hatEffectName);
                if (spellIter != HatEffectSpellIDsByName.end())
                    wantedSpellIDs.insert(spellIter->second);
            }
        }
    }

    // Take off the hat effect auras that aren't wanted (dummy auras), and put on the wanted ones
    std::vector<uint32> spellIDsToRemove;
    for (AuraEffect const* auraEffect : player->GetAuraEffectsByType(SPELL_AURA_DUMMY))
    {
        uint32 spellID = auraEffect->GetId();
        if (HatEffectSpellIDs.find(spellID) != HatEffectSpellIDs.end() && wantedSpellIDs.find(spellID) == wantedSpellIDs.end())
            spellIDsToRemove.push_back(spellID);
    }
    for (uint32 spellID : spellIDsToRemove)
        player->RemoveAurasDueToSpell(spellID);
    for (uint32 spellID : wantedSpellIDs)
        if (player->HasAura(spellID) == false)
            player->AddAura(spellID, player);
}

uint32 ROWOWMod::GetHeadSpellID(uint32 style, uint32 color, bool isMale) const
{
    // A style or color with no head (rAthena allows style 0) shows the style's own colors, else the first style
    uint32 const candidateKeys[4] = { GetHeadKey(style, color, isMale), GetHeadKey(style, 0, isMale), GetHeadKey(ROWOW_HAIR_STYLE_DEFAULT, color, isMale),
        GetHeadKey(ROWOW_HAIR_STYLE_DEFAULT, 0, isMale) };
    for (uint32 candidateKey : candidateKeys)
    {
        auto spellIter = HeadSpellIDsByKey.find(candidateKey);
        if (spellIter != HeadSpellIDsByKey.end())
            return spellIter->second;
    }
    return 0;
}

void ROWOWMod::RefreshIllusionHead(Player* player, ROWOWIllusion const* illusion)
{
    if (HeadSpellIDs.empty() == true)
        return;

    // The head wanted: the identity's hair in the illusion's gender, while in an RO illusion (in the form or not; a character that never
    // entered the RO world has the identity's first hair, RO's style 1 in its own color)
    uint32 wantedSpellID = 0;
    if (illusion != nullptr)
    {
        ROWOWIdentity const* identity = GetIdentity(player);
        wantedSpellID = GetHeadSpellID(identity->HairStyle, identity->HairColor, illusion->IsMale);
    }

    // Take off the head auras that aren't wanted (dummy auras, like the headgear's), and put on the wanted one
    std::vector<uint32> spellIDsToRemove;
    for (AuraEffect const* auraEffect : player->GetAuraEffectsByType(SPELL_AURA_DUMMY))
    {
        uint32 spellID = auraEffect->GetId();
        if (spellID != wantedSpellID && HeadSpellIDs.find(spellID) != HeadSpellIDs.end())
            spellIDsToRemove.push_back(spellID);
    }
    for (uint32 spellID : spellIDsToRemove)
        player->RemoveAurasDueToSpell(spellID);
    if (wantedSpellID != 0 && player->HasAura(wantedSpellID) == false)
        player->AddAura(wantedSpellID, player);
}

uint32 ROWOWMod::GetCartLook(int32 cartType, uint32 baseLevel)
{
    // The cart RO draws: pre-renewal's carts change with the base level (1-40, 41-65, 66-80, 81-90, 91 and up), and every cart rAthena's
    // scripts hand out (setcart, the Kafras' rental) is type 1, so a type 1 cart shows the look of the owner's level.  Any other type (a
    // GM's .ro setcart, a script's setcart <type>) shows that look
    if (cartType != 1)
        return uint32(std::clamp<int32>(cartType, 1, ROWOW_MAX_CARTS));
    if (baseLevel <= 40)
        return 1;
    if (baseLevel <= 65)
        return 2;
    if (baseLevel <= 80)
        return 3;
    if (baseLevel <= 90)
        return 4;
    return 5;
}

void ROWOWMod::RefreshIllusionOptionLooks(Player* player, ROWOWIllusion const* illusion)
{
    if (OptionLookSpellIDs.empty() == true && OptionIconSpellIDsByOption.empty() == true)
        return;

    // The looks wanted: in the RO form's illusion, the cart in its look (SC_PUSH_CART's val1) and the falcon; with the riding and falcon
    // icons (pc_setoption's clif_status_load of EFST_RIDING and EFST_FALCON); and while devoted, the link from the Crusader (clif_devotion),
    // an aura the Crusader casts, so its beam goes from it
    uint32 wantedSpellIDs[4] = { 0, 0, 0, 0 };
    uint32 linkSpellID = 0;
    Unit* linkSource = nullptr;
    if (illusion != nullptr && IsInROForm(player) == true)
    {
        if (GetSCE(player, ROWOW_SC_DEVOTION) != nullptr)
        {
            auto spellIter = OptionLookSpellIDsByKey.find(GetOptionLookKey(ROWOW_OPTION_LOOK_DEVOTION_LINK, 1));
            linkSource = GetDevotionSource(player, false);
            if (spellIter != OptionLookSpellIDsByKey.end() && linkSource != nullptr && linkSource != player)
                linkSpellID = spellIter->second;
        }
        ROWOWIdentity const* identity = GetIdentity(player);
        // On a WoW mount the cart isn't shown (it hangs from the body, which sits on the mount's back, so it would trail in the air)
        ROWOWStatusChangeEntry const* cartSCE = player->IsMounted() == false ? GetSCE(player, ROWOW_SC_PUSH_CART) : nullptr;
        if (cartSCE != nullptr)
        {
            auto spellIter = OptionLookSpellIDsByKey.find(GetOptionLookKey(ROWOW_OPTION_LOOK_CART, GetCartLook(cartSCE->Val1, identity->BaseLevel)));
            if (spellIter != OptionLookSpellIDsByKey.end())
                wantedSpellIDs[0] = spellIter->second;
        }
        if (PCIsFalcon(player) == true)
        {
            auto spellIter = OptionLookSpellIDsByKey.find(GetOptionLookKey(ROWOW_OPTION_LOOK_FALCON, 1));
            if (spellIter != OptionLookSpellIDsByKey.end())
                wantedSpellIDs[1] = spellIter->second;
            auto iconIter = OptionIconSpellIDsByOption.find(ROWOW_OPTION_FALCON);
            if (iconIter != OptionIconSpellIDsByOption.end())
                wantedSpellIDs[2] = iconIter->second;
        }
        if (PCIsRiding(player) == true)
        {
            auto iconIter = OptionIconSpellIDsByOption.find(ROWOW_OPTION_RIDING);
            if (iconIter != OptionIconSpellIDsByOption.end())
                wantedSpellIDs[3] = iconIter->second;
        }
    }

    // Take off the ones not wanted (the looks are dummy auras; the icons are the status markers' aura type, looked up by spell) and put on
    // the wanted ones
    std::vector<uint32> spellIDsToRemove;
    bool hasLink = false;
    for (AuraEffect const* auraEffect : player->GetAuraEffectsByType(SPELL_AURA_DUMMY))
    {
        uint32 spellID = auraEffect->GetId();
        if (OptionLookSpellIDs.find(spellID) == OptionLookSpellIDs.end())
            continue;
        if (spellID == linkSpellID && linkSource != nullptr && auraEffect->GetCasterGUID() == linkSource->GetGUID())
            hasLink = true;
        else if (std::find(std::begin(wantedSpellIDs), std::end(wantedSpellIDs), spellID) == std::end(wantedSpellIDs))
            spellIDsToRemove.push_back(spellID);
    }
    for (auto const& iconSpellIDByOption : OptionIconSpellIDsByOption)
        if (std::find(std::begin(wantedSpellIDs), std::end(wantedSpellIDs), iconSpellIDByOption.second) == std::end(wantedSpellIDs) && player->HasAura(iconSpellIDByOption.second) == true)
            spellIDsToRemove.push_back(iconSpellIDByOption.second);
    for (uint32 spellID : spellIDsToRemove)
        player->RemoveAurasDueToSpell(spellID);
    if (linkSpellID != 0 && hasLink == false)
        linkSource->AddAura(linkSpellID, player); // Both on the player's map (GetDevotionSource), in its thread
    for (uint8 i = 0; i < 4; ++i)
    {
        if (wantedSpellIDs[i] == 0 || player->HasAura(wantedSpellIDs[i]) == true)
            continue;
        if (i < 2)
        {
            player->AddAura(wantedSpellIDs[i], player);
            continue;
        }

        // An icon lasts as long as the option, and isn't shown dead (as the statuses' ShowStatusChangeIcon)
        if (player->IsAlive() == false)
            continue;
        if (Aura* aura = player->AddAura(wantedSpellIDs[i], player))
        {
            aura->SetMaxDuration(-1);
            aura->SetDuration(-1);
        }
    }
}

bool ROWOWMod::PlayScriptLook(Unit* unit, uint8 kind, std::string const& name)
{
    // The unit casts the look's hidden spell on itself, so every client in sight plays it on the unit
    if (unit == nullptr || unit->IsInWorld() == false)
        return false;
    auto spellIter = ScriptLookSpellIDsByKey.find(GetScriptLookKey(kind, name));
    if (spellIter == ScriptLookSpellIDsByKey.end())
        return false;
    unit->CastSpell(unit, spellIter->second, true);
    return true;
}

bool ROWOWMod::PlayScriptLookToPlayer(Player* player, uint8 kind, std::string const& name)
{
    // The look for that player alone (a packet RO sends only to its own client, as clif_heal's ZC_RECOVERY): the SMSG_SPELL_GO the look's cast
    // sends (PlayScriptLook: triggered, no cast time, no target but itself), sent to the player only, with no cast on the server
    if (player == nullptr || player->IsInWorld() == false)
        return false;
    auto spellIter = ScriptLookSpellIDsByKey.find(GetScriptLookKey(kind, name));
    if (spellIter == ScriptLookSpellIDsByKey.end())
        return false;
    WorldPacket data(SMSG_SPELL_GO, 40);
    data << player->GetPackGUID(); // Caster (no item)
    data << player->GetPackGUID();
    data << uint8(0); // Cast count
    data << uint32(spellIter->second);
    data << uint32(CAST_FLAG_PENDING | CAST_FLAG_UNKNOWN_9 | CAST_FLAG_NO_GCD);
    data << uint32(GameTime::GetGameTimeMS().count());
    data << uint8(1); // Hit: the player
    data << player->GetGUID();
    data << uint8(0); // Missed: none
    data << uint32(TARGET_FLAG_NONE); // Self
    player->SendDirectMessage(&data);
    return true;
}

bool ROWOWMod::PlayScriptSoundToPlayer(Player* player, std::string const& fileName)
{
    // The sound itself (not its spell), sent to the player alone, so a map-wide soundeffectall is heard once by each player wherever it is
    if (player == nullptr || player->IsInWorld() == false)
        return false;
    auto soundIter = ScriptLookSoundIDsByName.find(fileName);
    if (soundIter == ScriptLookSoundIDsByName.end())
        return false;
    player->PlayDirectSound(soundIter->second, player);
    return true;
}

bool ROWOWMod::ClifEmotion(Unit* unit, int32 type)
{
    // clif_emotion: the emotion (ET_*, the client's emotion sprite action) over the unit
    if (type < 0)
        return false;
    return PlayScriptLook(unit, ROWOW_SCRIPT_LOOK_EMOTION, std::to_string(type));
}

bool ROWOWMod::ClifMiscEffect(Unit* unit, int32 type)
{
    // clif_misceffect: ZC_NOTIFY_EFFECT to the area, on which the RO client plays the type's effect on the unit (the STR and its sound)
    char const* effectName = nullptr;
    switch (type)
    {
        case ROWOW_NOTIFYEFFECT_REFINE_FAILURE: effectName = "REFINEFAIL"; break;
        case ROWOW_NOTIFYEFFECT_REFINE_SUCCESS: effectName = "REFINEOK"; break;
        case ROWOW_NOTIFYEFFECT_PHARMACY_SUCCESS: effectName = "PHARMACY_OK"; break;
        case ROWOW_NOTIFYEFFECT_PHARMACY_FAILURE: effectName = "PHARMACY_FAIL"; break;
        default: return false;
    }
    return PlayScriptLook(unit, ROWOW_SCRIPT_LOOK_EFFECT, effectName);
}

bool ROWOWMod::SetIdentityHair(Player* player, uint32 style, uint32 color)
{
    // The character's one head, every save slot's (Nathan 2026-11-09): kept with the character (at once when it has an identity, else with its first
    // one), shown at once on the illusion, and told to the addon's options
    if (HeadSpellIDsByKey.find(GetHeadKey(style, color, ROWOWGetOwnGender(player) == GENDER_MALE)) == HeadSpellIDsByKey.end())
        return false;
    ROWOWIdentity* identity = GetIdentity(player);
    // Written only when it changed (or was never the shared head): the hair windows send it for every look tried
    bool isChanged = identity->HairStyle != uint8(style) || identity->HairColor != uint8(color) || identity->IsHairShared == false;
    identity->HairStyle = uint8(style);
    identity->HairColor = uint8(color);
    if (isChanged == true)
        SaveSharedHair(player);
    RefreshIllusionDisplay(player);
    SendHairToClient(player);
    return true;
}

void ROWOWMod::SaveSharedHair(Player* player)
{
    // The head changed (.ro hair, a stylist's setlook): the character's row, which every identity reads its head from, and the identities' own copies
    // (MW-DEV chunk R2, D534: every made identity's, in a save slot or not, and the identity in use's).  Written now, not with the identity's save: the
    // one in use may have no identity to save.  With no made identity there's no row yet (the first identity's save makes it, with this head unless its
    // creation picks another; MW-DEV R2's fix batch: or this write, SaveIdentityCharacterColumns), and style 0 (rAthena's allows it) can't be told from no head, so it stays the identity's own
    ROWOWIdentity* identity = GetIdentity(player);
    if (HasAnyIdentity(player, *identity) == false || identity->HairStyle == 0)
        return;
    identity->IsHairShared = true;
    // MW-DEV chunk R2's fix batch (R2-REVIEW S1): an upsert, so a character whose only made identity is in no save slot and has no row yet keeps its head
    SaveIdentityCharacterColumns(*identity, "`hair_style` = VALUES(`hair_style`), `hair_color` = VALUES(`hair_color`)");
    std::string identityIDs = identity->IdentityID != 0 ? fmt::format("{}", identity->IdentityID) : std::string();
    for (auto const& summaryPair : GetIdentitySummaries(player)->ByID)
        if (summaryPair.first != identity->IdentityID)
            identityIDs += fmt::format("{}{}", identityIDs.empty() == true ? "" : ",", summaryPair.first);
    if (identityIDs.empty() == false)
        CharacterDatabase.Execute("UPDATE `mod_rowow_identity` SET `hair_style` = {}, `hair_color` = {} WHERE `guid` IN ({})", identity->HairStyle, identity->HairColor, identityIDs);
}

void ROWOWMod::SendHairToClient(Player* player)
{
    ROWOWIdentity const* identity = GetIdentity(player);
    std::string addonMessage = fmt::format("ROWOWHAIR\t{}\t{}", identity->HairStyle, identity->HairColor);
    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_ADDON, nullptr, nullptr, addonMessage);
    player->SendDirectMessage(&data);
}
