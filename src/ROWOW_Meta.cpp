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

#include "Creature.h"
#include "Log.h"
#include "MWMeta.h"
#include "MWMetaMelee.h"
#include "MWMetaMgr.h"
#include "MWMetaPetKeys.h"
#include "SpellAuras.h"
#include "Player.h"
#include "Unit.h"

#include <mutex>
#include <unordered_set>

#include "ROWOW.h"

using namespace std;

// MW-DEV4 30-M5 (Lane RO; scratch/lane/30m5/30M5-PLAN.md Revision 0, the Integrator's defaults of section 9): the Meta bonus vector's reads in
// Ragnarok combat, the first module reader (City of Heroes' 30-M6 copies it).  What mod-rowow reads is the M3b contract's and the registry's world
// sets (SHARED.md "Meta progression core"): 5, 8, 9, 11, 12, 17, 40, 42, 45, 46, 47, 48 and 51-56; never 1, 3, 4, 6, 7, 35, 36, 41 or 43 (Q1: no
// damage % in Ragnarok; 35 and 36 are the core's site 2, which RO's own readers of the maximum follow, 3.3).  Every read is the player's total in the
// RO form only (IsInROForm and the core's IsMetaStatLiveHere; out of the form 0, so the dormant R7a out-of-form status never shows Meta: Q7, H4) and
// is one more term or one more factor at the rAthena position the plan names.  No factor is ever stored into a base status, so nothing compounds.
// The 21b keystone handlers (K-RO: 20, 25, 26, 28, 29, 31, 64-77) will sit here beside these helpers once Lane Core's T1182 split lands (plan 3.4).

namespace
{
    // The GM print's "without" pass (.ro meta): while above 0 on this thread every read here (or only MetaReadsOffStat's, when not 0) answers 0
    // (memory only; never on another map's thread).  Not nested with different stats (the print opens one at a time)
    thread_local int32 MetaReadsOffDepth = 0;
    thread_local uint8 MetaReadsOffStat = MW_META_STAT_NONE;
}

ROWOWMod::MetaReadsOffScope::MetaReadsOffScope(MWMetaStat only)
{
    ++MetaReadsOffDepth;
    MetaReadsOffStat = uint8(only);
}

ROWOWMod::MetaReadsOffScope::~MetaReadsOffScope()
{
    --MetaReadsOffDepth;
    MetaReadsOffStat = MW_META_STAT_NONE;
}

float ROWOWMod::MetaTotal(Unit const* unit, MWMetaStat stat) const
{
    // The player's total as the core worked it out (caps and the PvP scale applied: RO never clamps), in the RO form only
    if ((MetaReadsOffDepth > 0 && (MetaReadsOffStat == MW_META_STAT_NONE || MetaReadsOffStat == uint8(stat))) || unit == nullptr || unit->IsPlayer() == false)
        return 0.f;
    Player const* player = unit->ToPlayer();
    float const total = player->GetMetaBonus(stat);
    if (total == 0.f || IsInROForm(player) == false || player->IsMetaStatLiveHere(stat) == false)
        return 0.f;
    return total;
}

double ROWOWMod::MetaScale(double value, float total)
{
    // value x the factor 1 + total / 100 (never below 0, as Player::GetMetaFactor), in double with the multiplication first: 1000 at -5 is 950
    // exactly (a float factor of 0.95f made it 949 through a double time)
    if (total == 0.f)
        return value;
    return value * std::max(0.0, 100.0 + double(total)) / 100.0;
}

int32 ROWOWMod::MetaStatBonus(Player const* player, ROWOWIdentity const& identity, uint8 statIndex) const
{
    // 51-56 (RoStr .. RoLuk, flat points): one more term of status_calc_pc_sub's stat sum, the param_bonus position.  Whole points (floor)
    if (identity.IsInForm == false || statIndex >= ROWOW_STAT_COUNT)
        return 0;
    return int32(std::floor(MetaTotal(player, MWMetaStat(MW_META_STAT_RO_STR + statIndex))));
}

int32 ROWOWMod::MetaAttackMotion(Unit const* unit, int32 amotion) const
{
    // 8 AttackSpeedPct: attack speed x the factor, so the motion / the factor (floor).  A total at or below -100 leaves it as it was (no divide by 0)
    float const total = MetaTotal(unit, MW_META_STAT_ATTACK_SPEED_PCT);
    if (total == 0.f || total <= -100.f)
        return amotion;
    return int32(double(amotion) * 100.0 / (100.0 + double(total)));
}

int32 ROWOWMod::MetaCastTime(Unit const* src, int32 casttime) const
{
    // 9 CastTimePct (less is better): the cast time x the factor, last (after skill_castfix and skill_castfix_sc).  A player's own cast only: a
    // monster's (mobSkill), a follower's and an instant skill (0 or -1) keep theirs
    if (casttime <= 0)
        return casttime;
    return int32(MetaScale(double(casttime), MetaTotal(src, MW_META_STAT_CAST_TIME_PCT)));
}

int32 ROWOWMod::PCSkillCooldown(Unit* src, uint16 skillID, uint16 skillLevel) const
{
    // pc_get_skillcooldown: the skill's Cooldown with bSkillCooldown.  MW-DEV4 30-M5 (46 AbilityCooldownPct, Q4: the delay and the cooldown both): x the
    // factor last
    ROWOWSkill const* skill = GetSkill(skillID);
    if (skill == nullptr)
        return 0;
    int32 cooldown = std::max(0, skill->Cooldown[ROWOWSkill::GetLevelIndex(skillLevel)] + GetDeferredBonus2(src, "bSkillCooldown", skillID));
    if (cooldown > 0)
        cooldown = int32(MetaScale(double(cooldown), MetaTotal(src, MW_META_STAT_ABILITY_COOLDOWN_PCT)));
    return cooldown;
}

int32 ROWOWMod::MetaHeal(Unit const* src, int32 hp) const
{
    // 5 HealingDonePct: the caster's factor, after its own heal bonuses (bHealPower) and before the target's (skill_calc_heal's order)
    return int32(MetaScale(double(hp), MetaTotal(src, MW_META_STAT_HEALING_DONE_PCT)));
}

int32 ROWOWMod::MetaSPRestore(Unit* src, int32 sp)
{
    // 40 RestorationPowerPct: the SP an SP-restoring skill gives (Potion Pitcher's, the caster's factor: Q8), and since T1446 (Nathan 2026-12-23: "make SP
    // items in Midgard get the bonus too") the SP an item gives the player who uses it (PCItemHeal, PCPercentHeal).  Never natural regen, kill gains or an
    // NPC's healing.  The caster's last one is remembered (GM .ro meta)
    if (sp <= 0)
        return sp;
    int32 const restored = int32(MetaScale(double(sp), MetaTotal(src, MW_META_STAT_RESTORATION_POWER_PCT)));
    if (ROWOWIdentity* identity = src != nullptr && src->IsPlayer() == true ? src->ToPlayer()->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") : nullptr)
    {
        identity->MetaLastSPRestorePre = sp;
        identity->MetaLastSPRestorePost = restored;
        ++identity->MetaSPRestores;
    }
    return restored;
}

int32 ROWOWMod::MetaCritTakenTerm(Unit const* target) const
{
    // 42 CritChanceTakenPts (less is better): the target's points as per mille (1 point = 10), added to is_attack_critical's cri at its end
    float const total = MetaTotal(target, MW_META_STAT_CRIT_CHANCE_TAKEN_PTS);
    return total == 0.f ? 0 : int32(std::lround(10.0 * double(total)));
}

int32 ROWOWMod::MetaDebuffResistChance(Unit const* src, Unit const* bl, int32 type, uint8 flag) const
{
    // 45 DebuffResistPts (Q5: an independent roll after the rate roll, as the core's one roll for the hit): the victim's chance, per 10000, to shrug
    // off a debuff (status flag Debuff) from a hostile source.  0 for its own, a friend's, an unavoidable, rate-fixed or reloaded status
    float const total = MetaTotal(bl, MW_META_STAT_DEBUFF_RESIST_PTS);
    if (total <= 0.f || src == nullptr || src == bl || (flag & (ROWOW_SCSTART_NOAVOID | ROWOW_SCSTART_NORATEDEF | ROWOW_SCSTART_LOADED)) != 0)
        return 0;
    ROWOWStatusChangeDB const* scdb = GetStatusChangeDB(type);
    if (scdb == nullptr || scdb->Flag[ROWOW_SCF_DEBUFF] == false || BattleCheckTarget(src, bl, ROWOW_BCT_ENEMY) <= 0)
        return 0;
    return std::min<int32>(10000, int32(std::lround(100.0 * double(total))));
}

int64 ROWOWMod::MetaTargetedDuration(Unit const* src, Unit const* bl, int64 duration, uint8 flag) const
{
    // 47 TargetedEffectDurationPct: the duration of what the player starts on another unit, x the factor before the target's tick_def.  Never an
    // endless or permanent status (0 or less), a reloaded one (LOADED: it would grow at every relog), or a ground refresh that carries what is left
    // (NOMETADURATION: the time left was the stretched one already)
    if (duration <= 0 || src == nullptr || src == bl || (flag & (ROWOW_SCSTART_LOADED | ROWOW_SCSTART_NOMETADURATION)) != 0)
        return duration;
    float const total = MetaTotal(src, MW_META_STAT_TARGETED_EFFECT_DURATION_PCT);
    if (total == 0.f)
        return duration;
    return std::max<int64>(1, int64(MetaScale(double(duration), total)));
}

uint32 ROWOWMod::FormMaxSP(Unit const* unit, ROWOWStatus const& status) const
{
    // 35/36 (the core's site 2, after OnPlayerAfterUpdateMaxPower; plan 3.3, Q11): RO's Status.MaxSP stays its own unscaled number (the hook's
    // answer, so the core never scales a scaled value); RO's game readers of the maximum (the regen amounts, the restart SP) read the unit's scaled
    // one while 35 or 36 is held.  Otherwise RO's own, so the stock path is unchanged
    if (unit == nullptr || unit->IsPlayer() == false)
        return status.MaxSP;
    if (MetaTotal(unit, MW_META_STAT_MAX_SP_PCT) == 0.f && MetaTotal(unit, MW_META_STAT_MAX_SP_FLAT) == 0.f)
        return status.MaxSP;
    uint32 const unitMaxSP = unit->GetMaxPower(POWER_RO_SP);
    return unitMaxSP > 0 ? unitMaxSP : status.MaxSP;
}

void ROWOWMod::RefreshFormRegenForMaxSP(Player* player, ROWOWIdentity& identity) const
{
    // After UpdateMaxPower(POWER_RO_SP): status_calc_regen and status_calc_regen_rate again with the unit's new maximum, when 35/36 make it differ
    // (the status calc ran them before the maximum was worked out).  Cheap, and nothing while neither is held
    if (identity.IsInForm == false || FormMaxSP(player, identity.Status) == identity.Status.MaxSP)
        return;
    StatusCalcRegen(player, identity.Status);
    StatusCalcRegenRate(player, GetStatusChange(static_cast<Unit const*>(player)), identity.Status);
}

void ROWOWMod::UpdateMetaRegen(Player* player, ROWOWIdentity& identity, uint32 diff, uint8 flag)
{
    // 11 HealthRegenPct (% of max HP every second) and 12 PowerRegenPct (% of max SP every 5 seconds), Q2: a tick of its own beside RO's natural regen,
    // which the core's own tick (vetoed in the form: OnPlayerCanRegenerate) would have been (PlayerMeta.cpp _UpdateMetaRegen): every 1000 ms, at most
    // 5 s caught up, whole points given and the fraction carried.  It honors death and the Grow veil (UpdateNaturalRegen returns before), RO's
    // no-regen statuses (flag, from RegenFlag), Hiding, Cloaking and Chase Walk (flag 0), Critical Wound and No Recovery for HP (the RO analogue of the
    // core's healing-taken factor); not sitting, walking or combat.  A full bar carries nothing
    float const hpTotal = MetaTotal(player, MW_META_STAT_HEALTH_REGEN_PCT);
    float const spTotal = MetaTotal(player, MW_META_STAT_POWER_REGEN_PCT);
    if (hpTotal <= 0.f && spTotal <= 0.f)
    {
        identity.MetaRegenTimer = 0;
        identity.MetaRegenHPCarry = 0.0;
        identity.MetaRegenSPCarry = 0.0;
        return;
    }
    identity.MetaRegenTimer += diff;
    if (identity.MetaRegenTimer < 1000)
        return;
    uint32 const seconds = std::min<uint32>(identity.MetaRegenTimer / 1000, 5);
    identity.MetaRegenTimer %= 1000;
    ROWOWStatusChange const* sc = GetStatusChange(static_cast<Unit const*>(player));
    if (sc != nullptr && sc->IsEmpty() == true)
        sc = nullptr;

    bool const hpStopped = (flag & ROWOW_RGN_HP) == 0 || (sc != nullptr && (sc->HasSCE(ROWOW_SC_CRITICALWOUND) == true || sc->HasSCE(ROWOW_SC_NORECOVER_STATE) == true));
    if (hpTotal <= 0.f || hpStopped == true || player->GetHealth() >= player->GetMaxHealth())
        identity.MetaRegenHPCarry = 0.0;
    else
    {
        double const owed = double(player->GetMaxHealth()) * double(hpTotal) / 100.0 * double(seconds) + identity.MetaRegenHPCarry;
        uint32 give = uint32(owed);
        identity.MetaRegenHPCarry = owed - double(give);
        give = std::min<uint32>(give, player->GetMaxHealth() - player->GetHealth());
        if (give > 0)
        {
            player->ModifyHealth(int32(give));
            identity.MetaRegenHPGiven += give;
        }
    }

    uint32 const maxSP = player->GetMaxPower(POWER_RO_SP);
    uint32 const curSP = player->GetPower(POWER_RO_SP);
    if (spTotal <= 0.f || (flag & ROWOW_RGN_SP) == 0 || maxSP == 0 || curSP >= maxSP)
        identity.MetaRegenSPCarry = 0.0;
    else
    {
        double const owed = double(maxSP) * double(spTotal) / 100.0 / 5.0 * double(seconds) + identity.MetaRegenSPCarry;
        uint32 give = uint32(owed);
        identity.MetaRegenSPCarry = owed - double(give);
        give = std::min<uint32>(give, maxSP - curSP);
        if (give > 0)
        {
            player->ModifyPower(POWER_RO_SP, int32(give));
            identity.MetaRegenSPGiven += give;
        }
    }
}

void ROWOWMod::OnROMetaBonusChanged(Player* player)
{
    // OnPlayerMetaBonusChanged (plan 3.1): the core ran UpdateAllStats (with UpdateMaxHealth and UpdateMaxPower), the speeds and the controlled units'
    // max health BEFORE the hook (Player.h), so they saw the old 51-56.  In the form: RO's status again (RefreshROFormValues: CalculateIdentityStatus,
    // the maxima, the attack delay, the regen for 35/36), the client's status window, and the skills' SP costs at the next update.  Out of the form
    // nothing (the vector is another world's there; the form's entry works the status out with it).  One full RO status recalc per real change, as
    // cheap as an equip change (H6); counted for the PERF row
    ROWOWIdentity* identity = player != nullptr ? player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") : nullptr;
    if (IsEnabled == false || identity == nullptr || identity->IsInForm == false)
        return;
    ++identity->MetaBonusRefreshes;
    RefreshROFormValues(player, *identity);
    SendROStatusToClient(player);
    identity->IsSkillSPCostsSent = false;
    ReassertFollowersMaxHealth(player);
    LOG_DEBUG("module.ROWOW", "ROWOWMod::OnROMetaBonusChanged: player {} ({}): the RO status worked out again with the new Meta vector (refresh {})",
        player->GetName(), player->GetGUID().GetCounter(), identity->MetaBonusRefreshes);
}

float ROWOWMod::MetaOwnerTotal(Unit const* follower, MWMetaStat stat) const
{
    // A player-owned RO follower (homunculus, mercenary): its master's total, the master in the RO form (MetaTotal's guard).  Not the core's
    // GetMetaControllerBonus: a mercenary is no owned summon of the core's, and the master is RO's own link (ROWOWFollowerOwner)
    if (follower == nullptr || follower->IsCreature() == false || IsROFollower(follower) == false)
        return 0.f;
    return MetaTotal(GetFollowerMaster(follower), stat);
}

void ROWOWMod::MetaPetDamage(Unit const* src, ROWOWDamage& d)
{
    // 17 PetDamagePct (Q3, Q9: the homunculus and the mercenary; Blitz Beat and the alchemist's summons are the player's own skills): at the very end
    // of battle_calc_attack, before the miss test, so 0 stays 0 and the miss branch is as it was.  RO's swings return before every core damage path
    // (CalculateMeleeDamage), so the core's 17 never sees them: applied once, here
    if (src == nullptr || src->IsCreature() == false)
        return;
    // MW-DEV T1314: the pet keystones' factor (65 on the homunculus and the mercenary, 72 on a charmed monster and on one gone berserk), in the same place
    if (float const keys = MWMetaPetKeys::GetDamageFactor(src); keys != 1.f)
    {
        d.Damage = int64(double(d.Damage) * keys);
        d.Damage2 = int64(double(d.Damage2) * keys);
    }
    if (IsROFollower(src) == false)
        return;
    Player* master = GetFollowerMaster(src);
    ROWOWIdentity* identity = master != nullptr ? master->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") : nullptr;
    if (identity == nullptr || identity->IsInForm == false)
        return;
    int64 const pre = d.Damage + d.Damage2;
    if (float const total = MetaTotal(master, MW_META_STAT_PET_DAMAGE_PCT); total != 0.f)
    {
        d.Damage = int64(MetaScale(double(d.Damage), total));
        d.Damage2 = int64(MetaScale(double(d.Damage2), total));
    }
    identity->MetaLastPetDamagePre = pre;
    identity->MetaLastPetDamagePost = d.Damage + d.Damage2;
    identity->MetaLastPetFollowerType = GetFollowerType(src);
    ++identity->MetaPetAttacks;
}

uint32 ROWOWMod::FollowerMetaMaxHP(Unit const* md, uint32 maxHP) const
{
    // 48 PetMaxHealthPct: RO's max HP x the master's factor (floor, at least 1).  Only what SetMaxHealth gets
    float const total = MetaOwnerTotal(md, MW_META_STAT_PET_MAX_HEALTH_PCT);
    if (total == 0.f)
        return maxHP;
    return std::max<uint32>(1, uint32(MetaScale(double(maxHP), total)));
}

void ROWOWMod::ApplyFollowerMaxHealth(Creature* md, uint32 roMaxHP)
{
    uint32 const maxHP = FollowerMetaMaxHP(md, roMaxHP);
    if (md->GetMaxHealth() != maxHP)
        md->SetMaxHealth(maxHP);
    if (md->GetHealth() > maxHP)
        md->SetHealth(maxHP);
}

int32 ROWOWMod::MetaCritChancePreview(Unit* attacker, Unit const* target)
{
    if (attacker == nullptr || target == nullptr || GetROStatus(attacker) == nullptr || GetROStatus(target) == nullptr)
        return 0;
    ROWOWDamage wd;
    int32 chance = 0;
    IsAttackCritical(wd, attacker, target, 0, 0, true, &chance);
    return chance;
}

void ROWOWMod::ReassertFollowersMaxHealth(Player* sd)
{
    // H1 fallback (Q3): after the core's pass over the controlled units (it ran before the hook), each follower's max HP as RO and 48 make it
    for (ROWOWFollower const* fd : { static_cast<ROWOWFollower const*>(GetHomunculus(sd)), static_cast<ROWOWFollower const*>(GetMercenary(sd)) })
    {
        if (fd == nullptr)
            continue;
        Creature* md = GetFollowerCreature(sd, *fd);
        ROWOWStatus const* status = md != nullptr ? GetROStatus(md) : nullptr;
        if (status != nullptr)
            ApplyFollowerMaxHealth(md, status->MaxHP);
    }
}

// ======================================================================================================================================================
// MW-DEV4 36-X10 (Lane RO; scratch/lane/36x10/PLAN-36X10.md, research 36 R1.6 and D1707, the Integrator's rulings Q1-Q8): the seven Meta keystone
// mechanics in Ragnarok combat.  21, 23, 27 and 30 were dropped (T1192); 24 is EverQuest AA 64004 and its RO part is retired
// ======================================================================================================================================================

namespace
{
    // The GM swing print (.ro battle): no per-cast latch is read inside it (memory only; this thread)
    thread_local int32 BattleSimulationDepth = 0;

    // The research numbers, each the fallback of its registry name (36-X3 fills the registry from the MetaMech* systemconfigs rows)
    int32 constexpr META_MECH_ELEMENTAL_PCT_PER_STACK = 10;
    int32 constexpr META_MECH_ELEMENTAL_MAX_STACKS = 10;
    int32 constexpr META_MECH_RETRIBUTIVE_PCT = 40;
    int32 constexpr META_MECH_RETRIBUTIVE_RADIUS_YARDS = 8;
    int32 constexpr META_MECH_RETRIBUTIVE_ARC_DEGREES = 180; // Grid v2: in front of the blocker
    int32 constexpr META_MECH_BATTLEMAGE_COOLDOWN_PCT = 150;
    int32 constexpr META_MECH_BATTLEMAGE_SP_PCT_PER_STRIKE = 1;
    int32 constexpr META_MECH_BATTLEMAGE_RANGE_CELLS = 2; // plan Q4: WoW's 5 yard reach at RO's cell
    int32 constexpr META_MECH_CONTINUED_SUFFERING_EXTEND_MS = 3000;
    int32 constexpr META_MECH_CONTINUED_SUFFERING_CONSUMED_MS = 3000; // Grid v2: effects with this much already run are picked first
    int32 constexpr META_MECH_DESPERATE_HEALTH_PCT = 20;
    uint64 constexpr META_MECH_LATCH_MS = 10000; // How long a cast's latch is read: its hits land within it (a ground skill's units included)

    // CQ21 (Grid v2: Holy its own school, the sixth stack aura): a Ragnarok element as the mechanic's element (0 fire, 1 cold, 2 nature, 3 shadow,
    // 4 arcane, 5 holy), -1 for none (Neutral builds nothing)
    int32 GetElementalBalanceIndex(int32 element)
    {
        switch (element)
        {
            case ROWOW_ELEMENT_FIRE: return 0;
            case ROWOW_ELEMENT_WATER: return 1;
            case ROWOW_ELEMENT_WIND:
            case ROWOW_ELEMENT_EARTH:
            case ROWOW_ELEMENT_POISON: return 2;
            case ROWOW_ELEMENT_DARK:
            case ROWOW_ELEMENT_UNDEAD: return 3;
            case ROWOW_ELEMENT_GHOST: return 4;
            case ROWOW_ELEMENT_HOLY: return 5;
            default: return -1;
        }
    }

    int32 constexpr META_MECH_ELEMENTAL_SCHOOLS = 6;
    char const* const ElementalBalanceSpellNames[META_MECH_ELEMENTAL_SCHOOLS] = { "MetaMechElementalBalanceFireSpellId", "MetaMechElementalBalanceColdSpellId",
        "MetaMechElementalBalanceNatureSpellId", "MetaMechElementalBalanceShadowSpellId", "MetaMechElementalBalanceArcaneSpellId",
        "MetaMechElementalBalanceHolySpellId" };
}

ROWOWMod::BattleSimulationScope::BattleSimulationScope()
{
    ++BattleSimulationDepth;
}

ROWOWMod::BattleSimulationScope::~BattleSimulationScope()
{
    --BattleSimulationDepth;
}

bool ROWOWMod::MetaMechHeld(Unit const* unit, MWMetaStat stat) const
{
    // The holder test (D1707): the player's total above 0, in the RO form where the stat is live (MetaTotal), and the registry filled (empty: mod-everquest
    // off or 36-X3 not in, so no mechanic is held)
    return MWMetaMechanics::IsFilled() == true && MetaTotal(unit, stat) > 0.f;
}

int32 ROWOWMod::MetaMechParam(MWMetaStat stat, char const* name, int32 fallback) const
{
    // A mechanic's number from the registry; a name the filled registry lacks is logged once (a name 36-X3 spells otherwise shows at once) and the
    // research value is used
    if (MWMetaMechanics::HasMechanicParam(uint8(stat), name) == true)
        return MWMetaMechanics::GetMechanicParam(uint8(stat), name, fallback);
    if (MWMetaMechanics::IsFilled() == true)
    {
        static std::mutex loggedLock;
        static std::unordered_set<std::string> logged;
        std::lock_guard<std::mutex> guard(loggedLock);
        if (logged.insert(name).second == true)
            LOG_ERROR("module.ROWOW", "ROWOWMod::MetaMechParam: the Meta mechanics registry has no '{}' (stat {}): the research value {} is used", name,
                uint32(stat), fallback);
    }
    return fallback;
}

bool ROWOWMod::IsMetaHarmfulSkill(uint16 skillID) const
{
    // Grid v2's "offensive" / "harmful" / "damage" ability (Q2 under Grid v2): a skill that deals damage: a weapon, magic or misc attack that isn't
    // NoDamage, cast at an enemy (INF_ATTACK_SKILL), on the ground (Storm Gust, Meteor Storm) or around the caster (Frost Nova, Magnum Break); never a
    // support skill (Heal, Blessing: Heal is NoDamage, Blessing support)
    ROWOWSkill const* skill = GetSkill(skillID);
    if (skill == nullptr || skill->NK[ROWOW_NK_NODAMAGE] == true || (skill->Inf & ROWOW_INF_SUPPORT_SKILL) != 0)
        return false;
    if (skill->AttackType != ROWOW_BF_WEAPON && skill->AttackType != ROWOW_BF_MAGIC && skill->AttackType != ROWOW_BF_MISC)
        return false;
    return (skill->Inf & (ROWOW_INF_ATTACK_SKILL | ROWOW_INF_GROUND_SKILL | ROWOW_INF_SELF_SKILL)) != 0;
}

bool ROWOWMod::IsMetaModulePet(Player const* player, Creature const* creature) const
{
    // 22 Unstable Companion (D1735, CQ20 / O-235): the player's homunculus and mercenary are its pets; a taming pet and a charmed creature are not.  The
    // trigger, rearm and blast are mod-everquest's (36-X3, D1718) on the core OnDamage hook, which RO damage reaches through Unit::DealDamage
    if (IsEnabled == false || player == nullptr || creature == nullptr || IsROFollower(creature) == false)
        return false;
    int32 const type = GetFollowerType(creature);
    return (type == ROWOW_BL_HOM || type == ROWOW_BL_MER) && GetFollowerMaster(creature) == player;
}

void ROWOWMod::CollectMetaModulePets(Player* player, std::vector<Creature*>& pets) const
{
    // MW-DEV T1314 (76 Exchange Suffering): the same two, from their master
    if (IsEnabled == false || player == nullptr)
        return;
    for (int32 followerType : { ROWOW_BL_HOM, ROWOW_BL_MER })
        if (ROWOWFollower const* fd = GetFollower(player, followerType))
            if (Creature* md = GetFollowerCreature(player, *fd); md != nullptr && md->IsAlive() == true)
                pets.push_back(md);
}

void ROWOWMod::MetaMechOnCastEnd(Player* sd, uint16 skillID, uint16 skillLevel)
{
    // The cast went through (its costs were paid): the latch for its hits, made once here, as mod-everquest prices an EverQuest spell at its cast
    ROWOWIdentity* identity = sd != nullptr ? sd->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") : nullptr;
    ROWOWSkill const* skill = GetSkill(skillID);
    if (identity == nullptr || skill == nullptr)
        return;
    if (sLog->ShouldLog("module.ROWOW", LOG_LEVEL_DEBUG) == true) // (the cost it was charged: 31's free SP shows here)
        LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaMechOnCastEnd: {} skill {} level {}: the cast's latch (SP cost {}, SP now {})", sd->GetName(), skillID,
            skillLevel, SkillGetRequirement(sd, skillID, skillLevel).SP, sd->GetPower(SPPower(sd)));
    uint64 const now = GetTick();
    for (auto itr = identity->MetaCastLatches.begin(); itr != identity->MetaCastLatches.end();)
        itr = now > itr->second.Tick + META_MECH_LATCH_MS ? identity->MetaCastLatches.erase(itr) : std::next(itr);
    ROWOWIdentity::MetaCastLatch& latch = identity->MetaCastLatches[skillID];
    latch = ROWOWIdentity::MetaCastLatch();
    latch.Tick = now;

    // 20 Elemental Balance (Grid v2 node 361): a magic skill of a mapped element (a direct, targeted or area damage ability: RO's magic attacks, Holy
    // among them) is paid the stacks of every other element and spends them, and builds a stack of its own (20 s, the aura's; up to 10)
    if (skill->AttackType == ROWOW_BF_MAGIC && IsMetaHarmfulSkill(skillID) == true && MetaMechHeld(sd, MW_META_STAT_ELEMENTAL_BALANCE) == true)
    {
        int32 const index = GetElementalBalanceIndex(ROWOWSkill::GetLevelValue(skill->Element, skillLevel));
        if (index >= 0)
        {
            uint32 stacks = 0;
            for (int32 i = 0; i < META_MECH_ELEMENTAL_SCHOOLS; i++)
            {
                uint32 spellID = uint32(MetaMechParam(MW_META_STAT_ELEMENTAL_BALANCE, ElementalBalanceSpellNames[i], 0));
                if (i == index || spellID == 0)
                    continue;
                if (Aura* aura = sd->GetAura(spellID, sd->GetGUID()))
                {
                    stacks += aura->GetStackAmount();
                    sd->RemoveAurasDueToSpell(spellID);
                }
            }
            latch.ElementalPct = int32(stacks) * MetaMechParam(MW_META_STAT_ELEMENTAL_BALANCE, "MetaMechElementalBalanceDamagePercentPerStack",
                META_MECH_ELEMENTAL_PCT_PER_STACK);
            uint32 ownSpellID = uint32(MetaMechParam(MW_META_STAT_ELEMENTAL_BALANCE, ElementalBalanceSpellNames[index], 0));
            if (ownSpellID != 0)
            {
                int32 const maxStacks = MetaMechParam(MW_META_STAT_ELEMENTAL_BALANCE, "MetaMechElementalBalanceMaxStacks", META_MECH_ELEMENTAL_MAX_STACKS);
                if (Aura* own = sd->GetAura(ownSpellID, sd->GetGUID()))
                {
                    if (int32(own->GetStackAmount()) < maxStacks)
                        own->ModStackAmount(1);
                    else
                        own->RefreshDuration();
                }
                else
                    sd->AddAura(ownSpellID, sd);
            }
            LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaMechOnCastEnd: {} skill {} element index {}: {} stacks paid, {}%", sd->GetName(), skillID, index, stacks,
                latch.ElementalPct);
        }
    }

    // 26 Lucky Strike (Grid v2 node 517): a skill that can crit (IsMetaLuckyStrikeSkill; autoattacks never) cast while the ready buff is up: its first
    // hit that would not crit is made one and spends the buff (MetaMechForceCrit); mod-everquest's update puts the buff back 12 s later (D33)
    if (IsMetaLuckyStrikeSkill(skillID) == true && MetaMechHeld(sd, MW_META_STAT_LUCKY_STRIKE) == true)
    {
        uint32 readySpellID = uint32(MetaMechParam(MW_META_STAT_LUCKY_STRIKE, "MetaMechLuckyStrikeReadySpellId", 0));
        latch.LuckyReady = readySpellID != 0 && sd->HasAura(readySpellID) == true;
        if (latch.LuckyReady == true)
            LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaMechOnCastEnd: {} skill {}: Lucky Strike is ready for its hits", sd->GetName(), skillID);
    }
}

bool ROWOWMod::IsMetaLuckyStrikeSkill(uint16 skillID) const
{
    // 26 (D41, Nathan: "Every weapon skill"): "an ability that can critically hit" is every weapon skill; magic and misc skills never, autoattacks never
    // (skill 0).  The literal reading was the 4 skills whose DamageFlags hold Critical: skill->NK[ROWOW_NK_CRITICAL]
    ROWOWSkill const* skill = GetSkill(skillID);
    return skillID != 0 && skill != nullptr && skill->AttackType == ROWOW_BF_WEAPON;
}

void ROWOWMod::MetaMechDamage(Unit const* src, int32 attackType, uint16 skillID, ROWOWDamage& d) const
{
    // 20: the latch's percent on its magic skill's hits, at the end of battle_calc_attack after 30-M5's 17 (a player's own skill: 17 never applies)
    if (BattleSimulationDepth > 0 || attackType != ROWOW_BF_MAGIC || skillID == 0 || src == nullptr || src->IsPlayer() == false)
        return;
    Player* sd = const_cast<Player*>(src->ToPlayer());
    ROWOWIdentity const* identity = sd->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (identity == nullptr || GetSkillUnitData(sd)->IsAutoCast == true) // (an autospell's hit: no cast of its own paid the stacks)
        return;
    auto const itr = identity->MetaCastLatches.find(skillID);
    if (itr == identity->MetaCastLatches.end() || itr->second.ElementalPct <= 0 || GetTick() > itr->second.Tick + META_MECH_LATCH_MS)
        return;
    int32 const pct = itr->second.ElementalPct;
    int64 const pre = d.Damage + d.Damage2;
    d.Damage = int64(MetaScale(double(d.Damage), float(pct)));
    d.Damage2 = int64(MetaScale(double(d.Damage2), float(pct)));
    LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaMechDamage: {} skill {}: Elemental Balance +{}%, {} -> {}", src->GetName(), skillID, pct, pre,
        d.Damage + d.Damage2);
}

bool ROWOWMod::MetaMechForceCrit(Unit const* src, uint16 skillID)
{
    // 26: asked only for a hit that would not crit.  The cast's first such hit spends the ready buff; it and every later hit of the cast crit
    if (BattleSimulationDepth > 0 || skillID == 0 || src == nullptr || src->IsPlayer() == false)
        return false;
    Player* sd = const_cast<Player*>(src->ToPlayer());
    ROWOWIdentity* identity = sd->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (identity == nullptr || GetSkillUnitData(sd)->IsAutoCast == true) // (an autospell's hit: never Lucky Strike's, Lane Two's review F1)
        return false;
    auto const itr = identity->MetaCastLatches.find(skillID);
    if (itr == identity->MetaCastLatches.end() || GetTick() > itr->second.Tick + META_MECH_LATCH_MS)
        return false;
    ROWOWIdentity::MetaCastLatch& latch = itr->second;
    if (latch.CritForced == false)
    {
        uint32 readySpellID = uint32(MetaMechParam(MW_META_STAT_LUCKY_STRIKE, "MetaMechLuckyStrikeReadySpellId", 0));
        if (latch.LuckyReady == false || readySpellID == 0 || sd->HasAura(readySpellID) == false)
            return false;
        latch.LuckyReady = false;
        latch.CritForced = true;
        sd->RemoveAurasDueToSpell(readySpellID);
        LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaMechForceCrit: {} skill {}: Lucky Strike spent", sd->GetName(), skillID);
    }
    LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaMechForceCrit: {} skill {}: a hit forced to crit (Lucky Strike)", sd->GetName(), skillID);
    return true;
}

bool ROWOWMod::IsMetaBattlemageSkill(uint16 skillID, int32 skillLevel) const
{
    // 28 Battlemage (Grid v2 node 313): an offensive skill (INF_ATTACK_SKILL, any attack type) with a non-instant base cast time
    ROWOWSkill const* skill = GetSkill(skillID);
    if (skill == nullptr || IsMetaHarmfulSkill(skillID) == false)
        return false;
    if (skillLevel > 0)
        return ROWOWSkill::GetLevelValue(skill->CastTime, uint16(skillLevel)) > 0;
    for (int32 castTime : skill->CastTime)
        if (castTime > 0)
            return true;
    return false;
}

int32 ROWOWMod::MetaMechCastTime(Unit const* src, uint16 skillID, uint16 skillLevel, int32 casttime) const
{
    // 28 Battlemage (Grid v2 node 313): an offensive skill with a cast time is instant (before 30-M5's 9 factor, so it stays 0)
    if (casttime <= 0 || src == nullptr || src->IsPlayer() == false || IsMetaBattlemageSkill(skillID, skillLevel) == false)
        return casttime;
    if (MetaMechHeld(src, MW_META_STAT_CLOSE_QUARTERS_CASTING) == false)
        return casttime;
    LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaMechCastTime: {} skill {} level {}: Battlemage, cast time {} -> 0", src->GetName(), skillID, skillLevel, casttime);
    return 0;
}

int32 ROWOWMod::MetaMechRange(Unit const* unit, uint16 skillID, uint16 skillLevel, int32 range) const
{
    // 28: the same skills' range is melee
    if (range <= META_MECH_BATTLEMAGE_RANGE_CELLS || unit == nullptr || unit->IsPlayer() == false || IsMetaBattlemageSkill(skillID, skillLevel) == false)
        return range; // (the cast's level, as MetaMechCastTime's: the same skills instant and melee; Lane Two's note N1)
    if (MetaMechHeld(unit, MW_META_STAT_CLOSE_QUARTERS_CASTING) == false)
        return range;
    return META_MECH_BATTLEMAGE_RANGE_CELLS;
}

int32 ROWOWMod::MetaMechCooldown(Unit const* src, uint16 skillID, uint16 skillLevel, int32 cooldown) const
{
    // 28: 150% of the skill's base cast time onto its cooldown, after 46's factor (so 46 doesn't scale it), also for a skill with no cooldown of its own
    ROWOWSkill const* skill = GetSkill(skillID);
    if (src == nullptr || src->IsPlayer() == false || skill == nullptr || IsMetaBattlemageSkill(skillID, skillLevel) == false)
        return cooldown;
    int32 const baseCastTime = ROWOWSkill::GetLevelValue(skill->CastTime, skillLevel);
    if (MetaMechHeld(src, MW_META_STAT_CLOSE_QUARTERS_CASTING) == false)
        return cooldown;
    int32 const total = std::max(0, cooldown) + baseCastTime * MetaMechParam(MW_META_STAT_CLOSE_QUARTERS_CASTING, "MetaMechCloseQuartersCooldownFromBaseCastTimePercent",
        META_MECH_BATTLEMAGE_COOLDOWN_PCT) / 100;
    LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaMechCooldown: {} skill {} level {}: Battlemage, cooldown {} -> {} (base cast time {})", src->GetName(), skillID,
        skillLevel, cooldown, total, baseCastTime);
    return total;
}

void ROWOWMod::MetaMechOnAutoAttack(Unit* src, Unit* target, ROWOWDamage const& wd)
{
    // A player's landed normal attack (battle_weapon_attack's hit): 28's SP and 29's extension
    if (src == nullptr || target == nullptr || src->IsPlayer() == false || wd.DmgLv != ROWOW_ATK_DEF || wd.Damage + wd.Damage2 <= 0)
        return;
    if (MetaMechHeld(src, MW_META_STAT_CLOSE_QUARTERS_CASTING) == true)
    {
        // 28 (node 313's RO line): 1% of the max SP for each landed autoattack
        // (in hundredths, the remainder carried: 1% of a 40 SP pool is 0.4, so every third hit or so gives 1)
        uint32 const maxSP = src->GetMaxPower(SPPower(src));
        ROWOWIdentity* identity = src->ToPlayer()->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        int64 const hundredths = int64(maxSP) * MetaMechParam(MW_META_STAT_CLOSE_QUARTERS_CASTING, "MetaMechCloseQuartersManaPercentPerStrike",
            META_MECH_BATTLEMAGE_SP_PCT_PER_STRIKE) + (identity != nullptr ? identity->MetaMechSPCarry : 0);
        int64 const sp = hundredths / 100;
        if (identity != nullptr)
            identity->MetaMechSPCarry = int32(hundredths % 100);
        if (sp > 0 && src->GetPower(SPPower(src)) < maxSP)
        {
            StatusHeal(src, 0, sp, 1, src, 0);
            LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaMechOnAutoAttack: {}: Battlemage gives {} SP (max {})", src->GetName(), sp, maxSP);
        }
    }
    MetaMechExtendDot(src, target);
}

void ROWOWMod::MetaMechExtendDot(Unit* src, Unit* target)
{
    // 29 Continued Suffering (Grid v2 node 391): a landed melee or ranged physical single-target attack (an autoattack, or a weapon skill's hit that isn't
    // a splash) lengthens one of the player's own Poison, Bleeding or Burning on the target by 3 s: one that has run 3 s or more first, then the soonest
    // to run out.  The remaining time never goes past the status's whole length
    if (BattleSimulationDepth > 0 || src == nullptr || target == nullptr || src->IsPlayer() == false || MetaMechHeld(src, MW_META_STAT_LINGERING_WOUNDS) == false)
        return;
    ROWOWStatusChange* sc = GetStatusChange(target);
    if (sc == nullptr)
        return;
    uint64 const now = GetTick();
    uint64 const consumedFirst = uint64(MetaMechParam(MW_META_STAT_LINGERING_WOUNDS, "MetaMechLingeringWoundsPriorityConsumedInMS", META_MECH_CONTINUED_SUFFERING_CONSUMED_MS));
    int32 bestType = ROWOW_SC_NONE;
    ROWOWStatusChangeEntry* best = nullptr;
    bool bestConsumed = false;
    for (int32 type : { ROWOW_SC_POISON, ROWOW_SC_BLEEDING, ROWOW_SC_BURNING })
    {
        ROWOWStatusChangeEntry* sce = sc->GetSCE(type);
        if (sce == nullptr || sce->SourceGUID != src->GetGUID() || sce->EndTime <= now || sce->Duration == 0)
            continue;
        uint64 const remaining = sce->EndTime - now;
        bool const consumed = sce->Duration >= remaining + consumedFirst;
        if (best == nullptr || (consumed == true && bestConsumed == false) || (consumed == bestConsumed && sce->EndTime < best->EndTime))
        {
            best = sce;
            bestType = type;
            bestConsumed = consumed;
        }
    }
    if (best == nullptr)
        return;
    uint64 const remaining = best->EndTime - now;
    uint64 const extend = std::min<uint64>(uint64(MetaMechParam(MW_META_STAT_LINGERING_WOUNDS, "MetaMechLingeringWoundsExtendInMS",
        META_MECH_CONTINUED_SUFFERING_EXTEND_MS)), best->Duration > remaining ? best->Duration - remaining : 0);
    if (extend == 0)
        return;
    best->Val4 += int32(extend); // The remaining time its ticks count down
    best->EndTime += extend;
    if (ROWOWStatusChangeDB const* scdb = GetStatusChangeDB(bestType))
        ShowStatusChangeIcon(target, *scdb, *best);
    LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaMechExtendDot: {} extends status {} on {} by {} ms ({} ms left of {}, run {} first: {})", src->GetName(), bestType,
        target->GetName(), extend, best->EndTime - now, best->Duration, consumedFirst, bestConsumed == true ? "yes" : "no");
}

void ROWOWMod::MetaMechOnBlock(Unit* blocker, Unit* attacker, int64 blocked)
{
    // 25 Retributive Block (Grid v2 node 477, Q10): an Auto Guard block ("Guarded (RO)") deals 40% of the blocked damage as holy damage to every enemy
    // within 8 yards in front of the blocker (MetaMechRetributiveBlockArcInDegrees, 180).  RO's damage: the holy element against each one's defense element (battle_attr_fix), shown on it (battle_fix_damage).  Dealt just after
    // the hit's calculation (an event), so no unit dies inside it
    if (BattleSimulationDepth > 0 || blocker == nullptr || blocker->IsPlayer() == false || blocked <= 0 || MetaMechHeld(blocker, MW_META_STAT_RETRIBUTIVE_BLOCK) == false)
        return;
    int64 const damage = blocked * MetaMechParam(MW_META_STAT_RETRIBUTIVE_BLOCK, "MetaMechRetributiveBlockDamagePercent", META_MECH_RETRIBUTIVE_PCT) / 100;
    float const radius = float(MetaMechParam(MW_META_STAT_RETRIBUTIVE_BLOCK, "MetaMechRetributiveBlockRadiusInYards", META_MECH_RETRIBUTIVE_RADIUS_YARDS));
    float const arc = float(MetaMechParam(MW_META_STAT_RETRIBUTIVE_BLOCK, "MetaMechRetributiveBlockArcInDegrees", META_MECH_RETRIBUTIVE_ARC_DEGREES)) *
        float(M_PI) / 180.f;
    if (damage <= 0 || radius <= 0.f)
        return;
    std::vector<ObjectGuid> targetGUIDs;
    MapForEachInRange(blocker, int32(std::ceil(radius)) + 1, [this, blocker, radius, arc, &targetGUIDs](Unit* unit)
    {
        if (unit == blocker || unit->IsAlive() == false || blocker->GetDistance(unit) > radius || blocker->HasInArc(arc, unit) == false ||
            BattleCheckTarget(blocker, unit, ROWOW_BCT_ENEMY) <= 0)
            return 0;
        targetGUIDs.push_back(unit->GetGUID());
        return 1;
    });
    (void)attacker;
    if (targetGUIDs.empty() == true)
        return;
    blocker->m_Events.AddEventAtOffset([this, blocker, targetGUIDs, damage]()
    {
        for (ObjectGuid const& guid : targetGUIDs)
        {
            Unit* unit = ObjectAccessor::GetUnit(*blocker, guid);
            if (unit == nullptr || unit->IsInWorld() == false || unit->IsAlive() == false || unit->GetMap() != blocker->GetMap())
                continue;
            ROWOWStatus const* tstatus = GetROStatus(unit);
            int64 dealt = BattleAttrFix(blocker, unit, damage, ROWOW_ELEMENT_HOLY, tstatus != nullptr ? tstatus->DefElement : ROWOW_ELEMENT_NEUTRAL,
                tstatus != nullptr ? tstatus->ElementLevel : 1, 0);
            if (dealt > 0)
                BattleFixDamage(blocker, unit, dealt, 0);
            LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaMechOnBlock: {} deals {} holy ({} before the element) to {}", blocker->GetName(), dealt, damage, unit->GetName());
        }
    }, Milliseconds(1));
}

bool ROWOWMod::IsMetaMechSPFree(Player const* sd, uint16 skillID) const
{
    // 31 Desperate Casting (D1729, CQ26): below 20% health a harmful skill costs no SP (its HP, zeny, items, ammunition, gems and spheres are still paid)
    if (sd == nullptr || sd->GetMaxHealth() == 0 || IsMetaHarmfulSkill(skillID) == false || MetaMechHeld(sd, MW_META_STAT_DESPERATE_CASTING) == false)
        return false;
    // Not the self-cast counter stances (the Integrator's ruling on F7, Lane Two's review): they wait for an attack rather than being cast at one
    if (skillID == ROWOW_SKILL_AS_POISONREACT || skillID == ROWOW_SKILL_KN_AUTOCOUNTER || skillID == ROWOW_SKILL_TK_COUNTER)
        return false;
    return uint64(sd->GetHealth()) * 100 < uint64(sd->GetMaxHealth()) * uint64(MetaMechParam(MW_META_STAT_DESPERATE_CASTING,
        "MetaMechDesperateCastingHealthPercent", META_MECH_DESPERATE_HEALTH_PCT));
}

// T1314 (Lane RO, 2026-12-22): the Meta Keystones 64 Blood Pact, 66 Reckless Swings and 68 Careful Strikes.  The shared rules are the core's (MWMetaMelee.h)

bool ROWOWMod::IsMetaBloodPact(Unit const* unit) const
{
    return MetaMechHeld(unit, MW_META_STAT_BLOOD_PACT);
}

int64 ROWOWMod::GetMetaBloodPactHP(Unit const* unit, int64 sp) const
{
    return sp <= 0 ? 0 : int64(MWMetaMelee::GetHealthCost(unit, POWER_RO_SP, uint32(std::min<int64>(sp, INT32_MAX))));
}

bool ROWOWMod::CanPaySkillSP(Unit const* unit, int32 sp, int32 hpCost) const
{
    // A skill's SP cost, or for a holder of 64 the HP that pay it (beside the skill's own HP cost), which must leave some
    if (sp <= 0)
        return true;
    if (IsMetaBloodPact(unit) == true)
        return int64(unit->GetHealth()) > GetMetaBloodPactHP(unit, sp) + std::max(0, hpCost);
    return int32(unit->GetPower(SPPower(unit))) >= sp;
}

void ROWOWMod::PaySkillSP(Unit* unit, int32 sp)
{
    if (sp <= 0)
        return;
    if (IsMetaBloodPact(unit) == true)
    {
        // As a skill's own HP cost: a plain loss, down to 1 if the HP were lost while casting
        uint32 const hp = uint32(GetMetaBloodPactHP(unit, sp));
        LOG_DEBUG("module.ROWOW", "ROWOWMod::PaySkillSP: {}: Blood Pact, {} SP paid with {} HP of {}", unit->GetName(), sp, hp, unit->GetHealth());
        unit->SetHealth(unit->GetHealth() > hp ? unit->GetHealth() - hp : 1);
        return;
    }
    uint32 const have = unit->GetPower(SPPower(unit));
    unit->SetPower(SPPower(unit), have > uint32(sp) ? have - uint32(sp) : 0);
    if (Player* player = unit->ToPlayer())
        MarkSPUse(player); // The five second rule SP regen
}

bool ROWOWMod::IsMetaCarefulHit(Unit const* src, int32 flag) const
{
    // 68: a melee weapon hit (short range), an attack's or a skill's
    return src != nullptr && (flag & ROWOW_BF_WEAPON) != 0 && (flag & ROWOW_BF_SHORT) != 0 && (flag & ROWOW_BF_LONG) == 0 && MetaMechHeld(src, MW_META_STAT_LOCK_IN) == true &&
        MWMetaMelee::HoldsCarefulStrikes(src) == true;
}

void ROWOWMod::MetaMechOnSkillHit(Unit* src, Unit* target, uint16 skillID, uint16 skillLevel, int32 flag, int64 damage)
{
    // 66: a single-target melee skill's landed hit (the caller left out splashes and ground units); not an area skill's main hit, nor an autospell's
    if (BattleSimulationDepth > 0 || skillID == 0 || damage <= 0 || (flag & ROWOW_BF_SHORT) == 0 || src == target || src->IsPlayer() == false ||
        MetaMechHeld(src, MW_META_STAT_RECKLESS_SWINGS) == false || SkillGetSplash(skillID, skillLevel) != 0 || IsMetaHarmfulSkill(skillID) == false)
        return;
    Player* sd = src->ToPlayer();
    if (GetSkillUnitData(sd)->IsAutoCast == true)
        return;
    // Just after the hit (as 25's), so no unit dies inside its calculation
    sd->m_Events.AddEventAtOffset([this, sd, struck = target->GetGUID(), dealt = uint32(std::min<int64>(damage, INT32_MAX))]()
    {
        MWMetaMelee::DealRecklessSwing(sd, struck, dealt, SPELL_SCHOOL_MASK_NORMAL, [this, sd](Unit* unit)
        {
            return BattleCheckTarget(sd, unit, ROWOW_BCT_ENEMY) > 0;
        });
    }, Milliseconds(1));
}
