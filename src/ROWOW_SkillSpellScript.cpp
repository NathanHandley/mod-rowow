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

#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SpellScript.h"
#include "Unit.h"

#include "ROWOW.h"

using namespace std;

// An RO skill level is a WoW spell that only shows the cast (its targeting, range, cast bar, visuals and sounds, and a dummy effect on the
// target).  This script hands the cast to the RO skill engine (ROWOW_SkillEngine.cpp): the checks when it starts (unit_skilluse_id2), the
// checks when it ends (skill_castend_id), then the costs, the delays and the skill's own rules.  The cast time comes from the engine
// through the core's cast time hook (ROWOW_SkillAllSpellScript).  Runs in the caster's map thread
class ROWOW_SkillSpellScript : public SpellScript
{
    PrepareSpellScript(ROWOW_SkillSpellScript);

    // The skill and level this spell is, cast by an RO combatant, and the unit it's used on (the caster for self and ground skills: rAthena
    // never trusts the client's target for a self skill).  A cast for the skill's look alone (clif_skill_poseffect, clif_skill_nodamage) is
    // none: the engine already did what it shows
    bool GetSkillCast(Unit*& casterOut, Unit*& targetOut, uint16& skillIDOut, uint16& skillLevelOut)
    {
        casterOut = GetCaster();
        if (ROWOW->IsEnabled == false || casterOut == nullptr || ROWOW->IsROCombatant(casterOut) == false ||
            ROWOW->GetSkillOfSpell(GetSpellInfo()->Id, skillIDOut, skillLevelOut) == false)
            return false;
        ROWOWSkillUnitData const* ud = casterOut->CustomData.Get<ROWOWSkillUnitData>("ROWOWSkillUnitData");
        if (ud != nullptr && ud->IsSkillLookCast == true)
            return false;
        // A player's passive skill is known, never used: WoW casts a passive spell on its player when it's learned (its aura), which isn't the
        // skill.  (Double Attack, Chain Action and Triple Attack have a weapon attack for monsters, which aimed at its own caster hit the player)
        if (GetSpellInfo()->IsPassive() == true && casterOut->IsPlayer() == true)
            return false;
        // A monster's level is its skill row's: past the skill's own, or a monster skill's one spell
        if (ROWOWMobSkill const* mobSkill = ROWOW->GetMobSkillInUse(casterOut); mobSkill != nullptr && mobSkill->SkillID == skillIDOut)
            skillLevelOut = mobSkill->SkillLevel;
        ROWOWSkill const* skill = ROWOW->GetSkill(skillIDOut);
        targetOut = GetExplTargetUnit();
        Unit* pickedTarget = targetOut;
        if (targetOut == nullptr || skill == nullptr || (skill->Inf & (ROWOW_INF_SELF_SKILL | ROWOW_INF_GROUND_SKILL)) != 0)
            targetOut = casterOut;
        // A combo goes at what the caster attacks (or the unit it picked), which a self combo skill (Raging Quadruple Blow) needs
        if (skill != nullptr && (skill->Inf & ROWOW_INF_GROUND_SKILL) == 0)
            targetOut = ROWOW->UnitSkillTarget(casterOut, targetOut, pickedTarget, skillIDOut);
        return true;
    }

    SpellCastResult CheckSkillCast()
    {
        // The first check is the cast starting; once the cast bar ran, the spell checks again as its cast ends
        Unit* caster = nullptr;
        Unit* target = nullptr;
        uint16 skillID = 0;
        uint16 skillLevel = 0;
        if (GetSkillCast(caster, target, skillID, skillLevel) == false)
            return SPELL_CAST_OK;
        if (caster->GetCurrentSpell(CURRENT_GENERIC_SPELL) == GetSpell())
            return ROWOW->SkillCastEndCheck(caster, target, GetExplTargetDest(), skillID, skillLevel);
        // A player sitting uses no skills (clif_parse_UseSkillToId and clif_parse_UseSkillToPos: if( pc_issit(sd) ) return;).  The ones an
        // item or another skill casts aren't the player's request
        if (caster->IsPlayer() == true && caster->IsSitState() == true && GetSpell()->IsTriggered() == false && GetSpell()->m_CastItem == nullptr)
            return SPELL_FAILED_NOT_STANDING;
        // Nor in an outfit (clif_parse_UseSkillToId and _ToPos: if( sd->sc.option&OPTION_COSTUME ) return;): the Wedding, Xmas and Summer statuses
        bool isPlayerRequest = caster->IsPlayer() == true && GetSpell()->IsTriggered() == false && GetSpell()->m_CastItem == nullptr;
        if (isPlayerRequest == true)
        {
            ROWOWStatusChange const* sc = ROWOW->GetStatusChange(static_cast<Unit const*>(caster));
            if (sc != nullptr && (sc->Option & ROWOW_OPTION_COSTUME) != 0)
                return SPELL_FAILED_DONT_REPORT;
        }
        // A player's newer request replaces one waiting for the after-cast delay, and one asked for during a short delay (a normal attack's)
        // waits for it to end (ROWOWMod::UpdateQueuedSkill casts it then).  The queued cast itself fails as any other would
        ROWOWSkillUnitData* ud = isPlayerRequest == true ? caster->CustomData.Get<ROWOWSkillUnitData>("ROWOWSkillUnitData") : nullptr;
        bool canQueue = ud != nullptr && ud->IsQueuedSkillCasting == false;
        if (canQueue == true)
            ud->QueuedSkillSpellID = 0;
        bool isQueueable = false;
        SpellCastResult result = ROWOW->UnitSkillUse(caster, target, GetExplTargetDest(), skillID, skillLevel, canQueue == true ? &isQueueable : nullptr);
        if (isQueueable == true)
            ROWOW->QueueSkill(caster->ToPlayer(), GetSpellInfo()->Id, GetExplTargetUnit(), GetExplTargetDest());
        return result;
    }

    void HandleSkillCast()
    {
        Unit* caster = nullptr;
        Unit* target = nullptr;
        uint16 skillID = 0;
        uint16 skillLevel = 0;
        if (GetSkillCast(caster, target, skillID, skillLevel) == false)
            return;
        ROWOW->SkillCastEnd(caster, target, GetExplTargetDest(), skillID, skillLevel);
    }

    void Register() override
    {
        OnCheckCast += SpellCheckCastFn(ROWOW_SkillSpellScript::CheckSkillCast);
        OnCast += SpellCastFn(ROWOW_SkillSpellScript::HandleSkillCast);
    }
};

// The cast time of an RO skill spell is RO's (skill_castfix, through the core's cast time hook), and a cast that stops before it ends
// (moving, damage, the player) lets the caster act again at once (unit_skillcastcancel).  Runs in the caster's map thread
class ROWOW_SkillAllSpellScript : public AllSpellScript
{
public:
    ROWOW_SkillAllSpellScript() : AllSpellScript("ROWOW_SkillAllSpellScript", { ALLSPELLHOOK_ON_CALC_CAST_TIME, ALLSPELLHOOK_ON_CAST_CANCEL, ALLSPELLHOOK_ON_SPELL_MAX_RANGE }) { }

    void OnSpellMaxRange(Spell* spell, float& maxRange) override
    {
        // A player's RO skill reaches as far as RO's range for it (skill_get_range2): Vulture's Eye and Snake Eye add to the skills RO marks
        // for them, which the spell's fixed SpellRange (the converter's, the skill's base range) doesn't know.  RO's own check (UnitSkillUse)
        // holds it to that range; this only keeps the core's from stopping it short.  A melee one (2 cells or less) keeps the combat range
        Unit* caster = spell->GetCaster() != nullptr ? spell->GetCaster()->ToUnit() : nullptr;
        uint16 skillID = 0;
        uint16 skillLevel = 0;
        if (ROWOW->IsEnabled == false || caster == nullptr || caster->IsPlayer() == false || ROWOW->IsROCombatant(caster) == false ||
            ROWOW->GetSkillOfSpell(spell->GetSpellInfo()->Id, skillID, skillLevel) == false)
            return;
        // No further than area_size, past which battle_check_range turns any target away (Double Strafe with Vulture's Eye 10 reaches 14, not 19)
        int32 rangeCells = std::min<int32>(ROWOW->SkillGetRange2(caster, skillID, skillLevel, true), ROWOW->BattleConfig.AreaSize);
        // MW-DEV4 36-X10 (28 Battlemage): the skills it makes instant reach only melee (2 cells), also on the ground, where this is the only range check
        int32 const metaCells = ROWOW->MetaMechRange(caster, skillID, skillLevel, rangeCells);
        if (metaCells < rangeCells)
        {
            maxRange = std::min(maxRange, std::max(float(metaCells) * ROWOW->CellSize, NOMINAL_MELEE_RANGE));
            return;
        }
        if (rangeCells <= 2)
            return;
        maxRange = std::max(maxRange, float(rangeCells) * ROWOW->CellSize);
    }

    void OnSpellCalcCastTime(Spell* spell, int32& castTime) override
    {
        Unit* caster = spell->GetCaster() != nullptr ? spell->GetCaster()->ToUnit() : nullptr;
        uint16 skillID = 0;
        uint16 skillLevel = 0;
        if (ROWOW->IsEnabled == false || caster == nullptr || ROWOW->IsROCombatant(caster) == false || ROWOW->GetSkillOfSpell(spell->GetSpellInfo()->Id, skillID, skillLevel) == false)
            return;
        if (ROWOWMobSkill const* mobSkill = ROWOW->GetMobSkillInUse(caster); mobSkill != nullptr && mobSkill->SkillID == skillID)
            skillLevel = mobSkill->SkillLevel;
        castTime = ROWOW->UnitSkillCastTime(caster, spell->m_targets.GetUnitTarget(), skillID, skillLevel);
    }

    void OnSpellCastCancel(Spell* spell, Unit* caster, SpellInfo const* /*spellInfo*/, bool /*bySelf*/) override
    {
        uint16 skillID = 0;
        uint16 skillLevel = 0;
        if (ROWOW->IsEnabled == false || caster == nullptr || spell->getState() != SPELL_STATE_PREPARING || ROWOW->GetSkillOfSpell(spell->GetSpellInfo()->Id, skillID, skillLevel) == false)
            return;
        // A new cast replacing this one has already set the unit's skill: only the cast that's going ends here
        ROWOWSkillUnitData const* ud = caster->CustomData.Get<ROWOWSkillUnitData>("ROWOWSkillUnitData");
        if (ud != nullptr && ud->SkillID == skillID)
            ROWOW->UnitSkillCastReset(caster);
    }
};

void AddROWOWSkillSpellScripts()
{
    RegisterSpellScript(ROWOW_SkillSpellScript);
    new ROWOW_SkillAllSpellScript();
}
