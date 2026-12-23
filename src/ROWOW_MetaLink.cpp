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
#include "MWMetaLink.h"
#include "MWWorlds.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Unit.h"

#include "ROWOW.h"

using namespace std;

// MW-DEV T1314: Ragnarok's part of the Link Meta keystones (core MWMetaLink.h).  The core decides when and to whom; a Ragnarok effect is a status of
// this module's and no aura (its icon is a marker the status puts on), so the core's copies of auras never touch a unit in this form.
// 71 Spreading Misery: Poison, Deadly Poison, Bleeding and Burning, noted as they start (StatusChangeStartPostDelay) unless an area gave them
//    (MetaAreaHarmScope).  One status of a kind runs on a unit, whoever gave it, so a unit that has one is afflicted already
// 73 Protective Inheritance: the timed statuses with an icon that status.yml doesn't flag a debuff and that a dispel would take, with their values
// 75 Life Splash: the homunculus and the mercenary count as pets (IsMetaModulePet)

namespace
{
    thread_local uint32 AreaHarmDepth = 0;

    struct InheritedStatuses : public MWMetaLink::WorldEffects
    {
        struct Status
        {
            int32 Type = 0;
            ROWOWStatusChangeEntry Entry;
        };
        vector<Status> Statuses;
    };

    // What says where its bearer is, whom it is bound to or what it is doing, and so means nothing on another
    bool IsBoundToBearer(int32 type)
    {
        switch (type)
        {
            case ROWOW_SC_HIDING:
            case ROWOW_SC_CLOAKING:
            case ROWOW_SC_TRICKDEAD:
            case ROWOW_SC_AUTOCOUNTER:
            case ROWOW_SC_SAFETYWALL:
            case ROWOW_SC_COMBO:
            case ROWOW_SC_BLADESTOP:
            case ROWOW_SC_NOCHAT:
            case ROWOW_SC_TENSIONRELAX:
            case ROWOW_SC_BERSERK:
            case ROWOW_SC_GOSPEL:
            case ROWOW_SC_BASILICA:
            case ROWOW_SC_MARIONETTE:
            case ROWOW_SC_MARIONETTE2:
            case ROWOW_SC_DEVOTION:
            case ROWOW_SC_RUN:
            case ROWOW_SC_KAIZEL:
            case ROWOW_SC_LONGING:
            case ROWOW_SC_CLOSECONFINE:
            case ROWOW_SC_CLOSECONFINE2:
            case ROWOW_SC_DANCING:
            case ROWOW_SC_JAILED:
            case ROWOW_SC_PNEUMA:
                return true;
            default:
                return false;
        }
    }

    // Its next tick with what is left after it, as a saved status is started again (StoreIdentityStatusChanges)
    bool StartStatusAsItWas(Unit* source, Unit* target, int32 type, ROWOWStatusChangeEntry const& entry)
    {
        uint64 const now = ROWOWMod::GetTick();
        if (entry.EndTime <= now || entry.TimerTime <= now)
            return false;
        return ROWOW->StatusChangeStart(source, target, type, 10000, entry.Val1, entry.Val2, entry.Val3, entry.Val4, int64(entry.TimerTime - now),
            ROWOW_SCSTART_NOAVOID | ROWOW_SCSTART_NOTICKDEF | ROWOW_SCSTART_LOADED | ROWOW_SCSTART_NORATEDEF);
    }

    shared_ptr<MWMetaLink::WorldEffects> TakeEffects(Unit* slain)
    {
        ROWOWStatusChange const* sc = ROWOW->GetStatusChange(static_cast<Unit const*>(slain));
        if (sc == nullptr)
            return nullptr;
        shared_ptr<InheritedStatuses> effects = make_shared<InheritedStatuses>();
        uint64 const now = ROWOWMod::GetTick();
        for (auto const& [type, entry] : sc->EntriesByType)
        {
            ROWOWStatusChangeDB const* scdb = ROWOW->GetStatusChangeDB(type);
            if (scdb == nullptr || scdb->SpellID == 0 || entry.EndTime <= now || entry.TimerTime <= now || scdb->Opt1 != ROWOW_OPT1_NONE || scdb->Look != 0
                || scdb->State.any() == true || scdb->Flag[ROWOW_SCF_DEBUFF] == true || scdb->Flag[ROWOW_SCF_NOREMOVEONDEAD] == true
                || scdb->Flag[ROWOW_SCF_NODISPELL] == true || scdb->Flag[ROWOW_SCF_NOSAVE] == true || IsBoundToBearer(type) == true)
                continue;
            effects->Statuses.push_back({ type, entry });
        }
        return effects->Statuses.empty() == true ? nullptr : effects;
    }

    uint32 GiveEffects(MWMetaLink::WorldEffects const& worldEffects, Unit* /*slain*/, Unit* target)
    {
        ROWOWStatus const* status = ROWOW->GetROStatus(target);
        if (status == nullptr)
            return 0;
        uint32 given = 0;
        for (InheritedStatuses::Status const& inherited : static_cast<InheritedStatuses const&>(worldEffects).Statuses)
        {
            // One it has that is as good or better stays
            ROWOWStatusChange const* sc = ROWOW->GetStatusChange(static_cast<Unit const*>(target));
            if (sc != nullptr)
                if (auto present = sc->EntriesByType.find(inherited.Type); present != sc->EntriesByType.end()
                    && (present->second.Val1 > inherited.Entry.Val1 || present->second.EndTime == 0 || present->second.EndTime >= inherited.Entry.EndTime))
                    continue;
            Unit* source = ObjectAccessor::GetUnit(*target, inherited.Entry.SourceGUID);
            if (StartStatusAsItWas(source != nullptr ? source : target, target, inherited.Type, inherited.Entry) == true)
                ++given;
        }
        return given;
    }

    bool HasHarm(Player const* player, Unit const* target, uint32 harm)
    {
        ROWOWStatusChange const* sc = ROWOW->GetStatusChange(target);
        if (sc == nullptr)
            return false;
        auto entry = sc->EntriesByType.find(int32(harm));
        return entry != sc->EntriesByType.end() && entry->second.SourceGUID == player->GetGUID();
    }

    bool CopyHarm(Player* player, Unit* from, Unit* to, uint32 harm)
    {
        ROWOWStatusChange const* fromSC = ROWOW->GetStatusChange(static_cast<Unit const*>(from));
        ROWOWStatusChange const* toSC = ROWOW->GetStatusChange(static_cast<Unit const*>(to));
        ROWOWStatusChangeDB const* scdb = ROWOW->GetStatusChangeDB(int32(harm));
        ROWOWStatus const* status = ROWOW->GetROStatus(to);
        if (fromSC == nullptr || scdb == nullptr || status == nullptr || (toSC != nullptr && toSC->EntriesByType.count(int32(harm)) != 0))
            return false;
        // The start below asks no resistance, so what a boss never takes is asked here
        if ((status->Mode & ROWOW_MODE_STATUS_IMMUNE) != 0 && scdb->Flag[ROWOW_SCF_BOSSRESIST] == true)
            return false;
        auto entry = fromSC->EntriesByType.find(int32(harm));
        if (entry == fromSC->EntriesByType.end())
            return false;
        // A harm's ticks and the Keystone's steps run from the same moment, and a map updates its players before its creatures: at a step the tick
        // is often due and not yet done.  That harm is not over: the copy ticks at once, as the first one is about to
        ROWOWStatusChangeEntry copy = entry->second;
        copy.TimerTime = std::max<uint64>(copy.TimerTime, ROWOWMod::GetTick() + 1);
        return StartStatusAsItWas(player, to, int32(harm), copy) == true && HasHarm(player, to, harm) == true;
    }

    void AddPets(Player* player, vector<Creature*>& pets)
    {
        for (int32 followerType : { ROWOW_BL_HOM, ROWOW_BL_MER })
            if (ROWOWFollower* follower = ROWOW->GetFollower(player, followerType))
                if (Creature* creature = ROWOW->GetFollowerCreature(player, *follower))
                    pets.push_back(creature);
    }
}

ROWOWMod::MetaAreaHarmScope::MetaAreaHarmScope() { ++AreaHarmDepth; }
ROWOWMod::MetaAreaHarmScope::~MetaAreaHarmScope() { --AreaHarmDepth; }

void ROWOWMod::MetaNoteHarm(Unit* src, Unit* bl, int32 type) const
{
    // 71: from StatusChangeStartPostDelay, once the status is on.  A follower's or a monster's harm is not the player's
    if (AreaHarmDepth != 0 || src == nullptr || src == bl || src->IsPlayer() == false || IsInROForm(src->ToPlayer()) == false)
        return;
    if (type == ROWOW_SC_POISON || type == ROWOW_SC_DPOISON || type == ROWOW_SC_BLEEDING || type == ROWOW_SC_BURNING)
        MWMetaLink::NoteHarm(src->ToPlayer(), bl, MW_WORLD_MIDGARD, uint32(type));
}

void ROWOWMod::RegisterMetaLinkHooks()
{
    MWMetaLink::WorldHooks hooks;
    hooks.hasOwnEffects = true;
    hooks.TakeEffects = &TakeEffects;
    hooks.GiveEffects = &GiveEffects;
    hooks.HasHarm = &HasHarm;
    hooks.CopyHarm = &CopyHarm;
    hooks.AddPets = &AddPets;
    MWMetaLink::SetWorldHooks(MW_WORLD_MIDGARD, hooks);
}
