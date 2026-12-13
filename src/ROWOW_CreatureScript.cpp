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
#include "EventMap.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "MoveSplineInit.h"
#include "ScriptMgr.h"
#include "ScriptedCreature.h"
#include "ScriptedGossip.h"

#include "ROWOW.h"

#include <cmath>

using namespace std;

// Ragnarok Online creatures always stand on, and move along, the ground, and an RO monster is run by RO's own AI (ROWOW_Mob.cpp): this script hands it
// the creature's update and the core's calls, and keeps idle creatures snapped to the ground.  WoW's threat and evading don't decide anything for it
class ROWOW_CreatureScript : public CreatureScript
{
public:
    ROWOW_CreatureScript() : CreatureScript("ROWOW_CreatureScript") {}

    struct ROWOW_CreatureScriptAI : public ScriptedAI
    {
        ROWOW_CreatureScriptAI(Creature* creature) : ScriptedAI(creature) {}

        enum Events
        {
            EVENT_GROUND_SNAP_CHECK = 1
        };
        EventMap events;

        bool IsROMonster = false; // An RO monster, not an RO town NPC
        bool IsSpawnSnapPending = false; // Its first ground check since it spawned hasn't run yet (an astral twin's monster gets it even with a target)

        void InitializeAI() override
        {
            // The walking is done by the AI, so the core's random movement can't run alongside it.  The chasing too, so the core doesn't start its
            // own chase on attack
            if (ROWOW->IsEnabled == true)
            {
                me->SetCombatMovement(false);
                TakeOverDefaultMovement();
                IsROMonster = ROWOW->GetROMobID(me) != 0;
            }
            ScriptedAI::InitializeAI();
        }

        void TakeOverDefaultMovement()
        {
            if (me->GetDefaultMovementType() != RANDOM_MOTION_TYPE)
                return;
            me->SetDefaultMovementType(IDLE_MOTION_TYPE);
            me->GetMotionMaster()->Initialize();
        }

        void Reset() override
        {
            events.Reset();
            if (ROWOW->IsEnabled == false)
                return;

            // A respawn into a different entry reloads the core's movement type
            TakeOverDefaultMovement();
            IsROMonster = ROWOW->GetROMobID(me) != 0;
            if (IsROMonster == true)
                ROWOW->MobSpawnReset(me);

            // The first ground check runs on the first update, once the creature is fully in the world
            IsSpawnSnapPending = true;
            events.ScheduleEvent(EVENT_GROUND_SNAP_CHECK, 0ms);
        }

        // Puts a standing creature back on the ground if it has drifted off of it.  The ground found has to be below (or barely above)
        // the creature, so a creature under a low bridge or table isn't put on top of it
        void SnapToGround()
        {
            if (me->IsInWorld() == false || me->isDead() == true)
                return;
            if (me->movespline->Finalized() == false || ROWOW->IsMobMovementBlocked(me, true) == true)
                return;

            // MergedWorlds astral twin of Midgard: a monster there chases on the core's navmesh path (UnitWalkToBL), whose height it keeps while it's
            // after a target, not snapped between its moves.  Its spawn and its idle standing are still snapped (Lane RO review S1).  The twin reads
            // its physical map's RO cells (GetMapGrid folds the twin's id through MapWorlds::GetDataMapId, RO-GRID), so the cells' branch below puts
            // it at the RO cell height as on the physical map (Integrator T1193); the ground search after that branch runs only off the cells
            if (IsSpawnSnapPending == false && IsROMonster == true && me->GetMap()->IsAstral() == true && me->GetMap()->GetWorldId() == ROWOW_MAP_WORLD)
            {
                ROWOWMobData const* mob = ROWOW->GetMobData(me);
                if (mob->IsWalking == true || mob->TargetID.IsEmpty() == false || mob->TargetToID.IsEmpty() == false || mob->AttackTargetID.IsEmpty() == false)
                    return;
            }
            IsSpawnSnapPending = false;

            // On a walkable RO cell the floor is the cell's (the one nearest its GAT ground), not the first surface over the creature's own height,
            // which a creature standing in a bush or tree climbed one branch at a time.  An NPC (not a monster) stands on its cell's RO ground even
            // where RO can't walk: the furniture it's placed on, as RO's client clicks it there.  The first surface under 3 yards over it put
            // lhz_cube's Drawer on a candlestick over the nightstand, its Status Light down on the nightstand, and its Chemicals (on a ledge in the
            // wall, with nothing under it) 26 yards down under the floor, out of the click's reach (Nathan 2026-11-18)
            if (ROWOWMapGrid const* mapGrid = ROWOW->GetMapGrid(me->GetMapId()); mapGrid != nullptr)
            {
                int32 cellX = mapGrid->GetCellX(me->GetPositionY());
                int32 cellY = mapGrid->GetCellY(me->GetPositionX());
                if (mapGrid->IsCellInGrid(cellX, cellY) == true && (mapGrid->IsCellWalkable(cellX, cellY) == true || IsROMonster == false))
                {
                    float floorZ = ROWOW->GetCellFloorZ(me, *mapGrid, cellX, cellY, me->GetPositionX(), me->GetPositionY());
                    if (std::fabs(floorZ - me->GetPositionZ()) > ROWOW->ConfigGroundSnapTolerance)
                        me->NearTeleportTo(me->GetPositionX(), me->GetPositionY(), floorZ, me->GetOrientation());
                    return;
                }
            }
            float groundZ = 0;
            if (ROWOW->GetGroundZ(me, me->GetPositionX(), me->GetPositionY(), me->GetPositionZ(), groundZ) == false)
                return;
            if (groundZ > me->GetPositionZ() + ROWOW->ConfigMoveMaxRisePerStep)
            {
                if (ROWOW->GetGroundZ(me, me->GetPositionX(), me->GetPositionY(), me->GetPositionZ(), 0.5f, groundZ) == false)
                    return;
            }
            if (std::fabs(groundZ - me->GetPositionZ()) <= ROWOW->ConfigGroundSnapTolerance)
                return;
            me->NearTeleportTo(me->GetPositionX(), me->GetPositionY(), groundZ, me->GetOrientation());
        }

        void UpdateAI(uint32 diff) override
        {
            if (ROWOW->IsEnabled == false)
            {
                ScriptedAI::UpdateAI(diff);
                return;
            }

            events.Update(diff);
            while (uint32 eventId = events.ExecuteEvent())
            {
                if (eventId == EVENT_GROUND_SNAP_CHECK)
                {
                    SnapToGround();
                    events.ScheduleEvent(EVENT_GROUND_SNAP_CHECK, Milliseconds(ROWOW->ConfigGroundSnapCheckIntervalInMS));
                }
            }
            if (IsROMonster == true)
                ROWOW->MobUpdate(me, diff);
            else
                ScriptedAI::UpdateAI(diff);
        }

        bool CanAIAttack(Unit const* target) const override
        {
            // The RO target rules the WoW threat list doesn't know (a Rogue in Gangster's Paradise): a target that fails them is dropped
            return ROWOW->IsEnabled == false || ROWOW->MobCanTarget(me, target) == true;
        }

        // An RO monster looks for its own targets (mob_ai_sub_hard_activesearch)
        void MoveInLineOfSight(Unit* who) override
        {
            if (ROWOW->IsEnabled == false || IsROMonster == false)
                ScriptedAI::MoveInLineOfSight(who);
        }

        void AttackStart(Unit* who) override
        {
            // What the skills call to turn a monster on someone (mob_target)
            if (ROWOW->IsEnabled == true && IsROMonster == true)
            {
                if (who != nullptr)
                    ROWOW->MobTarget(me, who);
                return;
            }
            ScriptedAI::AttackStart(who);
        }

        void EnterEvadeMode(EvadeReason why) override
        {
            // An RO monster never goes home: it drops its target where it stands (mob_unlocktarget) and keeps its HP and statuses.  The skills that
            // call this (Hiding, Ankle Snare's kin) mean that
            if (ROWOW->IsEnabled == true && IsROMonster == true)
            {
                if (me->IsAlive() == true)
                {
                    ROWOW->MobUnlockTarget(me, ROWOWMod::GetTick());
                    ROWOW->MobReleaseCombat(me, ROWOW->GetMobData(me));
                }
                return;
            }
            ScriptedAI::EnterEvadeMode(why);
        }

        void JustDied(Unit* killer) override
        {
            ScriptedAI::JustDied(killer);
            if (ROWOW->IsEnabled == true && IsROMonster == true)
                ROWOW->MobSetDelaySpawn(me);
        }

        bool CanRespawn() override
        {
            return ROWOW->IsEnabled == false || ROWOW->MobCanRespawn(me);
        }
    };

    CreatureAI* GetAI(Creature* creature) const override
    {
        return new ROWOW_CreatureScriptAI(creature);
    }

    bool OnGossipHello(Player* player, Creature* creature) override
    {
        // Clicking an RO NPC in the form starts its script (npc_click), its dialog in the RO NPC window; the converter's gossip (the
        // script's first lines) is left for anyone else.  Shops stay the vendors they are
        if (ROWOW->IsEnabled == false || ROWOW->IsInROForm(player) == false)
            return false;
        ROWOWNpc const* npc = ROWOW->GetCreatureNpc(creature);
        if (npc == nullptr || npc->Script == nullptr || npc->IsShop == true)
            return false;
        CloseGossipMenuFor(player);
        if (ROWOW->PCCantAct(player) == false) // clif_parse_NpcClicked's pc_cant_act2: a script could use up what the trade offers
            ROWOW->StartNpcRun(player, npc);
        return true;
    }
};

void AddROWOWCreatureScripts()
{
    new ROWOW_CreatureScript();
}
