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

#include "Configuration/Config.h"
#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"

#include "ROWOW.h"

using namespace std;

class ROWOW_WorldScript : public WorldScript
{
public:
    ROWOW_WorldScript() : WorldScript("ROWOW_WorldScript") {}

    void OnAfterConfigLoad(bool reload) override
    {
        // The config values are read lock-free by the map update threads, so they are only loaded at startup
        if (reload == true)
        {
            LOG_INFO("module.ROWOW", "ROWOWMod skipped reloading its config (loaded at startup only). Restart the server to apply config changes.");
            return;
        }
        ROWOW->LoadConfigurationFile();

        // The Ragnarok bank tab and the RO equipment's world equipment (ROWOW_WorldEquipment.cpp), known to the core before any session exists
        if (ROWOW->IsEnabled == true)
        {
            Player::SetWorldBankEnabled(WORLD_BANK_RAGNAROK, true);
            ROWOW->RegisterWorldEquipment();
            ROWOW->RegisterGameFormHandler(); // MW-DEV stage 10 chunk 10.2: the core holds the RO form's seam (before its class ownership is built)
            ROWOW->RegisterClassHandler(); // MW-DEV stage 10 chunk 10.3: the Ragnarok classes' world handler (ROWOW_ClassHandler.cpp)
            ROWOW->RegisterHomunculusGuardian(); // MW-DEV4 RO-QUEUE 21a: summon properties 6991, the homunculus's module guardian row (before Freeze)
            ROWOW->RegisterAppearanceHandler(); // MW-DEV4 chunk 66g-1: world 1's appearance handler (ROWOW_Appearance.cpp), so RO items are learned
            ROWOW->RegisterIdentityLookProvider(); // MW-DEV4 29-L O1: the character's look at an Ability Link's trigger (ROWOW_WorldIdentity.cpp)
        }
    }

    // MW-DEV chunk W3b phase B (PHASEB-PLAN 5.2): the world tick counter (World::Update runs the sessions' updates, then this), which spends the one
    // adoption attempt per tick (ROWOWMod::RunAdoptionPass).  The world thread
    void OnUpdate(uint32 /*diff*/) override
    {
        ++ROWOW->WorldTick;
    }

    // MW-DEV4 ROWOW (b), FARM-LIST 14, PLAN-ROWOW-TAKEOVER Rev 1: the world data, before a standby process claims the realm (WorldScript::OnWorldDataLoaded's contract: world reads,
    // DBC and sObjectMgr only; no characters or auth statement, no MapWorlds, no map, no game time).  Before the maps start updating, so the
    // creature AIs only ever read it.  The order is the one OnStartup had, without the steps that stay there
    void OnWorldDataLoaded() override
    {
        ROWOW->LoadDataTables();
        ROWOW->LoadCreatureMobData();
        ROWOW->LoadCreatureTemplateData();
        ROWOW->LoadIllusionData();
        ROWOW->LoadContentData(); // After the illusions, whose looks' auras it lists
        ROWOW->LoadMapGridData(); // The grids and parts only; their map worlds are registered in OnStartup
        ROWOW->LoadIdentityData(); // Without the saved spots' moves, which OnStartup runs
        ROWOW->CheckCharacterWorkerThreads(); // MW-DEV chunk R3's fix batch (R3-REVIEW S3): the identity swap's flush assumes CharacterDatabase.WorkerThreads = 1 (configuration only)
        ROWOW->LoadStatusData();
        ROWOW->LoadBattleData();
        ROWOW->LoadMobSpawnData();
        ROWOW->LoadItemScriptData();
        ROWOW->LoadBonusData();
        ROWOW->LoadProduceData(); // After the items, which its recipes make and use
        ROWOW->LoadPetData(); // After the items and the bonus engine, which its rows and scripts use; the next pet id is read in OnStartup
        ROWOW->LoadPartyData();
        ROWOW->LoadSkillData(); // After the items, whose names the skills' item costs use
        ROWOW->LoadFollowerData(); // After the items and skills homunculi and mercenaries name
        ROWOW->LoadMobSkillData(); // After the skills, which its rows' target rules read
        ROWOW->LoadFloorItemData(); // After the items and the monsters' statuses
        ROWOW->LoadAbraData();
        ROWOW->LoadSkillUnitData();
        ROWOW->LoadStatusChangeData(); // After the skills, whose durations the statuses take, and the script commands their scripts use
        ROWOW->LoadQuestData(); // After the monsters, whose AegisNames its hunting targets name
        ROWOW->LoadNpcScriptData(); // Last: the NPC scripts' commands come after every other script is compiled; the parse reads no global variable
        ROWOW->RegisterCharacterServiceState(); // MW-DEV 18.27b (M-B1): section 17 for the character service's guard (memory only; frozen after OnStartup)
    }

    // MW-DEV4 ROWOW (b), FARM-LIST 14, PLAN-ROWOW-TAKEOVER Rev 1: what needs the characters database or MapWorlds, once this process is the realm
    void OnStartup() override
    {
        ROWOW->RegisterMapWorlds(); // The RO maps are Midgard's, beside CoH's map worlds
        ROWOW->MoveSavedSpotsAtStartup(); // Characters reads and writes, and MapWorlds reads: after the registration
        ROWOW->LoadLastIdentityID();
        ROWOW->RunCarriedSetCut(); // MW-DEV chunk W3a: the cut when ROWOW.CarriedSetCut is on, and the markers' state the gates read (no session yet)
        ROWOW->CheckLookSnapshotTable(); // MW-DEV4 chunk 18.16: the Midgard look snapshot's table (one error line and the feature off if missing)
        ROWOW->CheckWorldIdentityAtStartup(); // MW-DEV chunk 18.32 fix batch (1832-REVIEW M1, N5): the mode table's state (one error line if missing), the CoH form body call
        ROWOW->LoadFameLists();
        ROWOW->LoadPetNextID();
        ROWOW->LoadNpcGlobalsAndRunInit(); // The global variables kept from before, then every NPC's OnInit
    }
};

void AddROWOWWorldScripts()
{
    new ROWOW_WorldScript();
}
