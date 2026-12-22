//  Author: Nathan Handley (nathanhandley@protonmail.com)
//  Copyright (c) 2025 Nathan Handley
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

// MW-DEV T1314: the Meta keystones 67 Channeler's Focus, 69 Mindful Steps, 70 Astral Oscillation and 74 All for Others in Ragnarok combat.  The numbers, the
// step of 70 and 67's factor are the core's (PlayerMetaCast.cpp), the stacks are the aura mod-everquest builds in every world.  69 is one test in
// StatusCalcSpeed (ROWOW_StatusCalc.cpp): only a Sage's Free Cast lets anyone move while casting, and that slowly

#include "Player.h"
#include "ROWOW.h"
#include <algorithm>

int32 ROWOWMod::MetaKeysCastTime(Unit const* src, uint16 skillID, int32 casttime) const
{
    // A player's own cast with a time only: an instant skill (0 or -1) stays one
    if (casttime <= 0 || src == nullptr || src->IsPlayer() == false)
        return casttime;
    bool const others = MetaMechHeld(src, MW_META_STAT_ALL_FOR_OTHERS);
    if (others == false && MetaMechHeld(src, MW_META_STAT_ASTRAL_OSCILLATION) == false)
        return casttime;
    bool isHeal = false;
    switch (skillID)
    {
        case ROWOW_SKILL_AL_HEAL:
        case ROWOW_SKILL_PR_SANCTUARY:
        case ROWOW_SKILL_AM_POTIONPITCHER:
        case ROWOW_SKILL_CR_SLIMPITCHER:
            isHeal = true;
            break;
        default:
            break;
    }
    int32 const scaled = std::max(1, int32(double(casttime) * double(src->ToPlayer()->GetMetaKeystoneCastFactor(isHeal)) + 0.5));
    LOG_DEBUG("module.ROWOW", "ROWOWMod::MetaKeysCastTime: {} skill {}{}: cast time {} -> {}", src->GetName(), skillID, isHeal == true ? " (heals)" : "", casttime, scaled);
    return scaled;
}

void ROWOWMod::MetaKeysFocusDamage(Unit const* src, ROWOWDamage& d) const
{
    if (src == nullptr || src->IsPlayer() == false || MetaMechHeld(src, MW_META_STAT_CHANNELERS_FOCUS) == false)
        return;
    double const factor = double(src->ToPlayer()->GetMetaFocusDamageFactor());
    // A hit of 1 stays one: 0 is a miss right after this
    if (d.Damage > 0)
        d.Damage = std::max<int64>(1, int64(double(d.Damage) * factor + 0.5));
    if (d.Damage2 > 0)
        d.Damage2 = std::max<int64>(1, int64(double(d.Damage2) * factor + 0.5));
}

bool ROWOWMod::IsMetaKeysOwnHealBlocked(Unit const* healer, Unit const* target) const
{
    return target != nullptr && target->IsPlayer() == true && target->ToPlayer()->IsMetaOwnHealBlocked(healer) == true;
}
