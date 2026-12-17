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
#include "Player.h"
#include "Unit.h"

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
    // 40 RestorationPowerPct: an SP-restoring skill's SP, the caster's factor (Potion Pitcher's SP, Q8; never natural regen, items or kill gains).  The
    // caster's last one is remembered (GM .ro meta)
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
    if (src == nullptr || src->IsCreature() == false || IsROFollower(src) == false)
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
