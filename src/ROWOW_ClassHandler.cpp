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

#include "Bag.h"
#include "Chat.h"
#include "Configuration/Config.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QueryResult.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldSession.h"

#include "ROWOW.h"
#include "ROWOW_JobMapIDs.h"

// MW-DEV stage 10 (MWDevNotes research 15 sections 3, 4, 4.5 and 8.1): what the core's class system knows of Ragnarok Online.
//
// Chunk 10.2: the RO form's game form handler.  The core holds the form's seam: EnterROForm asks Player::BeginGameForm (which takes the character's own
// values, and refuses a form while another world's is on, during a transfer, or off a Ragnarok map) and LeaveROForm tells Player::EndGameForm; the core
// asks this handler to leave the form on its own map before a transfer to another world's map (Player::TeleportTo), and to enter it again when such a
// transfer did not happen.
//
// Chunk 10.3: the class handler of world 1 (Midgard).  A Ragnarok class (mw_class, world 1) is the end of a job line (mw_class_stage); its class record
// (mw_character_class, class_key == class_id, D362) says which class and how far, and the identity linked to it (mod_rowow_class_identity) keeps the
// build and is the one played.  The rules:
// - The record's level and experience are the linked identity's base level and base exp (D371).  The identity's engine moves them where it always did
//   and every change is reported through Player::SetClassProgress (ReportClassProgress: PCGainExp, PCCheckBaseLevelUp, PCLostExp, PCJobChange's cap,
//   PCResetLvl, .ro level, a GM's .mwclass level); the character's save writes the record in the same transaction as the identity's row.  At every
//   identity load the two are compared and the identity wins (CheckClassProgressAtLoad, on the player's own update).
// - MW-DEV chunk R1 (research 15e sections 3 and 4, research 32 section 4): the placement (RunIdentityPlacement, every login, in the 10.3 fill's place,
//   and GM .ro placement run): every identity of the character linked to no class is placed by depth (the step of its job on its lines, a Baby read
//   as its adult job; then base level, job level, an adult before a Baby, the older identity), deepest first, on the first line in the owner's matrix
//   order (mw_class.list_order) that is offered, open to the roles and alignment and free, a deeper one taking its next choice so a shallower one is
//   placed too.  A High Novice or high first job goes to the line of the Valkyrie's memo (ADVJOB).  With no roles or alignment yet only an identity on
//   ONE line is placed (dormant if it closes later, D528); the rest wait.  Nothing placed is ever moved.  mod_rowow_identity_placement keeps each
//   identity's outcome (and is the identity -> character index); the slot tables are never written.
// - Taking a class (OnClassActivated): its link, else the identity in use when it is eligible (10.12), else the deepest eligible waiting identity
//   (R1, D536: the placement's rule for one class), else a new identity ID (Q7:
//   no limit of three; the identity is made as any other, on the Ragnarok page or at the first arrival in Midgard).  The identity in use becomes the
//   class's at the player's next update out of the form (UseClassIdentity, SwapIdentityInUse).  Nothing is taken away when the class leaves its slot:
//   the identity stays linked and stored.
// - MW-DEV chunk R3 (research 15e V.6, 2.2-2.4, D531, D533, D541): the save-slot picker is gone (its tables are a read-only record, ROWOWIdentitySummaries).
//   The identity in use is the active Ragnarok class's link (the Primary's, else the Secondary's), else the empty identity (ID 0: nothing made, never a
//   row keyed by it).  Into Midgard the Primary's identity comes into use at the arrival, or at the next session update, before the form
//   (UseMidgardPrimaryIdentityAtArrival, UpdateClassIdentity); the seat gate refuses only in the form; GetFirstClassFor answers from the links.
// - The job-line rule (D45): a linked identity changes job only to the next step of its class's line (the gender's job of that step); a rebirth only at
//   the line's High Novice step.  "That path is not compatible with your journey."  A GM's .ro job is not held to it (logged).  An unaligned identity
//   changes jobs as before.  MW-DEV chunk R1 (research 32 D1500 to D1505): a Baby is a state of an identity on its line's class: it goes on to the Baby
//   job of the next step (never a transcendent one), an adoption takes the Baby job of its own step, and a Baby never becomes an adult again.
// - D367: a Ragnarok class owns no spell or skill line of the character's tables (its skills are its identity's temporary spells, learned only in the
//   form).  D368: no comparable equipment groups (its gear is the identity's world equipment set).  D369 (no carried class inventory) is reversed by
//   MW-DEV chunk W3b phase B (D580): its class inventory holds its bags, and a cut identity's set is adopted into it (RunAdoption).  The travel spells
//   are character-wide.
// - MW-DEV chunk 10.10 (research 15a section 4): CanBePrimary says true, so a Ragnarok class may be the Primary through the class switch engine (where it
//   may be is chunk 10.11's place rule; until then a GM's .mwclass set, in place).  Its level is then the character's: a report (SetClassProgress)
//   moves the character's own level with it.  A border request (MWClassSwitchRequest::border, the system's own change for the place) is let through on
//   a Ragnarok map outside the form; the form and the identity's busy states still refuse it.
// - MW-DEV chunk 10.11 (research 15a section 1.3 step (c), D378): GetFirstClassFor answers the core's border resolver the first time on Midgard's maps:
//   the class linked to the identity in use, else the first listed class (mw_class.list_order) whose line holds its job.  A border request is also let
//   through while the world travel spell's request is pending or the character is being teleported (the border's switch runs inside the travel it
//   starts, on the old map before the transfer).
//
// Threads.  Startup: RegisterClassHandler runs once in OnAfterConfigLoad (not on a reload), before BuildClassOwnership; the handler object holds no data,
// its lookups read the core's registry (frozen at startup) or answer constants, so any thread may call them.  Per player: ROWOWClassLinks (the links)
// and ROWOWIdentity hang on player->CustomData and are read and written only on the player's own thread: the login (world thread, the player in no
// map), the class switch engine's calls (the player's map thread), the player's update (its map thread), the RO commands and NPC script runs that
// change its identity (the world thread with the maps idle, or its map thread); GM .mwclass info reads them on the world thread while the maps are idle;
// what a load, a report or a switch left pending is done by the player's session update on the world thread while the maps are idle (OnSessionUpdate:
// the identity in use changes there, so no other player's map thread can be reading it then; MW-DEV chunk R3: also at a Midgard arrival, on the world
// thread before the character is added to its map).
// LastIdentityID is the module's std::atomic.  No module-global container is written after startup.  The core's SetClassProgress asserts nothing but
// is documented for the player's own thread, which every caller here is.  The writes: the link and the record in one transaction of their own,
// committed and waited for before memory takes the link (the fill, a class taken); the record's later changes with the character's save

char const* const ROWOWMod::ClassLineRefusalText = "That path is not compatible with your journey.";

namespace
{
    char const* const ClassLinksKey = "ROWOWClassLinks";

    // The step of the line a job is at (either gender's job of the step), -1 when the job is not on the line.  Novice is only ever a line's step 0
    int32 GetJobStepOnClassLine(std::vector<MWClassStage> const& stages, uint16 jobID)
    {
        int32 step = -1;
        for (MWClassStage const& stage : stages)
            if (stage.StageId == jobID || (stage.StageIdFemale != 0 && stage.StageIdFemale == jobID))
                step = std::max<int32>(step, int32(stage.Step));
        return step;
    }

    // Every Ragnarok class whose line holds the job: a Baby job's are its adult job's (MW-DEV chunk R1, research 32 D1505).  Registry rows and the job
    // table, frozen at startup: any thread, no lock
    std::vector<uint16> GetClassIDsOfJob(uint16 jobID)
    {
        uint16 const adultJobID = ROWOW->GetNonBabyJobID(jobID);
        std::vector<uint16> classIDs;
        for (MWClassId const& cls : sMWClassMgr->GetClassIds())
            if (cls.world == MW_WORLD_MIDGARD && GetJobStepOnClassLine(sMWClassMgr->GetClassStages(cls), adultJobID) >= 0)
                classIDs.push_back(cls.id);
        return classIDs;
    }

    std::string GetROClassName(uint16 classID)
    {
        return sMWClassMgr->GetClassName(MWClassId(MW_WORLD_MIDGARD, classID));
    }

    // MW-DEV4 F1 (the Integrator's first-visit ruling: a level is NEVER lowered): the one rule of the four sites that write a class record from an
    // identity they link (LinkClassIdentity, the placement's fill, GM .ro placement link and swap).  A record of the class above the identity's level
    // keeps its own level and xp: level and xp become the record's and true is returned (the caller still writes the record, so its refusal, undo and
    // row stay; it logs KeptClassRecordWarn after its commit).  An equal or higher identity level: false, nothing changed
    bool KeepHigherClassRecord(Player const* player, uint16 classID, uint8& level, uint32& xp)
    {
        MWClassRecordRow const* record = player->GetClassRecord(MW_WORLD_MIDGARD, classID);
        if (record == nullptr || record->level <= level)
            return false;
        level = record->level;
        xp = record->xp;
        return true;
    }

    // Its WARN line: site nullptr for LinkClassIdentity (the brief's text exactly), else the site named at the end ("at the placement fill", ...)
    void LogKeptClassRecord(Player const* player, uint16 classID, ObjectGuid::LowType identityID, uint8 identityLevel, uint8 recordLevel, char const* site)
    {
        LOG_WARN("module.ROWOW", "{} ({}): Ragnarok class {} {} linked to identity {} (level {}) below its class record's level {}: the record kept at {} (a level is never lowered{})",
            player->GetName(), player->GetGUID().GetCounter(), classID, GetROClassName(classID), identityID, uint32(identityLevel), uint32(recordLevel), uint32(recordLevel),
            site != nullptr ? Acore::StringFormat("; {}", site) : std::string());
    }

    // The GM commands' reply tail when the record was kept
    std::string GetKeptClassRecordReplyText(uint8 identityLevel, uint8 recordLevel)
    {
        return Acore::StringFormat(" The class record was kept at level {} (the identity's base level {} is below it: a level is never lowered).", uint32(recordLevel),
            uint32(identityLevel));
    }

    // MW-DEV chunk R1: the owner's matrix order of a Ragnarok class (mw_class.list_order, research 15e 3.4), a class with none after the rest, then the
    // class ID.  The registry: any thread
    uint64 GetROClassListOrder(uint16 classID)
    {
        MWClassInfo const* classInfo = sMWClassMgr->GetClassInfo(MWClassId(MW_WORLD_MIDGARD, classID));
        uint64 const order = classInfo != nullptr && classInfo->ListOrder != 0 ? uint64(classInfo->ListOrder) : uint64(0x10000);
        return (order << 16) | classID;
    }

    // Whether a Ragnarok class is in one of the character's slots (the Primary, the Secondary or the Bonus)
    bool IsROClassInSlot(Player const* player, uint16 classID)
    {
        MWClassId const cls(MW_WORLD_MIDGARD, classID);
        for (MWActiveClass const* slot : { &player->GetPrimaryClass(), &player->GetSecondaryClass(), &player->GetBonusClass() })
            if (slot->IsSet() && slot->cls == cls)
                return true;
        return false;
    }

    // A job's name as players read it (ROWOWMod::GetJobDisplayName's one rule, T549), "job <ID>" for no job
    std::string GetROJobNameText(uint16 jobID)
    {
        std::string name = ROWOW->GetJobDisplayName(jobID);
        return name.empty() == false ? name : Acore::StringFormat("job {}", jobID);
    }

    // MW-DEV chunk R1 (research 15e 4.2): one row of mod_rowow_identity_placement
    struct ROWOWPlacementRow
    {
        ObjectGuid::LowType IdentityID = 0;
        uint8 Outcome = 0;
        uint16 ClassID = 0;
        uint16 JobID = 0;
        uint32 BaseLevel = 0;
        uint32 JobLevel = 0;
        int32 Step = -1;
        uint32 AdvJobID = 0;
        std::string Reason;
        uint32 UpdatedAt = 0;
        uint32 ChangedBy = 0;
    };

    char const* GetPlacementOutcomeName(uint8 outcome)
    {
        switch (outcome)
        {
            case ROWOW_PLACEMENT_OUTCOME_PLACED: return "placed";
            case ROWOW_PLACEMENT_OUTCOME_LINKED_BEFORE: return "linked before";
            case ROWOW_PLACEMENT_OUTCOME_NO_OPEN_LINE: return "waits: no open line";
            case ROWOW_PLACEMENT_OUTCOME_NO_ATTRIBUTES: return "waits: no roles or alignment";
            case ROWOW_PLACEMENT_OUTCOME_LINES_HELD: return "waits: lines held";
            case ROWOW_PLACEMENT_OUTCOME_NO_LINE: return "waits: job on no line";
            case ROWOW_PLACEMENT_OUTCOME_NOT_MADE: return "not made";
            case ROWOW_PLACEMENT_OUTCOME_GM_LINKED: return "GM linked";
            case ROWOW_PLACEMENT_OUTCOME_GM_UNLINKED: return "GM unlinked";
            default: return "none";
        }
    }

    // The character's placement rows (the one indexed read of a settled login).  The caller's thread may block (the login, a command, a class taken)
    std::map<ObjectGuid::LowType, ROWOWPlacementRow> ReadPlacementRows(ObjectGuid::LowType guid)
    {
        std::map<ObjectGuid::LowType, ROWOWPlacementRow> rows;
        if (QueryResult result = CharacterDatabase.Query("SELECT `identity`, `outcome`, `class_id`, `job`, `base_level`, `job_level`, `step`, `advjob`, `reason`, `updated_at`, "
            "`changed_by` FROM `mod_rowow_identity_placement` WHERE `guid` = {}", guid))
        {
            do
            {
                Field* fields = result->Fetch();
                ROWOWPlacementRow& row = rows[fields[0].Get<uint32>()];
                row.IdentityID = fields[0].Get<uint32>();
                row.Outcome = fields[1].Get<uint8>();
                row.ClassID = fields[2].Get<uint16>();
                row.JobID = fields[3].Get<uint16>();
                row.BaseLevel = fields[4].Get<uint16>();
                row.JobLevel = fields[5].Get<uint16>();
                row.Step = fields[6].Get<int8>();
                row.AdvJobID = fields[7].Get<uint32>();
                row.Reason = fields[8].Get<std::string>();
                row.UpdatedAt = fields[9].Get<uint32>();
                row.ChangedBy = fields[10].Get<uint32>();
            } while (result->NextRow());
        }
        return rows;
    }

    // The row written (every column; the caller decided it changed)
    void AppendPlacementRow(CharacterDatabaseTransaction trans, ObjectGuid::LowType guid, ROWOWPlacementRow const& row)
    {
        std::string reason = row.Reason.substr(0, 255);
        CharacterDatabase.EscapeString(reason);
        trans->Append("INSERT INTO `mod_rowow_identity_placement` (`identity`, `guid`, `outcome`, `class_id`, `job`, `base_level`, `job_level`, `step`, `advjob`, `reason`, "
            "`updated_at`, `changed_by`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, '{}', {}, {}) ON DUPLICATE KEY UPDATE `guid` = VALUES(`guid`), `outcome` = VALUES(`outcome`), "
            "`class_id` = VALUES(`class_id`), `job` = VALUES(`job`), `base_level` = VALUES(`base_level`), `job_level` = VALUES(`job_level`), `step` = VALUES(`step`), "
            "`advjob` = VALUES(`advjob`), `reason` = VALUES(`reason`), `updated_at` = VALUES(`updated_at`), `changed_by` = VALUES(`changed_by`)", row.IdentityID, guid,
            uint32(row.Outcome), row.ClassID, row.JobID, std::min<uint32>(row.BaseLevel, 0xFFFF), std::min<uint32>(row.JobLevel, 0xFFFF), std::clamp<int32>(row.Step, -1, 127),
            row.AdvJobID, reason, row.UpdatedAt, row.ChangedBy);
    }

    // The identities' rows as placement reads them (research 15e 3.1): job, levels, and the Valkyrie's memo (ADVJOB, stored lowercase by
    // SetIdentityVariable; matched without case).  One not in the map is not made.  Blocking reads
    std::map<ObjectGuid::LowType, ROWOWIdentityFacts> ReadIdentityFacts(std::vector<ObjectGuid::LowType> const& identityIDs)
    {
        std::map<ObjectGuid::LowType, ROWOWIdentityFacts> factsByID;
        std::string idList;
        for (ObjectGuid::LowType identityID : identityIDs)
            if (identityID != 0)
                idList += Acore::StringFormat("{}{}", idList.empty() == true ? "" : ",", identityID);
        if (idList.empty() == true)
            return factsByID;
        if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `job`, `base_level`, `base_exp`, `job_level` FROM `mod_rowow_identity` WHERE `guid` IN ({})", idList))
        {
            do
            {
                Field* fields = result->Fetch();
                ROWOWIdentityFacts& facts = factsByID[fields[0].Get<uint32>()];
                facts.IsMade = true;
                facts.JobID = fields[1].Get<uint16>();
                facts.BaseLevel = fields[2].Get<uint8>();
                facts.BaseExp = fields[3].Get<uint32>();
                facts.JobLevel = fields[4].Get<uint8>();
            } while (result->NextRow());
        }
        if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `value` FROM `mod_rowow_identity_variable` WHERE `guid` IN ({}) AND LOWER(`name`) = 'advjob' AND `index` = 0",
            idList))
        {
            do
            {
                Field* fields = result->Fetch();
                auto factsIter = factsByID.find(fields[0].Get<uint32>());
                if (factsIter != factsByID.end())
                    factsIter->second.AdvJobID = uint32(std::clamp<int64>(fields[1].Get<int64>(), 0, int64(0xFFFFFFFF)));
            } while (result->NextRow());
        }
        return factsByID;
    }

    // research 15e 3.5 as an exact search (R1-PLAN C4): whether every member can have a class of its own from its candidates, the fixed ones the class
    // given them (augmenting paths, any depth of moving)
    bool CanPlaceAll(std::vector<std::vector<uint16>> const& candidates, std::vector<size_t> const& members, std::map<size_t, uint16> const& fixed)
    {
        std::set<uint16> fixedClassIDs;
        for (auto const& fixedPair : fixed)
            fixedClassIDs.insert(fixedPair.second);
        std::map<uint16, size_t> holderByClassID;
        std::function<bool(size_t, std::set<uint16>&)> augment = [&](size_t member, std::set<uint16>& visited) -> bool
        {
            for (uint16 classID : candidates[member])
            {
                if (fixedClassIDs.count(classID) != 0 || visited.insert(classID).second == false)
                    continue;
                auto holderIter = holderByClassID.find(classID);
                if (holderIter == holderByClassID.end() || augment(holderIter->second, visited) == true)
                {
                    holderByClassID[classID] = member;
                    return true;
                }
            }
            return false;
        };
        for (size_t member : members)
        {
            if (fixed.count(member) != 0)
                continue;
            std::set<uint16> visited;
            if (augment(member, visited) == false)
                return false;
        }
        return true;
    }

    class ROWOWGameFormHandler : public MWGameFormHandler
    {
    public:
        char const* GetName() const override { return "mod-rowow (the Ragnarok Online form)"; }

        bool WantsGameForm(Player* player, uint32 mapId) const override
        {
            if (player == nullptr || ROWOW->IsEnabled == false || ROWOW->IsROMap(mapId) == false)
                return false;
            // MW-DEV4 (T831): GM .ro form off's test hold, on the map it was set on
            if (ROWOWGMFormOffHold const* hold = player->CustomData.Get<ROWOWGMFormOffHold>("ROWOWGMFormOffHold"))
                if (hold->IsSet == true && hold->MapID == mapId)
                    return false;
            return true;
        }

        void EnterGameFormNow(Player* player) override
        {
            if (ROWOW->IsEnabled == true)
                ROWOW->EnterROForm(player);
        }

        void LeaveGameFormNow(Player* player) override
        {
            ROWOW->LeaveROForm(player);
        }

        // MW-DEV chunk W3b phase B (W2.1, D582, G2; core W2a MWGameFormHandler::BorrowsCarriedSlots): the RO form borrows no carried slot (the stock
        // slots hold the selected inventory, a Ragnarok class's own bags among them), so the four inventories are not frozen while it is on.  A constant:
        // any thread.  (The moment between EndGameForm and the module's own form flag going off reads as borrowed, as before: harmless, plan N7)
        bool BorrowsCarriedSlots() const override { return false; }
    };

    ROWOWGameFormHandler GameFormHandler;

    // Chunk 10.3: Midgard's class rules for the core's class system (MWClasses.h MWClassWorldHandler)
    class ROWOWMidgardClassHandler : public MWClassWorldHandler
    {
    public:
        char const* GetName() const override { return "mod-rowow: Midgard (the Ragnarok Online classes, each played by its linked identity)"; }

        // D367: its skills are its identity's temporary spells, learned in the form only, never in the character's tables: nothing to park
        bool ClassOwnsSpell(uint16 /*classId*/, uint32 /*spellId*/) const override { return false; }
        bool ClassOwnsSkill(uint16 /*classId*/, uint32 /*skillId*/) const override { return false; }

        // MW-DEV4 36-X10 (research 36 D1735, CQ20): the Meta mechanics' pets (Unstable Companion): the player's homunculus and mercenary, never a
        // taming pet.  The player's map thread; memory only
        bool IsModulePet(Player const* player, Creature const* creature) const override { return ROWOW->IsMetaModulePet(player, creature); }
        void CollectModulePets(Player* player, std::vector<Creature*>& pets) const override { ROWOW->CollectMetaModulePets(player, pets); } // T1314

        // Inside the switch, after its transactions (the player's map thread): the link in its own transaction; the identity in use follows at the
        // player's next update, after the switch ended (UpdateClassIdentity).  MW-DEV chunk R1's fix batch (R1-REVIEW S2): the choice of its identity is
        // made from memory here (PickAdoptedClassIdentity: no flush; only a placement-only identity's rows are read, and only when there is one)
        void OnClassActivated(Player* player, uint8 slot, MWClassId cls, bool /*firstTime*/) override
        {
            if (ROWOW->IsEnabled == false || cls.world != MW_WORLD_MIDGARD)
                return;
            bool const hadLink = ROWOW->GetClassLinks(player)->LinksByClassID.count(cls.id) != 0;
            ObjectGuid::LowType const identityID = ROWOW->LinkClassIdentity(player, *ROWOW->GetIdentity(player), cls.id, slot == MW_CLASS_SLOT_PRIMARY ?
                "taken as the Primary" : "taken as the Secondary");
            // MW-DEV4 round 32 (SECMAKE): a Secondary's link made just now: its new identity is made now (memory and an async commit only), so its lent
            // part (loaded by the session update, after its flush) is made.  An older link not made is made at the lent load instead
            if (slot == MW_CLASS_SLOT_SECONDARY && identityID != 0 && hadLink == false)
                ROWOW->MakeSecondaryLinkedIdentity(player, *ROWOW->GetIdentity(player), cls.id, identityID, "taken as the Secondary", false);
            ROWOW->GetClassLinks(player)->IsIdentitySelectPending = true;
            ROWOW->MarkROProgression(player); // MW-DEV chunk 35-R1b (M10): CanSpendROSkillsNow reads it
        }

        // MW-DEV 75d (PLAN-75d 2; 75a's contract, MWClasses.h): a seated Ragnarok class's skill spells for 0x560, from memory only (never GetIdentity or
        // GetClassLinks: either may read the database).  The identity in use's class owns its own share in the form; a Ragnarok class lent to it (31-B23)
        // owns the lent share.  Out of the form the same lists are notUsable, reason 1 (Lane Core Q1: the form is off, its world not in play).  Any other
        // seated Ragnarok class: its rows are not in memory, so nothing (Q2).  Before the identity's rows are read (the login's first build): nothing;
        // the arrival's grant marks the list again.  The player's own thread, or the world thread while the maps are idle (.mwclass spellowners)
        void GetSeatedAbilities(Player const* player, uint8 /*slot*/, MWClassId cls, MWSeatedAbilities& out) const override
        {
            if (ROWOW->IsEnabled == false || player == nullptr || cls.world != MW_WORLD_MIDGARD)
                return;
            ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
            if (identity == nullptr || identity->AreRowsLoaded == false)
                return;
            bool const isOwn = identity->ClassID != 0 && identity->ClassID == cls.id;
            bool const isLent = ROWOWMod::IsLentAttached(*identity) == true && identity->Lent->ClassID == cls.id;
            if (isOwn == false && isLent == false)
                return;
            if (identity->IsInForm == true)
            {
                out.inUse = isOwn == true ? identity->OwnSkillSpellIDs : identity->LentSkillSpellIDs;
                if (isOwn == true && isLent == true)
                    out.inUse.insert(out.inUse.end(), identity->LentSkillSpellIDs.begin(), identity->LentSkillSpellIDs.end());
                return;
            }
            std::vector<uint32> own;
            std::vector<uint32> lent;
            ROWOW->CollectIdentitySkillSpells(*identity, own, lent);
            out.notUsable = isOwn == true ? own : lent;
            if (isOwn == true && isLent == true)
                out.notUsable.insert(out.notUsable.end(), lent.begin(), lent.end());
            out.reason.assign(out.notUsable.size(), uint8(1));
        }

        // Nothing is taken away: the identity stays linked and stored (research 15 section 3.4)
        void OnClassDeactivated(Player* /*player*/, uint8 /*slot*/, MWClassId /*cls*/) override { }

        bool CanSwitch(Player* player, uint8 slot, MWClassId /*from*/, MWClassId to, MWClassSwitchRequest const& request, std::string& reason) const override
        {
            return ROWOW->CanSwitchROClass(player, slot, to.world == MW_WORLD_MIDGARD ? to.id : 0, reason, request.border, request.ignorePlace, request.inPlace);
        }

        // MW-DEV chunk 10.10: a Ragnarok class may be the Primary (the core's gate asks this; a constant, any thread)
        bool CanBePrimary() const override { return true; }

        // MW-DEV4 round 32 (Lane Core casesfv FV7; MWClasses.h IsWorldPlayedBy contract, 18.15a tri-state): whether the account plays Midgard, from its
        // Ragnarok content flag (AccountHasRagnarokContent: the client's report or the GM .ro content override; true until the account reports, as the
        // content gate).  Without this answer the core counted Midgard as not played for every account, so no Midgard card on the character list was
        // loginable (reason 3).  The world thread (the character list callback, the login request); the account fact is read under its own lock
        MWWorldPlayed IsWorldPlayedBy(uint32 accountId) const override
        {
            if (ROWOW->IsEnabled == false)
                return MWWorldPlayed::NoAnswer;
            return ROWOW->AccountHasRagnarokContent(accountId) == true ? MWWorldPlayed::Played : MWWorldPlayed::NotPlayed;
        }

        // MW-DEV4 round 32 (18.19r's XS, agreed with Lane Two 2026-12-10, never built until now; the core's MWWorldStart::Resolve): Midgard's start for a
        // character's FIRST entry by identity login: the start point a new RO identity gets (rAthena's start_point_pre: StartMapID and its cell, loaded
        // at startup), as InitNewIdentity's save point.  Without it the core found no Midgard start and refused the login (reason 7).  Static data only
        // (no Player, no per-character state: the contract), the world thread; the core validates the map and the coordinates
        bool GetWorldStartPosition(ObjectGuid /*guid*/, uint8 /*sub*/, WorldLocation& loc) const override
        {
            if (ROWOW->IsEnabled == false || ROWOW->StartMapID == 0)
                return false;
            ROWOWPosition start;
            if (ROWOW->GetCellPosition(ROWOW->StartMapID, ROWOW->StartCellX, ROWOW->StartCellY, start) == false)
                return false;
            loc.WorldRelocate(start.MapID, start.X, start.Y, start.Z, start.O);
            return true;
        }

        // MW-DEV chunk 10.12: the border resolver's question for each Primary it would seat, on the destination map (CanSeatROClassOnMap)
        bool CanSeatClassOnMap(Player const* player, MWClassId cls, uint8 slot, uint32 mapId, std::string& reason) const override
        {
            return cls.world != MW_WORLD_MIDGARD || ROWOW->CanSeatROClassOnMap(player, cls.id, slot, mapId, reason);
        }

        // MW-DEV chunk 10.11: the class the character already has a claim to in Midgard (the core's resolver, step (c)).  Memory only: the core also asks it
        // from packet handlers (GetLevelForMap), so an identity not loaded yet answers none.  The player's own thread, or the world thread while the maps
        // are idle.  MW-DEV chunk R3 (R3-PLAN C6, research 15e D533): outside Midgard the identity in use is now the empty one, so the answer no longer
        // follows it.  In order:
        //   (0) the identity in use's linked class (an astral Secondary's link in use, or Midgard's own Primary);
        //   (1) the class linked to the old save-slot pick's identity (the record), when it is offered and not closed by the roles or alignment;
        //   (2) among the linked classes offered and not closed, the one whose MADE identity is deepest (IsIdentityDeeper, from the summaries; an
        //       identity never made has no depth and is passed over);
        //   (3) none: the core's step (c) goes on to the class records and the list (a class with no link: LinkClassIdentity gives it a waiting identity
        //       or a new one).
        // Only CustomData.Get, never GetIdentitySummaries or GetClassLinks (either may load from the database).  (R1 batch 2: none until the identity's
        // rows are loaded, AreRowsLoaded, and the links and summaries read)
        MWClassId GetFirstClassFor(Player const* player) const override
        {
            if (ROWOW->IsEnabled == false || player == nullptr)
                return MWClassId();
            ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
            if (identity == nullptr || identity->AreRowsLoaded == false)
                return MWClassId();
            if (identity->ClassID != 0)
                return MWClassId(MW_WORLD_MIDGARD, identity->ClassID);
            ROWOWClassLinks const* links = player->CustomData.Get<ROWOWClassLinks>(ClassLinksKey);
            ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
            if (links == nullptr || links->IsLoaded == false || summaries == nullptr || summaries->IsLoaded == false)
                return MWClassId();
            bool const hasAttributes = player->HasClassMatrixAttributes();
            auto isOpen = [player, hasAttributes](uint16 classID) -> bool
            {
                MWClassId const cls(MW_WORLD_MIDGARD, classID);
                return sMWClassMgr->GetClassInfo(cls) != nullptr && sMWClassMgr->IsClassOffered(cls) == true &&
                    (hasAttributes == false || player->GetClassClosedReasons(cls) == 0);
            };
            // (1)
            ObjectGuid::LowType const pickID = summaries->GetRecordedPickIdentityID();
            for (auto const& linkPair : links->LinksByClassID)
                if (pickID != 0 && linkPair.second.IdentityID == pickID && isOpen(linkPair.first) == true)
                    return MWClassId(MW_WORLD_MIDGARD, linkPair.first);
            // (2)
            uint16 deepestClassID = 0;
            ObjectGuid::LowType deepestID = 0;
            ROWOWIdentityFacts deepestFacts;
            int32 deepestStep = -1;
            for (auto const& linkPair : links->LinksByClassID)
            {
                auto summaryIter = summaries->ByID.find(linkPair.second.IdentityID);
                if (summaryIter == summaries->ByID.end() || isOpen(linkPair.first) == false)
                    continue;
                ROWOWIdentityFacts const& facts = summaryIter->second.Facts;
                int32 step = -1;
                uint16 memoClassID = 0;
                bool isMemoContradicted = false;
                ROWOW->GetIdentityClassLines(facts, step, memoClassID, isMemoContradicted);
                if (deepestClassID == 0 || ROWOWMod::IsIdentityDeeper(linkPair.second.IdentityID, facts, step, deepestID, deepestFacts, deepestStep) == true)
                {
                    deepestClassID = linkPair.first;
                    deepestID = linkPair.second.IdentityID;
                    deepestFacts = facts;
                    deepestStep = step;
                }
            }
            // (3)
            return deepestClassID != 0 ? MWClassId(MW_WORLD_MIDGARD, deepestClassID) : MWClassId();
        }

        // However it ended, the identity in use is looked at again (a class that left: back to the empty identity, MW-DEV chunk R3).  MW-DEV chunk W3b phase B
        // (G10, G17, PHASEB-PLAN 5.2 and 6): an adoption trigger for every seated Ragnarok class (its class inventory just loaded), and the refill of the
        // adopted classes' empty bag places.  Flags only (the player's thread); the session update does the work
        void OnClassSwitchEnded(Player* player, uint8 /*outcome*/) override
        {
            if (ROWOW->IsEnabled == false)
                return;
            ROWOWClassLinks* links = ROWOW->GetClassLinks(player);
            links->IsIdentitySelectPending = true;
            ROWOW->MarkROProgression(player); // MW-DEV chunk 35-R1b (M10)
            for (MWActiveClass const* slot : { &player->GetPrimaryClass(), &player->GetSecondaryClass(), &player->GetBonusClass() })
                if (slot->IsSet() && slot->cls.world == MW_WORLD_MIDGARD && links->LinksByClassID.count(slot->cls.id) != 0)
                    links->RequestAdoption(slot->cls.id);
            links->IsRefillPending = true;
            // MW-DEV4 chunk R8b-5 fix 1: the worn-gear migration waits while no Ragnarok class is seated, so a switch looks again (free when nothing is left)
            links->IsWornMigrationPending = true;
        }

        // MW-DEV chunk 31-B23 (B23-PLAN 5.4, C2, C3; core 31-B22's final answers 3a-3d): the lent Secondary changed.  Flags only, memory accessors only, on
        // whatever thread runs the player (a switch's tail, a border's old map after the form was left, a setter, possibly in a form): no database, no
        // switch, no setter, no packet, no spell or status refresh, no mark.  The session update drops and loads (UpdateLentIdentity), or the body swap
        // does.  A detached part lends nothing at once (the merged skill reads test it).  LendsSecondaryClass is not overridden: every Ragnarok class lends
        void OnClassLentChanged(Player* player, uint8 slot, MWClassId cls, bool lent) override
        {
            if (ROWOW->IsEnabled == false || player == nullptr || cls.world != MW_WORLD_MIDGARD || slot != MW_CLASS_SLOT_SECONDARY)
                return;
            ROWOWClassLinks* links = ROWOW->GetClassLinksInMemory(player);
            if (links == nullptr)
                return;
            links->IsLentSelectPending = true;
            links->LentRetryTick = 0;
            if (lent == false)
                if (ROWOWIdentity* body = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity"); body != nullptr && body->Lent != nullptr && body->Lent->ClassID == cls.id)
                    body->Lent->IsLentDetached = true;
        }

        bool OwnsClassProgress(uint16 /*classId*/) const override { return true; }
        // MW-DEV4 Meta step 1 (Lane RO; core 30-M2a-2): a Ragnarok class record's Meta progress in base level-ups, the rebirth's runs included
        // (GetROClassMetaProgress; den 0 while the linked identity's job is not in memory).  Memory only: the player's map thread, or the world
        // thread while the maps are idle
        void GetMetaProgress(Player const* player, MWClassRecordRow const& row, uint16& num, uint16& den) const override
        {
            ROWOW->GetROClassMetaProgress(player, row, num, den);
        }
        // T1290 (Lane Two; the Meta Points of class level milestones): the highest base level any of the character's made identities ever reached, for what
        // no class record shows: an identity waiting for a class (the placement found no line, no open line or no roles yet) has no record, and one
        // reborn before the records existed has a record that starts at its new level.  A rebirth is only for a character at the first run's top, so a
        // transcendent job counts as that top.  Asked once per login, at the player's first update, after the login's placement; the player's map thread
        uint8 GetHighestHeldClassLevel(Player* player) const override
        {
            if (ROWOW->IsEnabled == false || player == nullptr)
                return 0;
            uint32 highest = 0;
            auto addIdentity = [&highest](uint16 jobID, uint32 baseLevel)
            {
                highest = std::max(highest, baseLevel);
                ROWOWJob const* job = ROWOW->GetJob(jobID);
                ROWOWJob const* noviceJob = ROWOW->GetJob(ROWOW_JOB_NOVICE);
                if (job != nullptr && job->IsUpper == true && noviceJob != nullptr)
                    highest = std::max<uint32>(highest, noviceJob->MaxBaseLevel);
            };
            ROWOWIdentity const* identity = ROWOW->GetIdentity(player);
            if (identity->Exists == true)
                addIdentity(identity->JobID, identity->BaseLevel);
            for (auto const& summaryPair : ROWOW->GetIdentitySummaries(player)->ByID)
                if (summaryPair.second.Facts.IsMade == true)
                    addIdentity(summaryPair.second.Facts.JobID, summaryPair.second.Facts.BaseLevel);
            return uint8(std::min<uint32>(highest, 255));
        }
        // MW-DEV4 chunk 37-E6 (research 37; Lane Core PLAN 3.9 A4): a Ragnarok Secondary's share (ROWOW_Experience.cpp), the flat SecondaryShare
        // percent (50) of a Ragnarok Primary's base and job award since Lane RO feed50 (BuildExperienceBaseline, Midgard's baseline row, is removed
        // from the core).  Any thread; memory only
        uint64 CreditClassExperience(Player* player, uint8 slot, MWClassId cls, uint64 base, uint64 job, uint8 source) override
        {
            if (cls.world != MW_WORLD_MIDGARD)
                return 0;
            return ROWOW->CreditClassExperience(player, slot, cls.id, base, job, source);
        }

        bool SetClassLevelByCore(Player* player, MWClassId cls, uint8 level, std::string* refusal) override
        {
            return ROWOW->SetClassLevelFromCore(player, cls.id, level, refusal);
        }

        // D368; MW-DEV4 chunk R8b-1: the one source the worn index's switch reads too (ROWOWMod::IsWornIndexFromClass); 0x0021F097 from R8b-3 (E1)
        uint32 GetEquipmentGroupMask(uint16 /*classId*/) const override { return ROWOWMod::GetROClassEquipmentGroupMask(); }
        // MW-DEV4 R8b (R8a-5, T824): Midgard's ammunition is equipment group 21's (a class container place, used up through the core's
        // ConsumeClassContainerItemInEffect), never PLAYER_AMMO_ID's.  Inert while GetROClassEquipmentGroupMask() is 0: the core strips 21 from the mask
        bool HasAmmunitionGroup() const override { return true; }
        // MW-DEV4 chunk R8b-2 (R8b-PLAN 3.1): an RO item in a Ragnarok class's group, by RO's rules for that class (job, level, gender).  The core asks it
        // only for a group of the mask above, so not while it is 0.  MW-DEV4 R8b rebase (R8a-1 W1): the 5-argument form the core asks; atLoad (already
        // worn, or a probe) skips the level, as the core skips RequiredLevel then.  The using-declaration keeps the 4-argument form visible (the base's)
        using MWClassWorldHandler::ClassMayWearItem;
        bool ClassMayWearItem(Player const* player, uint16 classId, ItemTemplate const* proto, std::string* reason, bool atLoad) const override
        {
            return ROWOW->ClassMayWearROItem(player, classId, proto, reason, atLoad);
        }
        // MW-DEV4 R8b rebase (R8a-2 W2, Lane RO need A4): a refusal of one of our Ragnarok classes by its class rule (the core prints our text) or by
        // our equip/unequip hooks (the hook sent its line) goes out as the silent code 83, so the player sees our line only, with no stock red line.
        // classId 0 (the core judged no class of Midgard) and every other source keep the stock code, and so does everything while the group mask is
        // 0 (the Adventurer's Bag and in-form refusals stay as they are).  A pure lookup
        InventoryResult GetEquipRefusalResult(uint16 classId, MWEquipRefusalSource source, std::string const& /*reason*/, InventoryResult stockResult) const override
        {
            if (ROWOW->IsEnabled == false || ROWOWMod::GetROClassEquipmentGroupMask() == 0)
                return stockResult;
            // A hook refusal is asked of the ITEM's world (Lane Core, R8a W2: PS:2163/2368, PCE:1855/1910), so the item is ours whatever classId is
            // (0: the slot's choice is not a Midgard class): its line was the hook's own, so silent
            if (source == MW_EQUIP_REFUSED_EQUIP_HOOK || source == MW_EQUIP_REFUSED_UNEQUIP_HOOK)
                return InventoryResult(ROWOW_EQUIP_ERR_SILENT);
            // MW-DEV4 chunk R8b-3 (R8a-6 W7): a covered slot refused for our item (asked of the item's world, classId the slot's choice or 0).  Our
            // equip hook runs first and refuses the same place with its own line (CanEquipROItemFromCore), so silent here too
            if (source == MW_EQUIP_REFUSED_COVERED)
                return InventoryResult(ROWOW_EQUIP_ERR_SILENT);
            if (classId == 0 || sMWClassMgr->GetClassInfo(MWClassId(MW_WORLD_MIDGARD, classId)) == nullptr)
                return stockResult;
            if (source == MW_EQUIP_REFUSED_CLASS_RULE)
                return InventoryResult(ROWOW_EQUIP_ERR_SILENT);
            return stockResult;
        }
        // MW-DEV chunk W3b phase B (research 19 D580, G1, G20; D369 reversed for Midgard): a Ragnarok class has its own carried class inventory (its
        // bags: the identity's Adventurer's Bags and its Ragnarok items).  The core's closed-class mail takes it (D589, W2a W2.5)
        bool UsesClassInventory(uint16 /*classId*/) const override { return true; }

        // MW-DEV4 chunk R8b-3 (R8a-6 W7, A1; R8b-PLAN section 2, T810 Q-INT2): a headgear worn in its group (its highest head position) covers its other
        // REAL head positions' groups: 0x0301 (full face) in Head covers Neck and Shoulder, 0x0300 Neck, 0x0101 Shoulder, 0x0201 (in Neck) Shoulder.
        // Costume positions cover nothing (review NIT 3); nothing else covers.  The same rule as the worn index's builder
        // (GetROCoveredGroupMaskOfLocations), so the core and the index agree.  A pure lookup over the item table (fixed at startup); 0 while the group
        // mask is 0.  CoversGroups is read once at registration, so it answers true from the start.  Review N3: it does not ask IsEnabled, as the group
        // mask stays on with the module off (a covered refusal then shows the core's stock code with no RO line)
        uint32 GetCoveredGroupMask(ItemTemplate const* proto) const override
        {
            if (ROWOWMod::GetROClassEquipmentGroupMask() == 0 || proto == nullptr || proto->World != MW_WORLD_MIDGARD)
                return 0;
            ROWOWItem const* roItem = ROWOW->GetROItemByItemTemplateID(proto->ItemId);
            return roItem != nullptr ? ROWOWMod::GetROCoveredGroupMaskOfLocations(roItem->Locations) : 0;
        }
        bool CoversGroups() const override { return true; }

        // MW-DEV chunk W3b phase B (W2.6, D586, G7, G8 b; PHASEB-PLAN section 8).  Asked of the BAG's world, so of this handler for an Adventurer's
        // Bag.  An Adventurer's Bag enters only a Ragnarok class's bag place (inventoryWorld Midgard); Shared (254) and another world's class refuse it.
        // The core sends the reason at its action sites (never from CanEquipItem, which passes no reason).  Memory only (StartBagItemTemplateID, set at
        // startup): any thread
        bool MayCarriedBagPlaceHold(Player const* /*player*/, ItemTemplate const* bag, uint8 /*inventory*/, uint8 inventoryWorld, std::string* reason) const override
        {
            if (bag == nullptr || ROWOW->StartBagItemTemplateID == 0 || bag->ItemId != ROWOW->StartBagItemTemplateID || inventoryWorld == MW_WORLD_MIDGARD)
                return true;
            if (reason != nullptr)
                *reason = "The Adventurer's Bags go only in a Ragnarok class's bag places.";
            return false;
        }

        // An Adventurer's Bag held at a Ragnarok class inventory's bag place never leaves it by the core's carried move (it can't be taken off).  One at a
        // Shared held bag place (from before the cut) may leave, so it can be cleaned up.  The stock opcodes stay with IsStartBagMoveRefused
        bool MayBagLeaveCarriedBagPlace(Player const* /*player*/, Item const* bag, uint8 /*inventory*/, uint8 inventoryWorld, std::string* reason) const override
        {
            if (bag == nullptr || ROWOW->StartBagItemTemplateID == 0 || bag->GetEntry() != ROWOW->StartBagItemTemplateID || inventoryWorld != MW_WORLD_MIDGARD)
                return true;
            if (reason != nullptr)
                *reason = "The Adventurer's Bags can't be taken off.";
            return false;
        }

#ifdef MW_CLASS_HANDLER_WORLD_ITEM_HOLD
        // MW-DEV chunk G4 (Nathan's descope, 2026-12-15, D3), mod-rowow's side of Lane Core's C4: RO items stay in Midgard, so no carried inventory
        // that isn't Midgard's own (the Shared bags, and the stock slots while a class set borrows them: inventory MW_CARRIED_INVENTORY_COUNT) holds
        // one out of Midgard.  Asked of the item's world (this handler for an RO item), never for the item's own world's inventory; placeWorld is the
        // world of the character's place (at a border, the destination's).  Lane Core's C4 defines MW_CLASS_HANDLER_WORLD_ITEM_HOLD with the core
        // virtual MWClassWorldHandler::CanInventoryHoldWorldItem
        // MW-DEV4 round 33 (IsRagnarokWorldItem, Integrator ruling: Pet Carriers are RO items): the core asks this for every item of Midgard's
        // range (proto->World); held in Midgard is what IsRagnarokWorldItem calls an RO item, the test of every G4 gate, so the two can't drift.  The
        // Adventurer's Bag (StartBagItemTemplateID) is in the range but neither an RO item nor a carrier: it stays held in Midgard as before this change
        // (the Integrator: "fine as is"; it sits in the Ragnarok tab's bag slots anyway).  With the module disabled no RO item list is loaded, so the
        // range test stays (as before)
        bool CanInventoryHoldWorldItem(Player const* /*player*/, ItemTemplate const* proto, uint8 /*inventory*/, uint8 placeWorld) const override
        {
            if (proto == nullptr || proto->World != MW_WORLD_MIDGARD || placeWorld == MW_WORLD_MIDGARD)
                return true;
            if (ROWOW->IsEnabled == false || (ROWOW->StartBagItemTemplateID != 0 && proto->ItemId == ROWOW->StartBagItemTemplateID))
                return false;
            return ROWOW->IsRagnarokWorldItem(proto) == false;
        }
#endif

        // MW-DEV chunk W3b phase B (W2.7, PHASEB-PLAN 9): the legacy import's check, for an item the core found in no place of its own: a pending row (a
        // set waiting for its class) or an uncut identity's put away row holds it.  One blocking read; no module memory (the switch's map thread)
        bool IsItemHeldByModule(ObjectGuid::LowType characterGuid, ObjectGuid::LowType itemGuid, std::string& where) const override
        {
            return ROWOW->IsItemHeldByModule(characterGuid, itemGuid, where);
        }

        // Chunk 10.5: a change of roles or alignment closed the class and it is in no slot (the core's _MailClosedClassEquipment).  Only marked here, on
        // the thread that runs the player (its map thread, or the world thread for a GM's change that needed no switch): its identity's things are
        // mailed by the session update once the player is settled and the identity in use is the one it stays (MailClosedClassIdentity)
        void OnClassClosed(Player* player, MWClassId cls) override
        {
            if (ROWOW->IsEnabled == false || cls.world != MW_WORLD_MIDGARD)
                return;
            ROWOWClassLinks* links = ROWOW->GetClassLinks(player);
            auto linkIter = links->LinksByClassID.find(cls.id);
            if (linkIter == links->LinksByClassID.end())
            {
                LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed by a change of roles or alignment and has no identity linked: nothing to mail", player->GetName(),
                    player->GetGUID().GetCounter(), cls.id, GetROClassName(cls.id));
                return;
            }
            links->ClosedClassIDsToMail.insert(cls.id);
            links->ClosedMailSaveRequests = 0;
            LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed by a change of roles or alignment: its identity {}'s worn set is mailed once the "
                "character is settled", player->GetName(), player->GetGUID().GetCounter(), cls.id, GetROClassName(cls.id), linkIter->second.IdentityID);
        }
    };

    ROWOWMidgardClassHandler ClassHandler;

    // GM .mwclass info: the identity in use and each linked class, the record beside the identity (research 15 section 3.6's check line).  The world
    // thread while the maps are idle; nothing is loaded for a player whose identity is not (a blocking read of the held identities' rows only)
    void AddROClassInfoLines(Player* player, std::vector<std::string>& lines)
    {
        if (ROWOW->IsEnabled == false || player == nullptr)
            return;
        ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        ROWOWClassLinks const* links = player->CustomData.Get<ROWOWClassLinks>(ClassLinksKey);
        if (identity == nullptr || identity->IsLoaded == false)
        {
            lines.push_back("Ragnarok: the identity is not loaded");
            return;
        }
        ROWOWJob const* job = ROWOW->GetJob(identity->JobID);
        ROWOWIdentitySummaries const* recordSummaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
        // MW-DEV chunk R3 (R3-PLAN P19, C8; research 15e 5.1): the identity in use by its ID, or none (the empty identity, D531), the shared zeny, and the old
        // save-slot pick from the record (read only).  (No word of the regressions' filter, "slot|dormant|level|roles", is in these lines: their cinfo keeps
        // the lines that name one)
        std::string const recordText = recordSummaries != nullptr ? Acore::StringFormat("the old save picked {} (identity {}), a record", uint32(recordSummaries->RecordedPick),
            recordSummaries->GetRecordedPickIdentityID()) : std::string("the old saves are not read yet");
        // MW-DEV chunk W4 (W4-PROOF F-1): out of the form the zeny every other read shows (GetOutOfFormZeny: StartZeny before anything is shared)
        uint32 const zeny = identity->IsInForm == true ? player->GetMoney() : ROWOW->GetOutOfFormZeny(player, *identity);
        if (identity->IdentityID == 0)
            lines.push_back(Acore::StringFormat("Ragnarok identity in use: none (the empty identity); zeny {}; {}", zeny, recordText));
        else
            lines.push_back(Acore::StringFormat("Ragnarok identity in use: {}, {}, job {} {}, base {} exp {}, job lv {}; {}; zeny {}; {}", identity->IdentityID,
                identity->Exists == true ? "made" : "not made yet", identity->JobID, job != nullptr ? ROWOW->GetJobDisplayName(identity->JobID) : "?", identity->BaseLevel, identity->BaseExp, identity->JobLevel,
                identity->ClassID != 0 ? Acore::StringFormat("linked to class {} {}", identity->ClassID, GetROClassName(identity->ClassID)) : std::string("unaligned"), zeny,
                recordText));
        // MW-DEV chunk R2 (R2-PLAN C7): the summaries (every made identity but the one in use, which the line above reads) and what the readers moved to
        // them answer.  (No word of the regressions' filter in it either: "job lv", never the other word)
        if (ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries"); summaries != nullptr &&
            summaries->IsLoaded == true)
        {
            std::string summaryText;
            uint32 madeCount = 0;
            for (auto const& summaryPair : summaries->ByID)
            {
                if (summaryPair.first == identity->IdentityID)
                    continue;
                ROWOWIdentityFacts const& facts = summaryPair.second.Facts;
                summaryText += Acore::StringFormat("{}{} job {} base {} job lv {} riding {} memo {}", madeCount == 0 ? "" : "; ", summaryPair.first, facts.JobID,
                    facts.BaseLevel, facts.JobLevel, summaryPair.second.HasRiding == true ? "y" : "n", facts.AdvJobID);
                madeCount++;
            }
            lines.push_back(Acore::StringFormat("Ragnarok identities known but the one in use: {} made{}{}; highest base {}; worldwalker {}; riding {}; any {}", madeCount,
                madeCount == 0 ? "" : ": ", summaryText, ROWOW->GetHighestBaseLevel(player), ROWOW->HasMidgardWorldwalkerJob(player) == true ? "y" : "n",
                ROWOW->HasLearnedPecoRiding(player) == true ? "y" : "n", ROWOW->HasAnyIdentity(player, *identity) == true ? "y" : "n"));
        }
        else
            lines.push_back("Ragnarok identities known: the summaries are not loaded");
        ROWOW->AddLentInfoLines(player, lines, false); // MW-DEV chunk 31-B23 (B23-PLAN 11): "Ragnarok identity lent: ..."
        if (links == nullptr || links->LinksByClassID.empty() == true)
        {
            lines.push_back(Acore::StringFormat("Ragnarok classes: none linked{}", links == nullptr ? " (links not loaded)" : ""));
            return;
        }
        std::string identityIDs;
        for (auto const& linkPair : links->LinksByClassID)
            identityIDs += Acore::StringFormat("{}{}", identityIDs.empty() == true ? "" : ",", linkPair.second.IdentityID);
        std::map<ObjectGuid::LowType, std::array<uint32, 3>> storedRows;     // job, base level, base exp
        if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `job`, `base_level`, `base_exp` FROM `mod_rowow_identity` WHERE `guid` IN ({})", identityIDs))
        {
            do
            {
                Field* fields = result->Fetch();
                storedRows[fields[0].Get<uint32>()] = { fields[1].Get<uint16>(), fields[2].Get<uint8>(), fields[3].Get<uint32>() };
            } while (result->NextRow());
        }
        for (auto const& linkPair : links->LinksByClassID)
        {
            uint16 const classID = linkPair.first;
            ROWOWClassLink const& link = linkPair.second;
            MWClassRecordRow const* row = player->GetClassRecord(MW_WORLD_MIDGARD, classID);
            std::string recordText = row != nullptr ? Acore::StringFormat("record ({}, {}) L{} xp {} peak {}", uint32(MW_WORLD_MIDGARD), classID, uint32(row->level), row->xp,
                uint32(row->peakLevel)) : Acore::StringFormat("record ({}, {}) NONE", uint32(MW_WORLD_MIDGARD), classID);
            bool const isInUse = link.IdentityID == identity->IdentityID;
            bool const isLent = identity->Lent != nullptr && link.IdentityID == identity->Lent->IdentityID; // MW-DEV chunk 31-B23 (B23-PLAN 11)
            uint32 jobID = 0;
            uint32 baseLevel = 0;
            uint32 baseExp = 0;
            bool hasValues = false;
            if (isInUse == true && identity->Exists == true)
            {
                jobID = identity->JobID;
                baseLevel = identity->BaseLevel;
                baseExp = identity->BaseExp;
                hasValues = true;
            }
            else if (auto storedIter = storedRows.find(link.IdentityID); storedIter != storedRows.end())
            {
                jobID = storedIter->second[0];
                baseLevel = storedIter->second[1];
                baseExp = storedIter->second[2];
                hasValues = true;
            }
            std::string compareText = hasValues == false ? std::string("the identity is not made yet") :
                (row != nullptr && row->level == baseLevel && row->xp == baseExp ? std::string("equal") : std::string("DIFFER"));
            std::string placeText = "in none of the three saves"; // (MW-DEV chunk R3: the old saves' record, read only)
            for (uint8 slotIndex = 0; recordSummaries != nullptr && slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
                if (recordSummaries->RecordedSlotIdentityIDs[slotIndex] == link.IdentityID)
                    placeText = Acore::StringFormat("save {}", slotIndex + 1);
            lines.push_back(Acore::StringFormat("Ragnarok class {} {}: {} / identity {} ({}, {}, {}) job {} base {} exp {}: {}; linked by {} at {}", classID,
                GetROClassName(classID), recordText, link.IdentityID, isInUse == true ? "in use" : (isLent == true ? "lent" : "held"), placeText, isInUse == true && hasValues == true ? "memory" :
                (hasValues == true ? "its row" : "no row"), jobID, baseLevel, baseExp, compareText, link.Source == ROWOW_CLASS_LINK_SOURCE_FILL ? "the fill" :
                (link.Source == ROWOW_CLASS_LINK_SOURCE_NEW ? "a class taken new" : (link.Source == ROWOW_CLASS_LINK_SOURCE_PLACEMENT ? "placement" :
                "a class taken (adopted)")), link.LinkedAt));
        }
    }
}

void ROWOWMod::RegisterGameFormHandler()
{
    sMWClassMgr->RegisterGameFormHandler(MW_WORLD_MIDGARD, &GameFormHandler);
}

void ROWOWMod::RegisterClassHandler()
{
    // Before BuildClassOwnership (startup, one thread): the handler, the travel spells every character has (never a class's: TODO T28's rule), and the
    // .mwclass info lines
    sMWClassMgr->RegisterWorldHandler(MW_WORLD_MIDGARD, &ClassHandler);
    for (uint32 spellID : { uint32(ROWOW_SPELL_WORLD_TRAVEL), uint32(ROWOW_SPELL_WORLD_RETURN), uint32(ROWOW_SPELL_FOLLOWER_ORDER) })
        sMWClassMgr->RegisterCharacterWideSpell(spellID);
    sMWClassMgr->RegisterInfoLineProvider(AddROClassInfoLines);
}

void ROWOWMod::FlushCharacterWrites(ObjectGuid::LowType guid) const
{
    // Everything queued for the character before this is written (a save, the commit of an identity put away), so its identities' rows read after it
    // are current (as MailClosedClassIdentity does).  Waited for: the caller's thread may block.  MW-DEV chunk R3 (R3-DESIGN-CHECK M2): a member now, so
    // SwapIdentityInUse flushes with it.  ONE waited commit, never a loop until the whole queue is empty (a world-thread stall on a loaded server).  It
    // relies on CharacterDatabase.WorkerThreads = 1 (this env's worldserver.conf and the dist default): the one connection runs the async queue in
    // order, so this commit returns only after everything queued before it.  With more worker threads it would have to wait on each connection.
    // MW-DEV chunk R3's fix batch (R3-REVIEW S3, a lane decision): the setting is read at startup (CheckCharacterWorkerThreads).  With 1 (Live today)
    // nothing changes here.  With another value the startup has logged one error naming the risk (a swap that reads an identity's rows before its
    // queued save is written, whose next save then writes the old values back: a rollback of exp, levels, stats, skills, positions, variables), and
    // this waits for the whole queue instead (WaitForQueuedCharacterWrites, as the carried-set cut does): waited commits until the queue is empty.
    // That narrows the window but does not close it (a write another connection already took off the queue may still be running): a mitigation, not
    // a fix; the setting must be 1.  The core refuses to start with more than one anyway (World.cpp, the account bank's gate), so this is a backstop
    if (IsCharacterWriteOrderUnsure == true)
    {
        if (WaitForQueuedCharacterWrites() == false)
            LOG_ERROR("module.ROWOW", "FlushCharacterWrites ({}): the characters database's async queue is still not empty after 10 waits; the identity's rows "
                "read now may be older than its queued save (CharacterDatabase.WorkerThreads is not 1)", guid);
        return;
    }
    CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
    CharacterDatabasePreparedStatement* lockStmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
    lockStmt->SetData(0, guid);
    flushTrans->Append(lockStmt);
    CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
}

void ROWOWMod::CheckCharacterWorkerThreads()
{
    // MW-DEV chunk R3's fix batch (R3-REVIEW S3): OnWorldDataLoaded (OnStartup before ROWOW (b)), once (one thread, no session yet).  The same read as the core's (DatabaseLoader, World.cpp)
    // and mod-everquest's warning.  1: nothing changes.  Else one error at start, and FlushCharacterWrites waits for the whole queue (see there)
    int32 const workerThreads = sConfigMgr->GetOption<int32>("CharacterDatabase.WorkerThreads", 1);
    IsCharacterWriteOrderUnsure = workerThreads != 1;
    if (IsCharacterWriteOrderUnsure == true)
        LOG_ERROR("module.ROWOW", "ROWOWMod expects CharacterDatabase.WorkerThreads to be 1 (it is {}). With more than one, a Ragnarok identity read back right after "
            "it was put away (a Midgard round trip, a class change) can miss its queued save, and its next save writes the old values back (exp, levels, stats, "
            "skills, positions, variables). Each identity change now waits for the whole characters queue, which narrows this but does not close it: set it to 1.",
            workerThreads);
}

ROWOWClassLinks* ROWOWMod::GetClassLinks(Player* player)
{
    ROWOWClassLinks* links = player->CustomData.GetDefault<ROWOWClassLinks>(ClassLinksKey);
    if (links->IsLoaded == true)
        return links;
    links->IsLoaded = true;
    // Chunk 10.5: the links' first read in a session (the login): the session update looks once for a linked class that is closed and in no slot, so a mark
    // a logout dropped is offered again (the load may be lazy, on another thread, where the class set is not read: only the flag is set here)
    links->IsClosedCheckPending = true;
    if (QueryResult result = CharacterDatabase.Query("SELECT `class_id`, `identity`, `linked_at`, `source` FROM `mod_rowow_class_identity` WHERE `guid` = {}",
        player->GetGUID().GetCounter()))
    {
        do
        {
            Field* fields = result->Fetch();
            ROWOWClassLink& link = links->LinksByClassID[fields[0].Get<uint16>()];
            link.IdentityID = fields[1].Get<uint32>();
            link.LinkedAt = fields[2].Get<uint32>();
            link.Source = fields[3].Get<uint8>();
        } while (result->NextRow());
    }
    return links;
}

uint16 ROWOWMod::GetIdentityClassID(Player* player, ObjectGuid::LowType identityID)
{
    if (IsEnabled == false || identityID == 0)
        return 0;
    for (auto const& linkPair : GetClassLinks(player)->LinksByClassID)
        if (linkPair.second.IdentityID == identityID)
            return linkPair.first;
    return 0;
}

uint16 ROWOWMod::GetActiveROClassID(Player const* player)
{
    // The Primary first (chunk 10.10 opens it), then the Secondary.  The Bonus is never a Ragnarok class (no bonus rule names world 1)
    for (MWActiveClass const* slot : { &player->GetPrimaryClass(), &player->GetSecondaryClass() })
        if (slot->IsSet() && slot->cls.world == MW_WORLD_MIDGARD)
            return slot->cls.id;
    return 0;
}

void ROWOWMod::SelectActiveClassIdentityAtLoad(Player* player, ROWOWIdentity& identity)
{
    // GetIdentity's, between the save slots' load and the identity's: with a Ragnarok class active, its identity is the one loaded, so a login on a Ragnarok
    // map enters the form as the class's.  An active class with no link (a crash between the switch's commit and its handler's) is linked here, during the
    // login only (the world thread, the player in no map): never from a lazy load on another thread.  MW-DEV chunk R1 batch 2 (Lane Core's go-live
    // TODO row): EVERY seated Ragnarok class with no link is linked, the Primary first, then the Secondary (before, only the one GetActiveROClassID
    // names, so a second one stayed unlinked).  Each LinkClassIdentity sees the links the one before committed (memory after its commit; the identity in
    // use is its candidate only while it is linked to no class; mod_rowow_class_identity's UNIQUE(identity) too), so no identity is linked twice.  The
    // identity in use is chosen after both, from GetActiveROClassID's class (the Primary's when it is a Ragnarok class), as before
    if (IsEnabled == false)
        return;
    uint16 classID = GetActiveROClassID(player);
    if (classID == 0)
        return;
    ROWOWClassLinks* links = GetClassLinks(player);
    if (player->GetSession() != nullptr && player->GetSession()->PlayerLoading() == true && player->IsProfileSwapReloading() == false)
    {
        MWActiveClass const& primary = player->GetPrimaryClass();
        MWActiveClass const& secondary = player->GetSecondaryClass();
        if (primary.IsSet() && primary.cls.world == MW_WORLD_MIDGARD && links->LinksByClassID.count(primary.cls.id) == 0)
            LinkClassIdentity(player, identity, primary.cls.id, "the login's repair: the Primary, active with no identity", false); // MW-DEV R1: before its rows load
        if (secondary.IsSet() && secondary.cls.world == MW_WORLD_MIDGARD && links->LinksByClassID.count(secondary.cls.id) == 0)
            LinkClassIdentity(player, identity, secondary.cls.id, "the login's repair: the Secondary, active with no identity", false);
    }
    ObjectGuid::LowType identityID = 0;
    if (auto linkIter = links->LinksByClassID.find(classID); linkIter != links->LinksByClassID.end())
        identityID = linkIter->second.IdentityID;
    if (identityID == 0 || identityID == identity.IdentityID)
        return;
    identity.IdentityID = identityID;
    // (MW-DEV chunk R3, R3-PLAN P21: no save slot follows it; the old pick is the record's, named here for the log only.  GetDefault: inside GetIdentity)
    ROWOWIdentitySummaries const* summaries = player->CustomData.GetDefault<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
    LOG_INFO("module.ROWOW", "{} ({}): its Ragnarok class {} {} is active, so its identity {} is the one in use (the old save picked {}, identity {}: a record)", player->GetName(),
        player->GetGUID().GetCounter(), classID, GetROClassName(classID), identityID, uint32(summaries->RecordedPick), summaries->GetRecordedPickIdentityID());
}

ObjectGuid::LowType ROWOWMod::LinkClassIdentity(Player* player, ROWOWIdentity& identity, uint16 classID, char const* why, bool isInUseRowsLoaded)
{
    // A class taken (research 15 section 3.4): its link if it has one; else (MW-DEV chunk 10.12's fix batch, review M1) the identity in use when it is
    // eligible for the class, as the seat gate asks it (CanSeatROClassOnMap: in the form the identity in use cannot change): a made one is adopted, one
    // not made yet is the class's new identity, made at its first arrival in Midgard (MW-DEV chunk R3, R3-PLAN N10: the empty identity in use, ID 0, is
    // eligible for nothing, so a first-timer gets a new identity ID, no longer its GUID; a GUID identity from before stays as it is); else (MW-DEV chunk R1, research
    // 15e 3.5's last paragraph, D536) the deepest eligible waiting identity of the character, Babies included (PickAdoptedClassIdentity); else a new
    // identity ID (Q7: no limit of three), the identity made as any other.  The link, the record and the identity's placement row (outcome 2: the
    // identity -> character index stays whole) in one transaction of their own, waited for (the player's own thread).  0 when it could not be done
    // (R1's fix batch, R1-REVIEW S3: also when the core refuses the record, a class switch pending: nothing is committed).  MW-DEV chunk W3b phase B
    // (G17, PHASEB-PLAN 5.2): a committed link is an adoption trigger (a flag: the session update adopts, after its own flush; no marker yet: it waits).
    // isInUseRowsLoaded false: the login's repair, before the identity in use's rows are loaded (GetIdentity sets IsLoaded first): its rows are read,
    // after one flush (the world thread).  True (a class taken, the player's map thread): no flush, memory first (PickAdoptedClassIdentity)
    ROWOWClassLinks* links = GetClassLinks(player);
    if (auto linkIter = links->LinksByClassID.find(classID); linkIter != links->LinksByClassID.end())
        return linkIter->second.IdentityID;
    MWClassId cls(MW_WORLD_MIDGARD, classID);
    std::vector<MWClassStage> const& stages = sMWClassMgr->GetClassStages(cls);
    if (sMWClassMgr->GetClassInfo(cls) == nullptr || stages.empty() == true)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} has no registry row or no line (mw_class_stage), so no identity was linked to it ({})", player->GetName(),
            player->GetGUID().GetCounter(), classID, why);
        return 0;
    }
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();

    // 1. The identity in use
    ROWOWIdentityFacts inUseFacts;
    inUseFacts.JobID = ROWOW_JOB_NOVICE;
    bool inUseOpen = false;
    // R1 batch 2 (N4): the identity in use from memory only when its rows are loaded (AreRowsLoaded); the login's repair (before they are) reads them
    bool const isInUseReadFromRows = isInUseRowsLoaded == false || identity.AreRowsLoaded == false;
    if (isInUseReadFromRows == false)
        inUseOpen = IsInUseIdentityOpenForClass(player, identity, *links, classID, nullptr, &inUseFacts);
    else
        FlushCharacterWrites(guid); // The login's repair (the world thread): once, for the identity in use's rows and PickAdoptedClassIdentity's
    if (isInUseReadFromRows == true && identity.IdentityID != 0 && GetIdentityClassID(player, identity.IdentityID) == 0)
    {
        std::map<ObjectGuid::LowType, ROWOWIdentityFacts> factsByID = ReadIdentityFacts({ identity.IdentityID });
        if (auto factsIter = factsByID.find(identity.IdentityID); factsIter != factsByID.end())
            inUseFacts = factsIter->second;
        inUseOpen = IsIdentityEligibleForClass(player, *links, identity.IdentityID, inUseFacts, classID);
        if (inUseOpen == false)
            LOG_INFO("module.ROWOW", "{} ({}): the login's repair: identity {} in use (job {}, memo {}) is not eligible for Ragnarok class {} {} (its lines, the memo, or closed by "
                "the alignment or roles): another identity or a new one is linked", player->GetName(), guid, identity.IdentityID, inUseFacts.JobID, inUseFacts.AdvJobID,
                classID, GetROClassName(classID));
    }

    ObjectGuid::LowType identityID = 0;
    uint8 source = 0;
    ROWOWIdentityFacts linkedFacts;
    linkedFacts.JobID = ROWOW_JOB_NOVICE;
    if (inUseOpen == true)
    {
        identityID = identity.IdentityID;
        linkedFacts = inUseFacts;
        source = inUseFacts.IsMade == true ? ROWOW_CLASS_LINK_SOURCE_ADOPTED : ROWOW_CLASS_LINK_SOURCE_NEW;
    }
    else
    {
        // 2. The deepest eligible waiting identity (D536), else 3. a new identity
        ROWOWIdentityFacts adoptedFacts;
        ObjectGuid::LowType adoptedID = PickAdoptedClassIdentity(player, identity, *links, classID, adoptedFacts, isInUseRowsLoaded == false);
        if (adoptedID != 0)
        {
            identityID = adoptedID;
            linkedFacts = adoptedFacts;
            source = ROWOW_CLASS_LINK_SOURCE_ADOPTED;
        }
        else
        {
            identityID = ++LastIdentityID;
            source = ROWOW_CLASS_LINK_SOURCE_NEW;
        }
    }
    uint8 level = linkedFacts.IsMade == true ? uint8(std::clamp<uint32>(linkedFacts.BaseLevel, 1, 255)) : 1;
    uint32 xp = linkedFacts.IsMade == true ? linkedFacts.BaseExp : 0;
    // MW-DEV4 F1 (the Integrator's first-visit ruling: a level is NEVER lowered): a class record already above the linked identity's level (a record
    // with no identity behind it, Lane Core's casesfv FV9) keeps its level and xp; the record is still written (the same refusal, undo and row).  The
    // identity keeps its own level; the reports below the record (ReportClassFacts) and the load's drift guard leave the record until the identity
    // passes it.  An equal or higher identity level is linked as before
    uint8 const linkedLevel = level;
    bool const isRecordKept = KeepHigherClassRecord(player, classID, level, xp);
    int32 step = -1;
    uint16 memoClassID = 0;
    bool isMemoContradicted = false;
    GetIdentityClassLines(linkedFacts, step, memoClassID, isMemoContradicted);

    uint32 linkedAt = uint32(GameTime::GetGameTime().count());
    ROWOWPlacementRow row;
    row.IdentityID = identityID;
    row.Outcome = ROWOW_PLACEMENT_OUTCOME_LINKED_BEFORE;
    row.ClassID = classID;
    row.JobID = linkedFacts.JobID;
    row.BaseLevel = linkedFacts.IsMade == true ? linkedFacts.BaseLevel : 0;
    row.JobLevel = linkedFacts.IsMade == true ? linkedFacts.JobLevel : 0;
    row.Step = step;
    row.AdvJobID = linkedFacts.AdvJobID;
    row.Reason = Acore::StringFormat("linked by a class taken ({})", why);
    row.UpdatedAt = linkedAt;
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    trans->Append("INSERT INTO `mod_rowow_class_identity` (`guid`, `class_id`, `identity`, `linked_at`, `source`) VALUES ({}, {}, {}, {}, {})",
        guid, classID, identityID, linkedAt, uint32(source));
    // R1's fix batch (R1-REVIEW S3): a record the core refuses (it logged why: a class switch pending) is no link: the transaction is dropped, nothing
    // changed (no UndoClassProgress: the refusal kept nothing to undo)
    if (player->SetClassProgress(cls, level, xp, trans) == false)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): the core refused Ragnarok class {} {}'s record for identity {}, so its link was not committed and the class has no identity yet ({}; "
            "the next login's repair or the next time it is taken tries again)", player->GetName(), guid, classID, GetROClassName(classID), identityID, why);
        return 0;
    }
    AppendPlacementRow(trans, guid, row);
    if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): the link of Ragnarok class {} {} to identity {} did not commit, so the class has no identity yet ({}; the next login tries again)",
            player->GetName(), guid, classID, GetROClassName(classID), identityID, why);
        // MW-DEV chunk 10.10b: the class record SetClassProgress changed in memory goes back exactly (a seated Primary's own level never moved: the core
        // moves it only at the next update)
        player->UndoClassProgress(cls);
        return 0;
    }
    ROWOWClassLink& link = links->LinksByClassID[classID];
    link.IdentityID = identityID;
    link.LinkedAt = linkedAt;
    link.Source = source;
    MarkROProgression(player); // MW-DEV chunk 35-R1b (M8): the row's source (FillROProgressionSummary reads the link)
    MarkClassBook(player); // MW-DEV 68b (PLAN-68b S1): a link (a class's stage, the waiting list)
    links->RequestAdoption(classID); // MW-DEV chunk W3b phase B: an adoption trigger
    links->IsWornMigrationPending = true; // MW-DEV4 chunk R8b-5: the linked identity's old world-1 set migrates in session (Q31)
    if (identity.IdentityID == identityID)
        identity.ClassID = classID;
    if (isRecordKept == true)
        LogKeptClassRecord(player, classID, identityID, linkedLevel, level, nullptr);
    LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} {}: linked to {} identity {} (record level {} xp {}; its placement row: outcome 2)", player->GetName(), guid,
        classID, GetROClassName(classID), why, source == ROWOW_CLASS_LINK_SOURCE_ADOPTED ? Acore::StringFormat("its {} {} ({})", identityID == identity.IdentityID ?
        "in use" : "waiting", GetROJobNameText(linkedFacts.JobID), linkedFacts.JobID) : std::string("a new"), identityID, uint32(level), xp);
    return identityID;
}

void ROWOWMod::MakeSecondaryLinkedIdentity(Player* player, ROWOWIdentity& body, uint16 classID, ObjectGuid::LowType identityID, char const* why, bool isAtLentLoad)
{
    // MW-DEV4 round 32 (Lane RO, SECMAKE; the Integrator's ruling on Nathan's rule: the Secondary gets half the Primary's exp in every world, a fresh one
    // too).  The gap: a class taken as the Secondary with a new identity left it not made until its own first entry into Midgard, so its lent part
    // loaded not made and GainLentExp held every share.  Now the linked identity is made with a first entry's own rows (AppendLinkMadeIdentityRows) in
    // one async transaction: no flush, read or wait here.
    //   - OnClassActivated (the player's map thread) calls it for a link it has just made: source NEW there is a fresh ID (++LastIdentityID; an ID with a
    //     marker or a pending set is never given out), so it has no row and is no reset identity: memory tests only.
    //   - UpdateLentIdentity (isAtLentLoad: the world thread, the maps idle, after its flush) calls it when the part it loaded is not made (an older link,
    //     a login with the Secondary seated): one marker read (IsIdentityCarriedSetCut) skips a reset identity, which its own first entry makes again
    //     by the reset's rules (MakeNewIdentity: IsRemadeByReset).
    // Only a link of source NEW (an adopted or placed identity is made already); never the identity in use (its first entry makes it: rows behind a
    // loaded identity with Exists false would be overwritten by that entry's save); never one whose summary says made; once per ID per session
    // (LinkMadeIdentityIDs).  Every INSERT is INSERT IGNORE.  Unlinking or clearing the Secondary leaves the row as a first entry's would stay.
    // The rows' readers all flush first: the lent load (UpdateLentIdentity step 5, or the swap's own flush), the adoption (RunAdoption), the placement.
    // The share credited before the lent load (CreditClassExperience, NOT_LOADED: E6's relative UPDATE, async) is queued after this commit on the same
    // queue (CharacterDatabase.WorkerThreads 1), so it lands on the row.  A part in memory for this ID, loaded not made, is detached and its load asked
    // again (flags only, as OnClassLentChanged), so no stale "not made" part stays
    if (IsEnabled == false || player == nullptr || identityID == 0 || IsLoginRefused(player) == true)
        return;
    ROWOWClassLinks* links = GetClassLinks(player);
    auto linkIter = links->LinksByClassID.find(classID);
    if (linkIter == links->LinksByClassID.end() || linkIter->second.IdentityID != identityID || linkIter->second.Source != ROWOW_CLASS_LINK_SOURCE_NEW)
        return;
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
    if (identityID == body.IdentityID)
    {
        if (body.Exists == false)
            LOG_INFO("module.ROWOW", "{} ({}): Ragnarok Secondary {} {}: its new identity {} is the identity in use, so it is not made at the link (its first entry makes it; {})",
                player->GetName(), guid, classID, GetROClassName(classID), identityID, why);
        return;
    }
    if (ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries"))
        if (summaries->IsLoaded == true && summaries->ByID.count(identityID) != 0)
            return;
    if (links->LinkMadeIdentityIDs.insert(identityID).second == false)
        return;
    if (isAtLentLoad == true && IsIdentityCarriedSetCut(identityID) == true)
    {
        LOG_INFO("module.ROWOW", "{} ({}): Ragnarok Secondary {} {}: its identity {} has a carried-set marker and no row (reset), so it is not made at the lent load (its "
            "first entry makes it again; {})", player->GetName(), guid, classID, GetROClassName(classID), identityID, why);
        return;
    }
    std::unique_ptr<ROWOWIdentity> made = std::make_unique<ROWOWIdentity>();
    made->IsLoaded = true;
    made->IdentityID = identityID;
    made->ClassID = classID;
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    bool const isMarkerAppended = AppendLinkMadeIdentityRows(player, body, *made, trans);
    CharacterDatabase.CommitTransaction(trans);
    if (isMarkerAppended == true)
        NoteCarriedSetCutMarkerWritten(); // As SaveIdentity: told at the append (a failed transaction is no loss)
    // Memory as a relog would read it: its summary (made), the progression mark, its class's adoption trigger (as MakeNewIdentity's)
    if (ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries"); summaries != nullptr && summaries->IsLoaded == true)
        UpdateIdentitySummary(player, *made);
    MarkROProgression(player);
    links->RequestAdoption(classID);
    if (body.Lent != nullptr && body.Lent->IdentityID == identityID && body.Lent->Exists == false)
    {
        body.Lent->IsLentDetached = true;
        links->IsLentSelectPending = true;
        links->LentRetryTick = 0;
    }
    LOG_INFO("module.ROWOW", "{} ({}): Ragnarok Secondary {} {}: its new identity {} made at the link (job {}, base {}, job {})", player->GetName(), guid, classID,
        GetROClassName(classID), identityID, uint32(made->JobID), uint32(made->BaseLevel), uint32(made->JobLevel));
}

ObjectGuid::LowType ROWOWMod::AppendCreationClassLink(ObjectGuid::LowType guid, uint16 classID, uint32 linkedAt, CharacterDatabaseTransaction trans)
{
    // MW-DEV chunk 18.6 (18.6-PLAN 2.2, B3): a character created with a Ragnarok class: the class's link to a new identity ID (source NEW, as a class
    // taken new) and that link's placement row (outcome LINKED_BEFORE, the facts of an identity not made yet: a Novice at step 0 of its line, levels 0,
    // as LinkClassIdentity writes them for a new identity), appended to the creation's transaction (AppendCreateRows, the world thread).  No record:
    // the core wrote the held one (InitClassSetAtCreate, _SaveClassSet).  No memory state: the first login loads the rows.  A plain INSERT for the
    // link: a collision stops the creation (CHAR_CREATE_ERROR), never hidden.  LastIdentityID is atomic; a value burnt by a creation that did not
    // commit is harmless (LoadLastIdentityID takes the MAX at the next start)
    ObjectGuid::LowType const identityID = ++LastIdentityID;
    trans->Append("INSERT INTO `mod_rowow_class_identity` (`guid`, `class_id`, `identity`, `linked_at`, `source`) VALUES ({}, {}, {}, {}, {})",
        guid, classID, identityID, linkedAt, uint32(ROWOW_CLASS_LINK_SOURCE_NEW));
    ROWOWIdentityFacts facts;
    facts.JobID = ROWOW_JOB_NOVICE;
    int32 step = -1;
    uint16 memoClassID = 0;
    bool isMemoContradicted = false;
    GetIdentityClassLines(facts, step, memoClassID, isMemoContradicted);
    ROWOWPlacementRow row;
    row.IdentityID = identityID;
    row.Outcome = ROWOW_PLACEMENT_OUTCOME_LINKED_BEFORE;
    row.ClassID = classID;
    row.JobID = ROWOW_JOB_NOVICE;
    row.BaseLevel = 0;
    row.JobLevel = 0;
    row.Step = step;
    row.AdvJobID = 0;
    row.Reason = "linked at creation";
    row.UpdatedAt = linkedAt;
    row.ChangedBy = 0;
    AppendPlacementRow(trans, guid, row);
    return identityID;
}

ObjectGuid::LowType ROWOWMod::PickAdoptedClassIdentity(Player* player, ROWOWIdentity const& identity, ROWOWClassLinks& links, uint16 classID,
    ROWOWIdentityFacts& adoptedFacts, bool isLoginRepair)
{
    // MW-DEV chunk R1 (research 15e 3.5's last paragraph, D536): the placement's rule for one class.  The character's identities but the one in use (its
    // save slots', and the placement rows' (an identity a GM unlinked, in no save slot)), linked to no class, made, eligible for the class
    // (IsIdentityEligibleForClass: Babies as their adult job, the Valkyrie's memo, open); the deepest by research 15e 3.3's key.
    // R1's fix batch (R1-REVIEW S2): where they are read from.
    //   - The login's repair (isLoginRepair: the world thread; LinkClassIdentity flushed): the rows of GetCharacterIdentityIDs' identities (MW-DEV R2; the
    //     same set as the save slots' and the placement rows' of before).
    //   - A class taken (OnClassActivated: the player's map thread, inside the switch): no flush and no read.  MW-DEV chunk R2 (R2-PLAN A9): the summaries
    //     (job, levels, base exp, memo of every made identity, in a save slot or not: a class's new identity, one a GM unlinked; loaded with the
    //     identity, kept at each put away by SwapIdentityInUse, so as fresh as a flushed read).  Before R2 the save slots' lines, and the placement-only
    //     identities' rows read here
    adoptedFacts = ROWOWIdentityFacts();
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
    auto isCandidate = [&identity, &links](ObjectGuid::LowType identityID) -> bool
    {
        if (identityID == 0 || identityID == identity.IdentityID)
            return false;
        for (auto const& linkPair : links.LinksByClassID)
            if (linkPair.second.IdentityID == identityID)
                return false;
        return true;
    };
    std::map<ObjectGuid::LowType, ROWOWIdentityFacts> factsByID;
    if (isLoginRepair == true)
    {
        std::vector<ObjectGuid::LowType> identityIDs;
        auto addID = [&](ObjectGuid::LowType identityID)
        {
            if (isCandidate(identityID) == true && std::find(identityIDs.begin(), identityIDs.end(), identityID) == identityIDs.end())
                identityIDs.push_back(identityID);
        };
        // MW-DEV chunk R2 (R2-PLAN A9, C3): the character's identities from the database's set (GetCharacterIdentityIDs: its GUID, save slot rows, links
        // and placement rows; no cut markers), read after LinkClassIdentity's flush.  The same set as before (the save slots' IDs and the placement rows)
        for (ObjectGuid::LowType identityID : GetCharacterIdentityIDs(guid, false))
            addID(identityID);
        factsByID = ReadIdentityFacts(identityIDs);
    }
    else
    {
        // The summaries only (made identities): no read on the map thread
        for (auto const& summaryPair : GetIdentitySummaries(player)->ByID)
            if (isCandidate(summaryPair.first) == true)
                factsByID[summaryPair.first] = summaryPair.second.Facts;
    }
    ObjectGuid::LowType adoptedID = 0;
    int32 adoptedStep = -1;
    for (auto const& factsPair : factsByID)
    {
        if (IsIdentityEligibleForClass(player, links, factsPair.first, factsPair.second, classID) == false)
            continue;
        int32 step = -1;
        uint16 memoClassID = 0;
        bool isMemoContradicted = false;
        GetIdentityClassLines(factsPair.second, step, memoClassID, isMemoContradicted);
        if (isMemoContradicted == true)
            LOG_INFO("module.ROWOW", "{} ({}): identity {}'s Valkyrie memo {} fits none of its job {}'s lines, so it may take any of them (research 15e D530)", player->GetName(),
                guid, factsPair.first, factsPair.second.AdvJobID, factsPair.second.JobID);
        if (adoptedID == 0 || IsIdentityDeeper(factsPair.first, factsPair.second, step, adoptedID, adoptedFacts, adoptedStep) == true)
        {
            adoptedID = factsPair.first;
            adoptedFacts = factsPair.second;
            adoptedStep = step;
        }
    }
    return adoptedID;
}

bool ROWOWMod::IsIdentityDeeper(ObjectGuid::LowType aID, ROWOWIdentityFacts const& a, int32 aStep, ObjectGuid::LowType bID, ROWOWIdentityFacts const& b, int32 bStep)
{
    // The depth key (research 15e 3.3, research 32 D1513): the step, base level, job level, an adult job before a Baby job, then the lower identity ID.
    // True when a is deeper than b.  MW-DEV chunk R2: a ROWOWMod member (was this file's own), so the look's fallback (D534) orders by it too
    if (aStep != bStep)
        return aStep > bStep;
    if (a.BaseLevel != b.BaseLevel)
        return a.BaseLevel > b.BaseLevel;
    if (a.JobLevel != b.JobLevel)
        return a.JobLevel > b.JobLevel;
    ROWOWJob const* aJob = ROWOW->GetJob(a.JobID);
    ROWOWJob const* bJob = ROWOW->GetJob(b.JobID);
    bool const isABaby = aJob != nullptr && aJob->IsBaby == true;
    bool const isBBaby = bJob != nullptr && bJob->IsBaby == true;
    if (isABaby != isBBaby)
        return isABaby == false;
    return aID < bID;
}

std::vector<uint16> ROWOWMod::GetIdentityClassLines(ROWOWIdentityFacts const& facts, int32& step, uint16& memoClassID, bool& isMemoContradicted) const
{
    // research 15e 3.2 steps 1 to 4: the adult job (a Baby read as its adult job, D529), the Ragnarok classes whose line holds it (either gender's job of
    // the step), in list order; for a High Novice or a high first job with a memo, only the memo's class (Gypsy's 4021 read as the class 4020) when its
    // line holds the job, else every line (the memo missing or contradicting: D530; the caller logs it).  The registry and the job table: any thread
    step = -1;
    memoClassID = 0;
    isMemoContradicted = false;
    std::vector<uint16> lines;
    if (GetJob(facts.JobID) == nullptr)
        return lines;
    uint16 const adultJobID = GetNonBabyJobID(facts.JobID);
    for (MWClassId const& cls : sMWClassMgr->GetClassIds())
    {
        if (cls.world != MW_WORLD_MIDGARD)
            continue;
        int32 lineStep = GetJobStepOnClassLine(sMWClassMgr->GetClassStages(cls), adultJobID);
        if (lineStep < 0)
            continue;
        lines.push_back(cls.id);
        if (step < 0)
            step = lineStep;
    }
    std::sort(lines.begin(), lines.end(), [](uint16 a, uint16 b) { return GetROClassListOrder(a) < GetROClassListOrder(b); });
    if (lines.empty() == false && adultJobID >= ROWOW_JOB_NOVICE_HIGH && adultJobID <= ROWOW_JOB_NOVICE_HIGH + ROWOW_JOB_THIEF && facts.AdvJobID != 0)
    {
        uint32 const memoJobID = facts.AdvJobID == ROWOW_JOB_GYPSY ? uint32(ROWOW_JOB_CLOWN) : facts.AdvJobID;
        auto memoIter = std::find_if(lines.begin(), lines.end(), [memoJobID](uint16 classID) { return uint32(classID) == memoJobID; });
        if (memoIter != lines.end())
        {
            memoClassID = *memoIter;
            lines = { memoClassID };
        }
        else
            isMemoContradicted = true;
    }
    return lines;
}

void ROWOWMod::GetROClassMetaProgress(Player const* player, MWClassRecordRow const& row, uint16& num, uint16& den) const
{
    // MW-DEV4 Meta step 1 (Lane RO; the core's GetMetaProgress seam, MWClasses.h, 30-M2a-2): a Ragnarok class record's progress in base level-ups.
    // den: the line's total, the sum over its base-level runs of (MaxBaseLevel - 1), MaxBaseLevel from the job table as loaded.  A run is the steps
    // from the line's start, or from a rebirth (a step whose job is transcendent after one that is not: the Valkyrie's High Novice), to the next one;
    // its MaxBaseLevel is the highest of its steps' jobs (either gender's), as the base level carries over the job changes of a run.  A Baby is never
    // reborn: its line is the first run only.  num: the earlier runs in full, plus the current run's highest base level less 1.  The level is the
    // record's own (the identity's base level), never an effective one; the record's peak is read in the first run only, as it is never lowered
    // (PCResetLvl leaves it at the first run's top), so a reborn record reads its level.  Only the run is taken from the linked identity's job.
    // No answer (den 0, no points) when the module is off, the class has no line or no link, or the identity's job is not in memory (not loaded,
    // not made, or off its line after a GM's .ro job): never the core's default, min(max(peak, level), top) / top, as the core keeps the highest
    // points ever computed (Player::GetMetaPoints: earned = max(stored, computed)), and that default would read a reborn record's peak (99) as a
    // whole line.  Memory only (CustomData.Get, as GetFirstClassFor: never GetIdentity, GetClassLinks or GetIdentitySummaries, which may read the
    // database): the player's map thread, or the world thread while the maps are idle.  The registry and the job table are frozen at startup
    num = 0;
    den = 0;
    if (IsEnabled == false || player == nullptr || row.world != MW_WORLD_MIDGARD)
        return;
    uint16 const classID = uint16(row.key);
    std::vector<MWClassStage> const& stages = sMWClassMgr->GetClassStages(MWClassId(MW_WORLD_MIDGARD, classID));
    if (stages.empty() == true)
        return;

    // The linked identity's job: the identity in use (the body), else the lent one, else its summary (a held identity, as of its put away)
    ROWOWClassLinks const* links = player->CustomData.Get<ROWOWClassLinks>(ClassLinksKey);
    if (links == nullptr || links->IsLoaded == false)
        return;
    auto linkIter = links->LinksByClassID.find(classID);
    if (linkIter == links->LinksByClassID.end() || linkIter->second.IdentityID == 0)
        return;
    ObjectGuid::LowType const identityID = linkIter->second.IdentityID;
    uint16 jobID = 0;
    bool isJobKnown = false;
    if (ROWOWIdentity const* body = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity"); body != nullptr && body->AreRowsLoaded == true)
    {
        if (body->IdentityID == identityID && body->Exists == true)
        {
            jobID = body->JobID;
            isJobKnown = true;
        }
        else if (body->Lent != nullptr && body->Lent->IdentityID == identityID && body->Lent->Exists == true)
        {
            jobID = body->Lent->JobID;
            isJobKnown = true;
        }
    }
    if (isJobKnown == false)
    {
        ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
        if (summaries == nullptr || summaries->IsLoaded == false)
            return;
        auto summaryIter = summaries->ByID.find(identityID);
        if (summaryIter == summaries->ByID.end() || summaryIter->second.Facts.IsMade == false)
            return;
        jobID = summaryIter->second.Facts.JobID;
    }
    ROWOWJob const* job = GetJob(jobID);
    if (job == nullptr)
        return;
    int32 const jobStep = GetJobStepOnClassLine(stages, GetNonBabyJobID(jobID));
    if (jobStep < 0)
        return;

    // The runs, in step order (steps run from 0 with none missing, as GetBabyLineEndStep reads them)
    std::vector<uint32> runTops; // Each run's MaxBaseLevel
    std::vector<uint32> runFirstSteps;
    int32 jobRun = -1;
    bool wasUpper = false;
    for (uint32 step = 0; step < stages.size(); step++)
    {
        uint32 stepTop = 0;
        bool isUpper = false;
        bool isFound = false;
        for (MWClassStage const& stage : stages)
        {
            if (stage.Step != step)
                continue;
            isFound = true;
            for (uint16 stageJobID : { stage.StageId, stage.StageIdFemale })
            {
                if (stageJobID == 0 && stage.StageId != 0)
                    continue; // StageIdFemale 0: the same as StageId (the Novice's StageId is 0 itself)
                if (ROWOWJob const* stageJob = GetJob(stageJobID))
                {
                    stepTop = std::max(stepTop, stageJob->MaxBaseLevel);
                    isUpper = isUpper || stageJob->IsUpper == true;
                }
            }
        }
        if (isFound == false)
            break;
        if (runTops.empty() == true || (isUpper == true && wasUpper == false))
        {
            runTops.push_back(0);
            runFirstSteps.push_back(step);
        }
        runTops.back() = std::max(runTops.back(), stepTop);
        wasUpper = isUpper;
        if (int32(step) == jobStep)
            jobRun = int32(runTops.size()) - 1;
    }
    if (jobRun < 0 || runTops.empty() == true)
        return;
    size_t const runCount = job->IsBaby == true ? 1 : runTops.size();
    if (size_t(jobRun) >= runCount)
        return; // A Baby job on a transcendent step: not on its line (CanChangeJobOnClassLine never moves a Baby there)

    uint32 total = 0;
    uint32 gained = 0;
    for (size_t run = 0; run < runCount; run++)
    {
        uint32 const levelUps = runTops[run] > 1 ? runTops[run] - 1 : 0;
        total += levelUps;
        if (run < size_t(jobRun))
            gained += levelUps;
    }
    uint32 level = jobRun == 0 ? std::max<uint32>(row.peakLevel, row.level) : uint32(row.level);
    // The Valkyrie changes the job to High Novice and then resets the level (resetlvl 1): at the run's first step a level still at the last run's top
    // is that run's, not yet reset, so it counts nothing yet (a High Novice raised to that top is undercounted, never over)
    if (jobRun > 0 && uint32(jobStep) == runFirstSteps[jobRun] && level >= runTops[jobRun - 1])
        level = 1;
    if (level > 1)
        gained += std::min(level, runTops[jobRun]) - 1;
    den = uint16(std::min<uint32>(total, 0xFFFF));
    num = uint16(std::min<uint32>(gained, den));
}

namespace
{
    // MW-DEV 68b: the module's book mark (MarkClassBook); the player's own thread
    struct ROWOWClassBookState : public DataMap::Base
    {
        bool IsDirty = false;
        bool IsLoadSent = false;    // The book sent once the inputs were first all in memory (the "first load" event: the links may load lazily,
                                    // off the player's thread, so no mark is made there; this update sends it)
    };
    char const* const ClassBookKey = "ROWOWClassBookState";

    // The class book's inputs in memory: the identity's rows, the links and the summaries (as FillROProgressionSummary's guard)
    bool AreClassBookInputsLoaded(Player const* player, ROWOWIdentity const*& identity, ROWOWClassLinks const*& links,
        ROWOWIdentitySummaries const*& summaries)
    {
        identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        links = player->CustomData.Get<ROWOWClassLinks>(ClassLinksKey);
        summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
        return identity != nullptr && identity->IsLoaded == true && identity->AreRowsLoaded == true && links != nullptr && links->IsLoaded == true &&
            summaries != nullptr && summaries->IsLoaded == true;
    }
}

void ROWOWMod::FillClassBook(Player* player, MWClassBook& book) const
{
    // MW-DEV 68b (PLAN-68b Rev 1c): stages of the held Midgard classes, then the waiting identities.  Nothing filled (stage 0, no waiting: the shape
    // of a book with no module) when the module is off, the login refused, or an input not in memory yet; MarkClassBook's send follows the load
    if (IsEnabled == false || player == nullptr)
        return;
    ROWOWLoginRefusal const* refusal = player->CustomData.Get<ROWOWLoginRefusal>("ROWOWLoginRefusal");
    if (refusal == nullptr || refusal->IsChecked == false || refusal->IsRefused == true)
        return;
    ROWOWIdentity const* identity = nullptr;
    ROWOWClassLinks const* links = nullptr;
    ROWOWIdentitySummaries const* summaries = nullptr;
    if (AreClassBookInputsLoaded(player, identity, links, summaries) == false)
        return;

    // The job of a linked identity: the identity in use, else the lent one, else its summary (as GetROClassMetaProgress)
    auto getLinkedJob = [identity, summaries](ObjectGuid::LowType identityID, uint16& jobID) -> bool
    {
        if (identityID == 0)
            return false;
        if (identity->IdentityID == identityID && identity->Exists == true)
        {
            jobID = identity->JobID;
            return true;
        }
        if (identity->Lent != nullptr && identity->Lent->IdentityID == identityID && identity->Lent->Exists == true)
        {
            jobID = identity->Lent->JobID;
            return true;
        }
        auto summaryIter = summaries->ByID.find(identityID);
        if (summaryIter == summaries->ByID.end() || summaryIter->second.Facts.IsMade == false)
            return false;
        jobID = summaryIter->second.Facts.JobID;
        return true;
    };

    for (MWClassBook::Held& held : book.held)
    {
        if (held.world != MW_WORLD_MIDGARD)
            continue;
        auto linkIter = links->LinksByClassID.find(held.classId);
        uint16 jobID = 0;
        if (linkIter == links->LinksByClassID.end() || getLinkedJob(linkIter->second.IdentityID, jobID) == false || GetJob(jobID) == nullptr)
            continue;
        // A Baby is staged by its adult job (PLAN-68b Q3, as adoption's eligibility)
        int32 const step = GetJobStepOnClassLine(sMWClassMgr->GetClassStages(MWClassId(MW_WORLD_MIDGARD, held.classId)), GetNonBabyJobID(jobID));
        if (step < 0 || step >= 0xFF)
            continue;
        held.stage = uint8(step + 1);
    }

    // Waiting: every made identity but the one in use, linked to no class (PickAdoptedClassIdentity's candidates), in ID order.  The name is the job's
    // display name (Rev 1d, Lane UI: a Baby's too, "Baby Knight"; the client shows a non-empty name alone and names an empty one from jobId); jobId the
    // real job, Baby included.  GetJobDisplayName reads the frozen registry and job table (any thread)
    for (auto const& summaryPair : summaries->ByID)
    {
        if (book.waiting.size() >= MW_CLASS_BOOK_WAITING_MAX)
            break;
        ObjectGuid::LowType const identityID = summaryPair.first;
        ROWOWIdentitySummary const& summary = summaryPair.second;
        if (identityID == 0 || identityID == identity->IdentityID || summary.Facts.IsMade == false)
            continue;
        bool isLinked = false;
        for (auto const& linkPair : links->LinksByClassID)
            if (linkPair.second.IdentityID == identityID)
            {
                isLinked = true;
                break;
            }
        if (isLinked == true)
            continue;
        MWClassBook::Waiting waiting;
        waiting.name = GetJobDisplayName(summary.Facts.JobID);
        waiting.jobId = summary.Facts.JobID;
        waiting.baseLevel = uint8(std::min<uint32>(summary.Facts.BaseLevel, 255));
        waiting.jobLevel = uint8(std::min<uint32>(summary.Facts.JobLevel, 255));
        book.waiting.push_back(waiting);
    }
    LOG_DEBUG("module.ROWOW", "ROWOWMod::FillClassBook: player {} ({}): {} waiting", player->GetName(), player->GetGUID().GetCounter(),
        uint32(book.waiting.size()));
}

void ROWOWMod::MarkClassBook(Player* player) const
{
    if (player == nullptr || IsEnabled == false)
        return;
    player->CustomData.GetDefault<ROWOWClassBookState>(ClassBookKey)->IsDirty = true;
}

void ROWOWMod::UpdateClassBook(Player* player) const
{
    // The player's update (its map thread): one book for every mark since the last, and one when the inputs are first all in memory (the first
    // load); a mark made while an input is missing waits for it.  The core's own sends (login, a switch's end, the pair handlers) are untouched
    if (IsEnabled == false || player == nullptr || player->IsInWorld() == false)
        return;
    // Lane Core nit: a character with no Ragnarok identity in memory has nothing to send and gets no state (no lookup but this one per tick)
    if (player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") == nullptr)
        return;
    ROWOWClassBookState* state = player->CustomData.GetDefault<ROWOWClassBookState>(ClassBookKey);
    if (state->IsDirty == false && state->IsLoadSent == true)
        return;
    ROWOWIdentity const* identity = nullptr;
    ROWOWClassLinks const* links = nullptr;
    ROWOWIdentitySummaries const* summaries = nullptr;
    if (AreClassBookInputsLoaded(player, identity, links, summaries) == false)
        return;
    char const* const why = state->IsLoadSent == false ? "first load" : "marked";
    state->IsDirty = false;
    state->IsLoadSent = true;
    // INFO (PLAN-68b B3b): one line per resend, only at the marked events and the first load (never on exp), so the rig counts them
    LOG_INFO("module.ROWOW", "ROWOWMod::UpdateClassBook: player {} ({}): the class book sent again ({})", player->GetName(),
        player->GetGUID().GetCounter(), why);
    player->SendClassBook();
}


bool ROWOWMod::IsIdentityEligibleForClass(Player const* player, ROWOWClassLinks const& links, ObjectGuid::LowType identityID, ROWOWIdentityFacts const& facts,
    uint16 classID) const
{
    // MW-DEV chunk R1 (R1-PLAN C1): the one test of the placement, LinkClassIdentity, PickAdoptedClassIdentity, IsInUseIdentityOpenForClass (so the seat
    // gate, CanSeatROClassOnMap, and GetFirstClassFor) and GM .ro placement link and swap.  The identity is linked to no class; the class is one of its lines
    // (GetIdentityClassLines: the adult job, the memo), offered, and open to the roles and alignment when they are set (with them unset every class reads
    // closed: the matrix is not asked, as the switch engine does not, D41).  Whether the class has a link already is the caller's (the pass counts it as
    // taken).  Memory only, no log: the seat gate and GetFirstClassFor ask it from any thread that runs the player
    if (identityID == 0)
        return false;
    for (auto const& linkPair : links.LinksByClassID)
        if (linkPair.second.IdentityID == identityID)
            return false;
    int32 step = -1;
    uint16 memoClassID = 0;
    bool isMemoContradicted = false;
    std::vector<uint16> lines = GetIdentityClassLines(facts, step, memoClassID, isMemoContradicted);
    if (std::find(lines.begin(), lines.end(), classID) == lines.end())
        return false;
    MWClassId const cls(MW_WORLD_MIDGARD, classID);
    if (sMWClassMgr->IsClassOffered(cls) == false)
        return false;
    if (player != nullptr && player->HasClassMatrixAttributes() == true && player->GetClassClosedReasons(cls) != 0)
        return false;
    return true;
}

bool ROWOWMod::IsInUseIdentityOpenForClass(Player const* player, ROWOWIdentity const& identity, ROWOWClassLinks const& links, uint16 classID, bool* made,
    ROWOWIdentityFacts* factsOut) const
{
    // MW-DEV chunk 10.12's fix batch (review M1), re-made by R1: the identity in use as it is in memory (a made one's job, levels and memo; one not made
    // yet, a first-timer's save slot: a Novice with no memo, on any line), eligible for the class (IsIdentityEligibleForClass).  Not for the login's
    // repair, before its rows are loaded (LinkClassIdentity reads them there).  Memory only.  R1 batch 2 (N4): before its rows are loaded
    // (AreRowsLoaded false: Exists means nothing yet, T277) it is eligible for nothing
    ROWOWIdentityFacts facts;
    facts.JobID = ROWOW_JOB_NOVICE;
    if (identity.AreRowsLoaded == false)
    {
        if (made != nullptr)
            *made = false;
        if (factsOut != nullptr)
            *factsOut = facts;
        return false;
    }
    if (identity.Exists == true)
    {
        facts.IsMade = true;
        facts.JobID = identity.JobID;
        facts.BaseLevel = identity.BaseLevel;
        facts.BaseExp = identity.BaseExp;
        facts.JobLevel = identity.JobLevel;
        facts.AdvJobID = uint32(std::clamp<int64>(GetIdentityVariable(identity, "ADVJOB"), 0, int64(0xFFFFFFFF)));
    }
    if (made != nullptr)
        *made = facts.IsMade;
    if (factsOut != nullptr)
        *factsOut = facts;
    return IsIdentityEligibleForClass(player, links, identity.IdentityID, facts, classID);
}

bool ROWOWMod::CanSeatROClassOnMap(Player const* player, uint16 classID, uint8 slot, uint32 mapID, std::string& reason) const
{
    // MW-DEV chunk 10.12 (research 15b's read at ~356) and its fix batch (review M1): the identity in use changes only out of the Ragnarok world
    // (GetIdentityChangeBlockedText; the change remakes the identity object on the world thread, SwapIdentityInUse), and the form plays the identity in use.
    // So on a Ragnarok map a Ragnarok class becomes the Primary only when it is played by the identity in use: its link is that identity, or it has no
    // link and the identity in use is open to it (IsInUseIdentityOpenForClass: LinkClassIdentity then links it to that identity).  A class linked to
    // another identity (made or not: the form would play the identity in use under another's level) is refused.  A Secondary never selects an
    // identity (D404): MW-DEV chunk 31-B23 (B23-PLAN 10.1), a Secondary selects the lent part, which the session update loads.  reason: the player's text.  Memory only: links not read yet answer yes (as before).  MW-DEV chunk R1: "open" is the one
    // eligibility test (IsIdentityEligibleForClass: a Baby as its adult job, the Valkyrie's memo, the roles and alignment), so the gate and the linker agree
    if (IsEnabled == false || player == nullptr || slot != MW_CLASS_SLOT_PRIMARY || IsROMap(mapID) == false)
        return true;
    ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    ROWOWClassLinks const* links = player->CustomData.Get<ROWOWClassLinks>(ClassLinksKey);
    // (R1 batch 2, N4: the identity's rows loaded, AreRowsLoaded, not only IsLoaded, which GetIdentity sets first: T277)
    if (identity == nullptr || identity->AreRowsLoaded == false || links == nullptr || links->IsLoaded == false)
        return true;
    // MW-DEV chunk R3 (R3-PLAN C4, N1; T315 d): the rule below holds only in the form, where the identity in use cannot change.  Out of it (entering
    // Midgard from another world, or standing on a Ragnarok map without the form) any class is seated: a linked class's identity is put in use at the
    // arrival or the next session update (UseMidgardPrimaryIdentityAtArrival, UpdateClassIdentity), and a class with no link gets one when it is taken
    // (LinkClassIdentity: a waiting identity, else a new one).  With the empty identity in use outside Midgard the rule would refuse every class.  The
    // core still asks the matrix, "offered" and the place rule.  (IsInForm is read on the thread that runs the player, which sets it)
    if (identity->IsInForm == false)
        return true;
    std::string const className = GetROClassName(classID);
    if (auto linkIter = links->LinksByClassID.find(classID); linkIter != links->LinksByClassID.end())
    {
        if (linkIter->second.IdentityID == identity->IdentityID)
            return true;
        reason = Acore::StringFormat("Your {} is played by another of your Ragnarok characters, and the character in use can only be changed outside Midgard.", className);
        return false;
    }
    if (IsInUseIdentityOpenForClass(player, *identity, *links, classID))
        return true;
    reason = Acore::StringFormat("Your Ragnarok character in use cannot become a {}, and the character in use can only be changed outside Midgard.", className);
    return false;
}

std::vector<std::string> ROWOWMod::RunIdentityPlacement(Player* player, uint32 changedBy)
{
    // MW-DEV chunk R1 (research 15e sections 3.1 to 3.7 and 4; research 32 section 4; R1-PLAN C4 to C12 with R1-DESIGN-CHECK M1, M4, S1, S9): at every
    // login (OnPlayerLogin: the world thread, the identity loaded by the arrival, before the border's arrival repair, which runs at the player's first
    // update) and from GM .ro placement run (the world thread while the maps are idle; changedBy: the GM's account).  In the 10.3 fill's place.
    //
    // The set of identities (D526): each save slot's (the character's own, slot 1's, only when made, linked or with a row: a character that never had
    // a Ragnarok identity gets no row), each linked one, each with a placement row (one a GM unlinked, in no save slot).
    // The pass runs when one of them (else the placement rows' one read is all, and nothing is written or logged):
    //   - has no row (a save slot picked and never made gets outcome 7 once, then is left alone);
    //   - has a row with outcome 3, 4, 5, 6 (waiting) or 9 (a GM's unlink: waiting, R1-DESIGN-CHECK M4);
    //   - has a row with outcome 1, 2 or 8 and no link to that class any more (or a link and another outcome: written as 2);
    //   - has an outcome 7 row and its save slot is made now (memory).
    // A GM's run always runs.  Each identity:
    //   - linked: untouched (outcome 2, "linked before", unless its row already says 1, 2 or 8 for that class);
    //   - not made: outcome 7;
    //   - the identity in use while a Ragnarok class is active: skipped (it is that class's; the login's repair links it);
    //   - its job on no line: outcome 6;
    //   - else it waits for a class: its candidates are its lines (GetIdentityClassLines) that are offered, open (with roles and alignment set) and have no
    //     link.  Without roles and alignment only an identity whose job is on ONE offered line (counted after the memo, before the links) has that line as
    //     candidate (D528: linked, dormant if it closes later); one on more lines waits, outcome 4.
    // Then research 15e 3.5 exactly (R1-PLAN C4): deepest first (IsIdentityDeeper), an identity is placed when it and every one placed before it can
    // still each have a class (CanPlaceAll: a deeper one may move to its next choice, any depth); then each placed one, deepest first, gets the first
    // class in list order with which the rest still fit.  Placed: outcome 1, the link (source 4), the record (base level, base exp) and the row in one
    // transaction, waited for; memory after the commit; a failed commit leaves it waiting (an error line).  Not placed: outcome 5 when some line of it
    // is open (every one held), else 3.  A row, its chat line and its INFO line are written only when (outcome, class, reason) changed (C9)
    std::vector<std::string> gmLines;
    if (IsEnabled == false || player == nullptr || player->GetClassSet().loaded == false)
        return gmLines;
    bool const isGMRun = changedBy != 0;
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
    ROWOWIdentity* identity = GetIdentity(player);
    ROWOWClassLinks* links = GetClassLinks(player);
    // R1's fix batch (R1-REVIEW S4): a GM's run reads the rows after a flush (the last pass's rows are queued commits).  Not the login's: its one read
    // stays the only cost of a settled character, and nothing of this character is queued before its first pass but what a logout's save left
    if (isGMRun == true)
        FlushCharacterWrites(guid);
    std::map<ObjectGuid::LowType, ROWOWPlacementRow> rows = ReadPlacementRows(guid);
    // MW-DEV chunk R2: whether a member is made, from memory: the identity in use, else its summary (every made identity, in a save slot or not)
    ROWOWIdentitySummaries const* summaries = GetIdentitySummaries(player);
    auto isMadeInMemory = [identity, summaries](ObjectGuid::LowType identityID) -> bool
    {
        return identityID == identity->IdentityID ? identity->Exists : summaries->ByID.count(identityID) != 0;
    };

    struct Member
    {
        ObjectGuid::LowType IdentityID = 0;
        uint8 Slot = 0; // 1 to 3, 0 in none
        bool IsMadeInMemory = false; // Its summary (or the identity in use) says made (MW-DEV R2: before, only a save slot's line could)
        uint16 LinkClassID = 0;
        ROWOWIdentityFacts Facts;
        int32 Step = -1;
        std::vector<uint16> Lines;
        uint16 MemoClassID = 0;
        bool IsMemoContradicted = false;
        std::vector<uint16> Candidates;
        bool IsWaiting = false; // Takes part in the assignment
        bool IsSkipped = false;
        uint8 Outcome = 0;
        uint16 ClassID = 0;
        std::string Reason;
    };
    std::vector<Member> members;
    auto findMember = [&members](ObjectGuid::LowType identityID) -> Member*
    {
        for (Member& member : members)
            if (member.IdentityID == identityID)
                return &member;
        return nullptr;
    };
    // MW-DEV chunk R3 (R3-PLAN P24, C2): the old save slots from the record (read only), the same set and the same Slot numbers as the picker had, so
    // every stored reason stays byte-equal (no placement row is written again for it)
    for (uint8 slotIndex = 0; slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
    {
        ObjectGuid::LowType const recordedID = summaries->RecordedSlotIdentityIDs[slotIndex];
        if (recordedID == 0 || findMember(recordedID) != nullptr)
            continue;
        bool const isMade = isMadeInMemory(recordedID);
        if (slotIndex == 0 && isMade == false && GetIdentityClassID(player, recordedID) == 0 && rows.count(recordedID) == 0)
            continue; // The character's own identity, never made: no Ragnarok character (research 15e 6.2; R1-DESIGN-CHECK M1)
        Member member;
        member.IdentityID = recordedID;
        member.Slot = slotIndex + 1;
        member.IsMadeInMemory = isMade;
        members.push_back(member);
    }
    auto addOther = [&](ObjectGuid::LowType identityID)
    {
        if (identityID == 0 || findMember(identityID) != nullptr)
            return;
        Member member;
        member.IdentityID = identityID;
        member.IsMadeInMemory = isMadeInMemory(identityID); // MW-DEV R2: a made member in no save slot too (R2-DESIGN-CHECK S5)
        members.push_back(member);
    };
    for (auto const& linkPair : links->LinksByClassID)
        addOther(linkPair.second.IdentityID);
    for (auto const& rowPair : rows)
        addOther(rowPair.first);
    if (identity->Exists == true)
        addOther(identity->IdentityID);
    for (Member& member : members)
        member.LinkClassID = GetIdentityClassID(player, member.IdentityID);
    uint16 const activeClassID = GetActiveROClassID(player);

    bool isTriggered = isGMRun;
    for (Member const& member : members)
    {
        // R1's fix batch (R1-REVIEW N1): the identity in use, made and unlinked while a Ragnarok class is active, is skipped (below) and gets no row, so
        // it never triggers the pass by itself (it is the login's repair's)
        if (member.IdentityID == identity->IdentityID && identity->Exists == true && member.LinkClassID == 0 && activeClassID != 0)
            continue;
        auto rowIter = rows.find(member.IdentityID);
        if (rowIter == rows.end())
            isTriggered = true;
        else if (member.LinkClassID != 0)
        {
            uint8 const outcome = rowIter->second.Outcome;
            if ((outcome != ROWOW_PLACEMENT_OUTCOME_PLACED && outcome != ROWOW_PLACEMENT_OUTCOME_LINKED_BEFORE && outcome != ROWOW_PLACEMENT_OUTCOME_GM_LINKED) ||
                rowIter->second.ClassID != member.LinkClassID)
                isTriggered = true;
        }
        else if (rowIter->second.Outcome != ROWOW_PLACEMENT_OUTCOME_NOT_MADE || member.IsMadeInMemory == true)
            isTriggered = true;
    }
    if (isTriggered == false)
        return gmLines;

    // The identities' rows (the identity in use from memory: the form's own values), after a flush (a GM's run flushed above)
    if (isGMRun == false)
        FlushCharacterWrites(guid);
    std::vector<ObjectGuid::LowType> storedIDs;
    for (Member const& member : members)
        if (member.IdentityID != identity->IdentityID || identity->Exists == false)
            storedIDs.push_back(member.IdentityID);
    std::map<ObjectGuid::LowType, ROWOWIdentityFacts> factsByID = ReadIdentityFacts(storedIDs);
    bool const hasAttributes = player->HasClassMatrixAttributes();
    for (Member& member : members)
    {
        member.Facts.JobID = ROWOW_JOB_NOVICE;
        if (member.IdentityID == identity->IdentityID && identity->Exists == true)
            IsInUseIdentityOpenForClass(player, *identity, *links, 0, nullptr, &member.Facts);
        else if (auto factsIter = factsByID.find(member.IdentityID); factsIter != factsByID.end())
            member.Facts = factsIter->second;
        member.Lines = GetIdentityClassLines(member.Facts, member.Step, member.MemoClassID, member.IsMemoContradicted);
        if (member.LinkClassID != 0)
        {
            auto rowIter = rows.find(member.IdentityID);
            if (rowIter != rows.end() && rowIter->second.ClassID == member.LinkClassID && (rowIter->second.Outcome == ROWOW_PLACEMENT_OUTCOME_PLACED ||
                rowIter->second.Outcome == ROWOW_PLACEMENT_OUTCOME_LINKED_BEFORE || rowIter->second.Outcome == ROWOW_PLACEMENT_OUTCOME_GM_LINKED))
            {
                member.Outcome = rowIter->second.Outcome;
                member.Reason = rowIter->second.Reason;
            }
            else
            {
                uint8 const source = links->LinksByClassID[member.LinkClassID].Source;
                member.Outcome = ROWOW_PLACEMENT_OUTCOME_LINKED_BEFORE;
                member.Reason = Acore::StringFormat("linked before ({})", source == ROWOW_CLASS_LINK_SOURCE_FILL ? "the 10.3 fill" : (source == ROWOW_CLASS_LINK_SOURCE_NEW ?
                    "a class taken new" : (source == ROWOW_CLASS_LINK_SOURCE_PLACEMENT ? "placement" : "a class taken")));
            }
            member.ClassID = member.LinkClassID;
            continue;
        }
        if (member.Facts.IsMade == false)
        {
            member.Outcome = ROWOW_PLACEMENT_OUTCOME_NOT_MADE;
            // R1's fix batch (R1-REVIEW N5): one in no save slot is a class's new identity a GM unlinked before it was ever played
            member.Reason = member.Slot != 0 ? "its save slot was picked but it was never made" : "it was never made, and it is in no save slot";
            continue;
        }
        if (member.IdentityID == identity->IdentityID && activeClassID != 0)
        {
            member.IsSkipped = true; // (R1-PLAN C12) Its class's: the login's repair links it (SelectActiveClassIdentityAtLoad)
            continue;
        }
        if (member.Lines.empty() == true)
        {
            member.Outcome = ROWOW_PLACEMENT_OUTCOME_NO_LINE;
            member.Reason = Acore::StringFormat("its job ({}) is on no class line", GetROJobNameText(member.Facts.JobID));
            continue;
        }
        std::vector<uint16> offeredLines;
        for (uint16 classID : member.Lines)
            if (sMWClassMgr->IsClassOffered(MWClassId(MW_WORLD_MIDGARD, classID)) == true)
                offeredLines.push_back(classID);
        if (hasAttributes == false && offeredLines.size() > 1)
        {
            member.Outcome = ROWOW_PLACEMENT_OUTCOME_NO_ATTRIBUTES;
            member.Reason = Acore::StringFormat("it is on {} class lines: choose your roles and alignment first", offeredLines.size());
            continue;
        }
        member.IsWaiting = true;
        // R1's fix batch (R1-REVIEW S1): a class in one of the character's slots with no link is never the pass's: the login's repair links it to the
        // identity the form plays (SelectActiveClassIdentityAtLoad), and a waiting identity's level would become the character's
        for (uint16 classID : offeredLines)
            if (links->LinksByClassID.count(classID) == 0 && IsROClassInSlot(player, classID) == false &&
                (hasAttributes == false || player->GetClassClosedReasons(MWClassId(MW_WORLD_MIDGARD, classID)) == 0))
                member.Candidates.push_back(classID);
    }

    // The assignment (research 15e 3.5; R1-PLAN C4)
    std::vector<size_t> order;
    for (size_t index = 0; index < members.size(); index++)
        if (members[index].IsWaiting == true)
            order.push_back(index);
    std::sort(order.begin(), order.end(), [&members](size_t a, size_t b)
    {
        return IsIdentityDeeper(members[a].IdentityID, members[a].Facts, members[a].Step, members[b].IdentityID, members[b].Facts, members[b].Step);
    });
    std::vector<std::vector<uint16>> candidates(members.size());
    for (size_t index : order)
        candidates[index] = members[index].Candidates;
    std::vector<size_t> placed;
    for (size_t index : order)
    {
        if (candidates[index].empty() == true)
            continue;
        placed.push_back(index);
        if (CanPlaceAll(candidates, placed, {}) == false)
            placed.pop_back();
    }
    std::map<size_t, uint16> classByMember;
    for (size_t index : placed)
    {
        for (uint16 classID : candidates[index])
        {
            bool isUsed = false;
            for (auto const& fixedPair : classByMember)
                if (fixedPair.second == classID)
                    isUsed = true;
            if (isUsed == true)
                continue;
            classByMember[index] = classID;
            if (CanPlaceAll(candidates, placed, classByMember) == true)
                break;
            classByMember.erase(index);
        }
    }

    // Outcomes and reasons of the waiting ones (research 15e 3.6, 3.7; R1-DESIGN-CHECK S9: 5 when a line is open and held, else 3).  The words do not
    // name which character holds a line, so a reason stays the same from one login to the next while nothing changed
    for (size_t index : order)
    {
        Member& member = members[index];
        if (auto placedIter = classByMember.find(index); placedIter != classByMember.end())
        {
            member.Outcome = ROWOW_PLACEMENT_OUTCOME_PLACED;
            member.ClassID = placedIter->second;
            member.Reason = hasAttributes == true ? "the deepest first, on the first open line in list order" : "its one line; no roles or alignment yet";
            continue;
        }
        bool hasOpenLine = false;
        std::string lineTexts;
        for (uint16 classID : member.Lines)
        {
            MWClassId const cls(MW_WORLD_MIDGARD, classID);
            std::string lineText;
            uint32 const closedReasons = hasAttributes == true ? player->GetClassClosedReasons(cls) : 0;
            if (sMWClassMgr->IsClassOffered(cls) == false)
                lineText = GetROClassName(classID) + " is not offered";
            else if (closedReasons != 0)
            {
                std::string closedBy;
                if ((closedReasons & MW_CLASS_CLOSED_ALIGNMENT) != 0)
                    closedBy = "your alignment";
                if ((closedReasons & MW_CLASS_CLOSED_ROLE) != 0)
                    closedBy += closedBy.empty() == true ? "your roles" : " and roles";
                if (closedBy.empty() == true)
                    closedBy = (closedReasons & MW_CLASS_CLOSED_GENDER) != 0 ? "your gender" : "the class matrix";
                lineText = GetROClassName(classID) + " is closed by " + closedBy;
            }
            else if (links->LinksByClassID.count(classID) == 0 && IsROClassInSlot(player, classID) == true)
            {
                hasOpenLine = true; // (R1's fix batch, R1-REVIEW S1: held by the class slot, not by another identity)
                lineText = GetROClassName(classID) + " is in one of your class slots with no Ragnarok character linked yet";
            }
            else
            {
                hasOpenLine = true;
                lineText = GetROClassName(classID) + " is taken by another of your characters";
            }
            lineTexts += (lineTexts.empty() == true ? "" : "; ") + lineText;
        }
        member.Outcome = hasOpenLine == true ? ROWOW_PLACEMENT_OUTCOME_LINES_HELD : ROWOW_PLACEMENT_OUTCOME_NO_OPEN_LINE;
        if (member.MemoClassID != 0)
            member.Reason = "the Valkyrie's memo is " + GetROClassName(member.MemoClassID) + ": " + lineTexts;
        else if (member.IsMemoContradicted == true)
            member.Reason = Acore::StringFormat("the Valkyrie's memo ({}) fits none of its lines: {}", member.Facts.AdvJobID, lineTexts);
        else
            member.Reason = lineTexts;
    }

    // The writes: the placed ones first (deepest first), then the rest in set order
    std::vector<size_t> writeOrder;
    for (size_t index : order)
        if (classByMember.count(index) != 0)
            writeOrder.push_back(index);
    for (size_t index = 0; index < members.size(); index++)
        if (classByMember.count(index) == 0)
            writeOrder.push_back(index);
    std::map<size_t, size_t> depthRankByMember;
    for (size_t rank = 0; rank < order.size(); rank++)
        depthRankByMember[order[rank]] = rank + 1;
    for (size_t index : writeOrder)
    {
        Member& member = members[index];
        ROWOWJob const* job = GetJob(member.Facts.JobID);
        std::string const slotText = member.Slot != 0 ? Acore::StringFormat("save {}", uint32(member.Slot)) : std::string("in no save");
        if (member.IsSkipped == true)
        {
            LOG_INFO("module.ROWOW", "{} ({}): placement skips identity {} ({}): it is in use while Ragnarok class {} {} is active (the login's repair links it)", player->GetName(),
                guid, member.IdentityID, slotText, activeClassID, GetROClassName(activeClassID));
            if (isGMRun == true)
                gmLines.push_back(Acore::StringFormat("identity {} ({}): skipped, in use while class {} is active", member.IdentityID, slotText, GetROClassName(activeClassID)));
            continue;
        }
        member.Reason = member.Reason.substr(0, 255);
        std::string candidateText;
        for (uint16 classID : member.Candidates)
            candidateText += Acore::StringFormat("{}{}", candidateText.empty() == true ? "" : ",", classID);
        std::string const describeText = Acore::StringFormat("identity {} ({}, job {} {}, base {} job {}, step {}, {}, memo {}{})", member.IdentityID, slotText,
            member.Facts.JobID, job != nullptr ? GetJobDisplayName(member.Facts.JobID) : std::string("?"), member.Facts.BaseLevel, member.Facts.JobLevel, member.Step, job != nullptr && job->IsBaby == true ?
            "Baby" : "adult", member.Facts.AdvJobID, member.IsMemoContradicted == true ? " fitting none of its lines: any line, D530" : "");
        std::string const outcomeText = Acore::StringFormat("outcome {} ({}), class {}: {}", uint32(member.Outcome), GetPlacementOutcomeName(member.Outcome),
            member.ClassID != 0 ? Acore::StringFormat("{} {}", member.ClassID, GetROClassName(member.ClassID)) : std::string("none"), member.Reason);
        if (isGMRun == true)
            gmLines.push_back(describeText + ": " + outcomeText);
        auto rowIter = rows.find(member.IdentityID);
        if (rowIter != rows.end() && rowIter->second.Outcome == member.Outcome && rowIter->second.ClassID == member.ClassID && rowIter->second.Reason == member.Reason)
            continue; // Nothing changed: nothing is written, told or logged (C9)
        ROWOWPlacementRow row;
        row.IdentityID = member.IdentityID;
        row.Outcome = member.Outcome;
        row.ClassID = member.ClassID;
        row.JobID = member.Facts.JobID;
        row.BaseLevel = member.Facts.IsMade == true ? member.Facts.BaseLevel : 0;
        row.JobLevel = member.Facts.IsMade == true ? member.Facts.JobLevel : 0;
        row.Step = member.Step;
        row.AdvJobID = member.Facts.AdvJobID;
        row.Reason = member.Reason;
        row.UpdatedAt = uint32(GameTime::GetGameTime().count());
        row.ChangedBy = changedBy;
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        if (member.Outcome == ROWOW_PLACEMENT_OUTCOME_PLACED)
        {
            MWClassId const cls(MW_WORLD_MIDGARD, member.ClassID);
            uint8 const placedLevel = uint8(std::clamp<uint32>(member.Facts.BaseLevel, 1, 255));
            uint8 level = placedLevel;
            uint32 xp = member.Facts.BaseExp;
            bool const isRecordKept = KeepHigherClassRecord(player, member.ClassID, level, xp); // MW-DEV4 F1: a level is never lowered
            trans->Append("INSERT INTO `mod_rowow_class_identity` (`guid`, `class_id`, `identity`, `linked_at`, `source`) VALUES ({}, {}, {}, {}, {})", guid, member.ClassID,
                member.IdentityID, row.UpdatedAt, uint32(ROWOW_CLASS_LINK_SOURCE_PLACEMENT));
            // R1's fix batch (R1-REVIEW S3): a record the core refuses (it logged why) is no link: the transaction is dropped, no row, no line
            if (player->SetClassProgress(cls, level, xp, trans) == false)
            {
                LOG_ERROR("module.ROWOW", "{} ({}): placement: the core refused Ragnarok class {} {}'s record for {}, so its link was not committed and it stays waiting (the next "
                    "login tries again)", player->GetName(), guid, member.ClassID, GetROClassName(member.ClassID), describeText);
                if (isGMRun == true)
                    gmLines.push_back(Acore::StringFormat("identity {}: NOT linked: the core refused the class record (a class switch pending?); it stays waiting", member.IdentityID));
                continue;
            }
            AppendPlacementRow(trans, guid, row);
            if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
            {
                LOG_ERROR("module.ROWOW", "{} ({}): placement: the link of {} to Ragnarok class {} {} did not commit, so it stays waiting (the next login tries again)",
                    player->GetName(), guid, describeText, member.ClassID, GetROClassName(member.ClassID));
                player->UndoClassProgress(cls); // MW-DEV chunk 10.10b
                if (isGMRun == true)
                    gmLines.push_back(Acore::StringFormat("identity {}: NOT linked: the commit failed (see the server log); it stays waiting", member.IdentityID));
                continue;
            }
            ROWOWClassLink& link = links->LinksByClassID[member.ClassID];
            link.IdentityID = member.IdentityID;
            link.LinkedAt = row.UpdatedAt;
            link.Source = ROWOW_CLASS_LINK_SOURCE_PLACEMENT;
            MarkROProgression(player); // MW-DEV chunk 35-R1b fix batch (REVIEW N-1, M8): the placement's link, a row's source (its own, not only the core's SetClassProgress mark)
            MarkClassBook(player); // MW-DEV 68b (PLAN-68b S1): the placement's link
            if (member.IdentityID == identity->IdentityID)
                identity->ClassID = member.ClassID;
            if (isRecordKept == true)
            {
                LogKeptClassRecord(player, member.ClassID, member.IdentityID, placedLevel, level, "at the placement fill");
                if (isGMRun == true)
                    gmLines.push_back(Acore::StringFormat("identity {}:{}", member.IdentityID, GetKeptClassRecordReplyText(placedLevel, level)));
            }
        }
        else
        {
            AppendPlacementRow(trans, guid, row);
            CharacterDatabase.CommitTransaction(trans);
        }
        LOG_INFO("module.ROWOW", "{} ({}): placement{}: {}: {}; depth rank {} of {}; candidates {}", player->GetName(), guid, isGMRun == true ?
            Acore::StringFormat(" (GM account {})", changedBy) : std::string(), describeText, outcomeText, depthRankByMember.count(index) != 0 ? depthRankByMember[index] : 0,
            order.size(), candidateText.empty() == true ? std::string("none") : candidateText);
        // research 15e 4.5: one quiet line per identity whose outcome changed (a link made before, a save slot never made: none)
        if (player->GetSession() != nullptr)
        {
            std::string const jobName = GetROJobNameText(member.Facts.JobID);
            if (member.Outcome == ROWOW_PLACEMENT_OUTCOME_PLACED)
                ChatHandler(player->GetSession()).SendSysMessage(Acore::StringFormat("Your Ragnarok Online {} (base {}) is now your {}.", jobName, member.Facts.BaseLevel,
                    GetROClassName(member.ClassID)));
            else if (member.Outcome == ROWOW_PLACEMENT_OUTCOME_NO_OPEN_LINE || member.Outcome == ROWOW_PLACEMENT_OUTCOME_NO_ATTRIBUTES ||
                member.Outcome == ROWOW_PLACEMENT_OUTCOME_LINES_HELD || member.Outcome == ROWOW_PLACEMENT_OUTCOME_NO_LINE)
                ChatHandler(player->GetSession()).SendSysMessage(Acore::StringFormat("Your Ragnarok Online {} waits: {}.", jobName, member.Reason));
        }
    }
    return gmLines;
}

ROWOWClassReportResult ROWOWMod::ReportClassProgress(Player* player, ROWOWIdentity const& identity, bool isLevelDropAllowed)
{
    // The linked identity's base level and base exp to its class record.  Only the identity's own values in memory, never the unit's level or experience
    // (in or out of the form: TODO T193's lesson), and only for the identity this character has loaded.  A switch pending (the core refuses a report
    // then): sent again at the next update.
    // MW-DEV chunk 31-B23 fix batch (B23-REVIEW-SERVER S2; Lane Core's conditions for the seated Secondary in the form): (1) never SetClassProgress
    // while a class switch is pending (the core refuses it with an ERROR): tested first, and the report waits for UpdateClassIdentity's pending
    // block, which reports the body and its attached lent part (the lent part's record, the Secondary's, no longer lags); (2) mod-rowow has no
    // OnClassLevelChanged override, so nothing re-enters here; (3) the direct callers are the player's own update (the map thread: PCGainExp,
    // GainLentExp, the commands); the deferred report runs from the session update (the world thread with the maps idle), as the body's always has.
    // That one is NOT the map thread; Lane Core confirmed it (B23-BUILD.md: re-checked pending, in the world, the held-class branch); (4) the level sent is the identity's own BaseLevel, never
    // GetClassEffectiveLevel (clamped to the Primary's play level); (5) nothing here calls GiveLevel.  Every other refusal of SetClassProgress is
    // ruled out before the call (the class set loaded, Midgard owns its progress, level >= 1, key = class id).  The pending path reads the links in
    // memory only (no DB read on the map thread: E6's kill credit reaches here through GainLentExp).  The rest is ReportClassFacts (below)
    if (identity.Exists == false || identity.IsLoaded == false)
        return ROWOW_CLASS_REPORT_SKIPPED;
    return ReportClassFacts(player, identity.IdentityID, identity.ClassID, identity.BaseLevel, identity.BaseExp, isLevelDropAllowed);
}

ROWOWClassReportResult ROWOWMod::ReportClassFacts(Player* player, ObjectGuid::LowType identityID, uint16 classID, uint32 baseLevel, uint32 baseExp,
    bool isLevelDropAllowed)
{
    // ReportClassProgress's conditions (above), for an identity's facts in memory or kept (ReportShedLentParts).  MW-DEV chunk 31-B23-F fix batch
    // (B23F-REVIEW MUST-1, S-1, N-2): the one rule for an identity that is NOT the body in use (a lent part, attached or detached; a part's kept
    // facts), at every site: (a) its class must still link to it, else its facts are another identity's (a reset, a relink): never reported
    // (UNLINKED); (b) its class must not be the seated Primary: SetClassProgress's Primary branch moves the character's own level at once, and Lane
    // Core approved only the seated-Secondary and held-class branches for such a report.  That happens when a switch seats the lent Secondary as the
    // Primary while the old body is still in use until the swap: nothing is reported (WAITS_PRIMARY), the swap's shed keeps the part's facts, and
    // once its load makes the identity the body it is reported as the body.  So the Primary branch is reached only for the body in use
    if (IsEnabled == false || classID == 0 || player->GetClassSet().loaded == false)
        return ROWOW_CLASS_REPORT_SKIPPED;
    if (player->IsClassSwitchPending() == true)
    {
        if (ROWOWClassLinks* links = GetClassLinksInMemory(player))
        {
            links->IsReportPending = true;
            if (isLevelDropAllowed == true) // MW-DEV4 F1 follow-up: the opt-out goes with the deferred report (ORed: any merged report that may lower)
                links->ReportLevelDropIdentityIDs.insert(identityID);
        }
        else
            LOG_WARN("module.ROWOW", "{} ({}): identity {}'s class progress waits for a class switch, but its links are not loaded: its record follows at its next load",
                player->GetName(), player->GetGUID().GetCounter(), identityID);
        return ROWOW_CLASS_REPORT_DEFERRED;
    }
    ROWOWIdentity const* body = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (body == nullptr || body->IdentityID != identityID)
    {
        if (identityID == 0 || GetClassLinkInMemory(player, classID) != identityID)
            return ROWOW_CLASS_REPORT_UNLINKED;
        MWActiveClass const& primary = player->GetPrimaryClass();
        if (primary.IsSet() == true && primary.cls == MWClassId(MW_WORLD_MIDGARD, classID))
            return ROWOW_CLASS_REPORT_WAITS_PRIMARY; // (MW-DEV chunk R7a2: its DEBUG line is ReportShedLentParts', once per waiting entry)
    }
    uint8 const level = uint8(std::clamp<uint32>(baseLevel, 1, 255));
    MWClassRecordRow const* row = player->GetClassRecord(MW_WORLD_MIDGARD, classID);
    if (row != nullptr && row->level == level && row->xp == baseExp)
        return ROWOW_CLASS_REPORT_AGREES;
    // MW-DEV4 F1: a level is never lowered.  A record above the identity's level (kept by LinkClassIdentity) stays, level and xp, until the identity
    // reaches it; no line and no pending flag (this runs at every exp gain).  Only the identity's own level going down lowers it (isLevelDropAllowed:
    // a reset made again, a rebirth or level reset, a job's base level cap, a GM's .ro level or .mwclass level)
    if (row != nullptr && row->level > level && isLevelDropAllowed == false)
        return ROWOW_CLASS_REPORT_AGREES;
    player->SetClassProgress(MWClassId(MW_WORLD_MIDGARD, classID), level, baseExp);
    return ROWOW_CLASS_REPORT_SENT;
}

void ROWOWMod::CheckClassProgressAtLoad(Player* player, ROWOWIdentity& identity)
{
    // The drift guard (research 15 sections 3.1 and 3.6): a linked identity just loaded and its record must agree; when they do not (a fill half done, a
    // row edited by hand, a build without stage 10 in between), the identity wins and the record is corrected, with an error line
    if (identity.ClassID == 0)
        return;
    if (identity.Exists == false)
    {
        LOG_INFO("module.ROWOW", "{} ({}): identity {} of Ragnarok class {} {} is not made yet (the Ragnarok page or the first arrival makes it); its record is left as it is",
            player->GetName(), player->GetGUID().GetCounter(), identity.IdentityID, identity.ClassID, GetROClassName(identity.ClassID));
        return;
    }
    MWClassRecordRow const* row = player->GetClassRecord(MW_WORLD_MIDGARD, identity.ClassID);
    uint8 level = uint8(std::clamp<uint32>(identity.BaseLevel, 1, 255));
    if (row != nullptr && row->level == level && row->xp == identity.BaseExp)
        return;
    // MW-DEV4 F1: a record above its identity's level is the one LinkClassIdentity kept (a level is never lowered): no drift, no ERROR, no report
    if (row != nullptr && row->level > level)
    {
        LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {}'s record (level {}) is above its identity {} (base level {}): the record is kept until the identity reaches it "
            "(a level is never lowered)", player->GetName(), player->GetGUID().GetCounter(), identity.ClassID, GetROClassName(identity.ClassID), uint32(row->level),
            identity.IdentityID, identity.BaseLevel);
        return;
    }
    LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}'s record ({}) differs from its identity {} (base level {} exp {}): the identity wins, the record is corrected",
        player->GetName(), player->GetGUID().GetCounter(), identity.ClassID, GetROClassName(identity.ClassID), row != nullptr ? Acore::StringFormat("level {} xp {}",
        uint32(row->level), row->xp) : std::string("none"), identity.IdentityID, identity.BaseLevel, identity.BaseExp);
    ReportClassProgress(player, identity);
}

void ROWOWMod::CheckLentClassProgressAtLoad(Player* player, ROWOWIdentity const& lent)
{
    // MW-DEV chunk 31-B23-F (TODO T547; B23-PROOF F-4, F-6): the body's drift guard for a lent part (LoadLentIdentity sets IsLentCheckPending).  The
    // identity wins and its record follows, through ReportClassProgress (a class switch pending defers it to the pending block).  An INFO line, not
    // the body's ERROR: before B23 a lent Secondary's record was never reported, so on an existing character it legitimately lags its identity until
    // the first lent report (seen on the rig: HW's record at level 1 beside its lent base level 70), and an ERROR would trip errgate at every such
    // character's first lent login.  A real drift (a row edited by hand) is still corrected here, and still logged as ERROR at that identity's next
    // body load if it came back by then.  Fix batch (B23F-REVIEW MUST-1): ReportClassProgress's rule for an identity not in use applies (a part
    // whose class is now the seated Primary waits for its swap, which keeps its facts), and the line is written only when the record was sent
    if (lent.ClassID == 0 || lent.Exists == false || lent.IsLoaded == false || player->GetClassSet().loaded == false)
        return;
    MWClassRecordRow const* row = player->GetClassRecord(MW_WORLD_MIDGARD, lent.ClassID);
    std::string const recordText = row != nullptr ? Acore::StringFormat("level {} xp {}", uint32(row->level), row->xp) : std::string("none");
    if (ReportClassProgress(player, lent) != ROWOW_CLASS_REPORT_SENT)
        return;
    LOG_INFO("module.ROWOW", "{} ({}): lent Ragnarok class {} {}'s record ({}) lagged its lent identity {} (base level {} exp {}): the record follows the identity",
        player->GetName(), player->GetGUID().GetCounter(), lent.ClassID, GetROClassName(lent.ClassID), recordText, lent.IdentityID, lent.BaseLevel, lent.BaseExp);
}

void ROWOWMod::ReportShedLentParts(Player* player, ROWOWIdentity const& identity, ROWOWClassLinks& links)
{
    // MW-DEV chunk 31-B23-F (TODO T547; B23-PROOF F-6): the facts ShedLentPart kept for a part that stopped lending (a drop, the swap), so a report
    // deferred by a class switch that also ended the lend is not lost.  Lane Core's conditions (B23-BUILD.md 9, "Lane Core on the deferred report"):
    // the caller (UpdateClassIdentity) runs only in the world, settled, with no switch pending, on the world thread with the maps idle; the switch is
    // tested again here, and the entries wait while it is pending; a class no longer seated takes SetClassProgress's held-class branch (record and
    // peak, no callback); mod-rowow has no OnClassLevelChanged override; the level is the identity's own base level; no GiveLevel.  Each entry is
    // tried once and erased, whatever SetClassProgress answers (a refusal logs the core's ERROR once, never every update).  Fix batch (B23F-REVIEW
    // MUST-1, S-1): ReportClassFacts' rule decides for an identity not in use: an entry whose class no longer links to it is erased (UNLINKED,
    // tested before the Primary), and only one whose class is the seated Primary keeps waiting (WAITS_PRIMARY) for the swap that makes it the body
    if (links.LentReportsByClassID.empty() == true || player->IsClassSwitchPending() == true)
        return;
    std::map<uint16, ROWOWLentReport> reports;
    reports.swap(links.LentReportsByClassID);
    for (auto const& reportPair : reports)
    {
        uint16 const classID = reportPair.first;
        ROWOWLentReport const& report = reportPair.second;
        // The identity loaded again (the body now, after a swap that seated the former Secondary as the Primary; or lent again): its memory is the
        // newest, so it is the one reported.  Before the body's drift guard (the caller), so a lag the deferred report left is no ERROR there
        if (identity.IdentityID == report.IdentityID)
        {
            ReportClassProgress(player, identity, report.IsLevelDropAllowed); // MW-DEV4 F1 follow-up: a deferred drop's opt-out, kept by the shed
            continue;
        }
        // Lent again (attached or detached): its memory is the newest.  Should the rule hold it (its class now the seated Primary), the swap that
        // sheds it keeps its facts again
        if (identity.Lent != nullptr && identity.Lent->IdentityID == report.IdentityID)
        {
            ReportClassProgress(player, *identity.Lent, report.IsLevelDropAllowed);
            continue;
        }
        // Not loaded: the kept facts.  (The map was swapped out empty above, and nothing in this loop sheds, so the put-back is the entry itself)
        MWClassRecordRow const* row = player->GetClassSet().loaded == true ? player->GetClassRecord(MW_WORLD_MIDGARD, classID) : nullptr;
        std::string const recordText = row != nullptr ? Acore::StringFormat("level {} xp {}", uint32(row->level), row->xp) : std::string("none");
        ROWOWClassReportResult const result = ReportClassFacts(player, report.IdentityID, classID, report.BaseLevel, report.BaseExp, report.IsLevelDropAllowed);
        if (result == ROWOW_CLASS_REPORT_WAITS_PRIMARY || result == ROWOW_CLASS_REPORT_DEFERRED)
        {
            ROWOWLentReport& keptReport = links.LentReportsByClassID.emplace(classID, report).first->second;
            // MW-DEV chunk R7a2 (T575, optional) fix batch (R7a2-REVIEW N6): why a report waits, DEBUG (Logger.module at 4 hides it), once per waiting
            // entry: the flag rides on the kept entry, so the put-back at each session update while the swap waits writes nothing more
            if (result == ROWOW_CLASS_REPORT_WAITS_PRIMARY && keptReport.IsWaitLogged == false)
            {
                keptReport.IsWaitLogged = true;
                LOG_DEBUG("module.ROWOW", "{} ({}): identity {}'s class {} report waits: the class is the seated Primary and identity {} is the body in use",
                    player->GetName(), player->GetGUID().GetCounter(), report.IdentityID, classID, identity.IdentityID);
            }
        }
        else if (result == ROWOW_CLASS_REPORT_SENT)
            LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {}'s record ({}) follows identity {} (base level {} exp {}), lent until now",
                player->GetName(), player->GetGUID().GetCounter(), classID, GetROClassName(classID), recordText, report.IdentityID, report.BaseLevel,
                report.BaseExp);
    }
}

void ROWOWMod::UpdateClassIdentity(Player* player)
{
    // The player's session update (ROWOW_ClassSessionScript: the world thread, while the maps are idle, as the identity's swap needs): what a load, a
    // report or a class switch left, for a moment the player is settled.  It runs for every session every world tick, so with nothing pending it is one
    // lookup of the player's links and its flags.  MW-DEV chunk R3's fix batch (R3-REVIEW S4): IsFormEntryPending is one of them, so a form entry the core
    // refused after the swap is tried again (below, every ROWOW_FORM_ENTRY_RETRY_TIME_IN_MS)
    if (IsEnabled == false)
        return;
    ROWOWClassLinks* links = player->CustomData.Get<ROWOWClassLinks>(ClassLinksKey);
    // MW-DEV chunk W3b phase B (S14, PHASEB-PLAN 5.2 and 6): a class to adopt, the refill and the start store join this early return (they run from here; a
    // refused login never)
    if (links == nullptr || (links->IsCheckPending == false && links->IsReportPending == false && links->IsIdentitySelectPending == false &&
        links->ClosedClassIDsToMail.empty() == true && links->IsClosedCheckPending == false && links->AdoptionClassIDs.empty() == true &&
        links->IsRefillPending == false && links->IsStartStorePending == false && links->IsFormEntryPending == false &&
        links->IsLentSelectPending == false && links->IsLentCheckPending == false && links->LentReportsByClassID.empty() == true &&
        links->IsWornMigrationPending == false) || // (MW-DEV4 chunk R8b-5: the worn-gear migration, design check S1)
        IsLoginRefused(player) == true) // (MW-DEV chunk 31-B23: the lent part, B23-PLAN 5.3; 31-B23-F: its record's check and shed reports)
        return;
    if (player->IsInWorld() == false || player->IsBeingTeleported() == true || player->IsClassSwitchPending() == true || player->IsProfileSwapReloading() == true ||
        player->GetSession() == nullptr || player->GetSession()->PlayerLoading() == true || player->GetSession()->PlayerLogout() == true)
        return;
    ROWOWIdentity* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (identity == nullptr || identity->IsLoaded == false)
        return;
    // MW-DEV chunk 31-B23-F (TODO T547): the lent part's record, before the body's drift guard below (a swap may have just made a part that stopped
    // lending the body, whose record lagged only because its report was deferred: that is no ERROR).  The facts of parts that stopped lending, then
    // the check of a part just loaded (still present, attached or not: its facts are its own either way)
    ReportShedLentParts(player, *identity, *links);
    if (links->IsLentCheckPending == true)
    {
        links->IsLentCheckPending = false;
        if (identity->Lent != nullptr && identity->Lent->Exists == true)
            CheckLentClassProgressAtLoad(player, *identity->Lent);
    }
    if (links->IsCheckPending == true)
    {
        links->IsCheckPending = false;
        CheckClassProgressAtLoad(player, *identity);
    }
    if (links->IsReportPending == true)
    {
        links->IsReportPending = false;
        // MW-DEV4 F1 follow-up: each identity's deferred opt-out (a rebirth, a GM's level down during the switch still lowers the record).  Taken here; a
        // report deferred again puts its own back (ReportClassFacts), and a lent part held by WAITS_PRIMARY keeps it for its shed's entry
        std::set<ObjectGuid::LowType> levelDropIDs;
        levelDropIDs.swap(links->ReportLevelDropIdentityIDs);
        ReportClassProgress(player, *identity, levelDropIDs.count(identity->IdentityID) != 0);
        // MW-DEV chunk 31-B23 fix batch (B23-REVIEW-SERVER S2): the lent part's waiting report too (GainLentExp and its level-ups set the same flag).
        // A made part still on the body, attached or not: MW-DEV chunk 31-B23-F (TODO T547), a switch that ended the lend detached it (the core's
        // OnClassLentChanged) but its facts are still its own, and the drop that takes it off runs later in this update (its shed keeps them for
        // ReportShedLentParts too).  ReportClassProgress skips a record that already agrees, and (fix batch, B23F-REVIEW MUST-1, N-2) its rule for an
        // identity not in use skips a part whose class was relinked or is now the seated Primary (its swap sheds it, the facts kept)
        if (identity->Lent != nullptr && identity->Lent->Exists == true)
        {
            bool const isLentDrop = levelDropIDs.count(identity->Lent->IdentityID) != 0;
            if (ReportClassProgress(player, *identity->Lent, isLentDrop) == ROWOW_CLASS_REPORT_WAITS_PRIMARY && isLentDrop == true)
                links->ReportLevelDropIdentityIDs.insert(identity->Lent->IdentityID);
        }
    }
    // MW-DEV chunk W3b phase B (research 19 3.4 step 2, D588, D666; PHASEB-PLAN 5 and 6): (1) the adoption (one attempt per world tick for the server),
    // (2) a new identity's start store, (3) the refill of the adopted classes' empty bag places.  Before the closed-class mail and the identity select
    // (R3-PLAN 4: the adoption first), and only here: W2.3 and W2.4 are never asked from a load or a logout hook (W2a notes 9 and 13)
    RunAdoptionPass(player, *identity, *links);
    RunStartStore(player, *identity, *links);
    RunBagRefill(player, *identity, *links);
    // MW-DEV4 chunk R8b-5 (D763): the old world-1 worn sets into the class equipment (its own waits: E1, busy, saves), before the closed-class mail, which
    // takes a closed class's old set (D4)
    if (links->IsWornMigrationPending == true)
        RunWornMigrationPass(player, *identity, *links);
    // Chunk 10.5: after a login, every linked class the roles or the alignment close (the core's test in _MailClosedClassEquipment) and that is in no slot is
    // marked again, so a mark a logout dropped is not lost; one line per class
    // (Only for a character whose roles and alignment are set: with them unset no class is closed, the core's own walk returns there too, and
    // GetClassClosedReasons would answer ALIGNMENT and ROLE for every class, mailing a character's things it never asked to close)
    // MW-DEV4 chunk R8b-4 (R8b-PLAN 3.8; R15e Y.7-4): with the class's equipment the core mails a closed Ragnarok class's equipment itself (its groups),
    // so nothing is marked for the module's worn-set mail
    if (links->IsClosedCheckPending == true && player->GetClassSet().loaded == true)
    {
        links->IsClosedCheckPending = false;
        for (auto const& linkPair : links->LinksByClassID)
        {
            if (player->HasClassMatrixAttributes() == false)
                break;
            // MW-DEV4 chunk R8b-5 (D4): with the class's equipment only a class whose identity still has an old world-1 set in memory (the worn half
            // mails it); the rest of its equipment is the core's
            if (IsWornIndexFromClass() == true && HasWornMigrationSet(player, linkPair.second.IdentityID) == false)
                continue;
            MWClassId const cls(MW_WORLD_MIDGARD, linkPair.first);
            uint32 const closedReasons = player->GetClassClosedReasons(cls);
            if (closedReasons == 0 || (closedReasons & MW_CLASS_CLOSED_UNKNOWN) != 0 || (closedReasons & (MW_CLASS_CLOSED_ALIGNMENT | MW_CLASS_CLOSED_ROLE)) == 0)
                continue;
            bool isActive = false;
            for (MWActiveClass const* slot : { &player->GetPrimaryClass(), &player->GetSecondaryClass(), &player->GetBonusClass() })
                if (slot->IsSet() && slot->cls == cls)
                    isActive = true;
            if (isActive == true || links->ClosedClassIDsToMail.insert(linkPair.first).second == false)
                continue;
            LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed by the roles or the alignment at this login: its identity {}'s worn set is mailed "
                "once the character is settled", player->GetName(), player->GetGUID().GetCounter(), linkPair.first, GetROClassName(linkPair.first), linkPair.second.IdentityID);
        }
    }
    // Chunk 10.5: a closed class's identity mailed, only with no identity select pending (the identity in use is then the one it stays; a select done
    // in this update leaves the mail to the next)
    if (links->ClosedClassIDsToMail.empty() == false && links->IsIdentitySelectPending == false)
    {
        std::vector<uint16> classIDs(links->ClosedClassIDsToMail.begin(), links->ClosedClassIDsToMail.end());
        for (uint16 classID : classIDs)
        {
            if (MailClosedClassIdentity(player, *identity, *links, classID) == false)
                break; // It waits, and the others with it
            links->ClosedClassIDsToMail.erase(classID);
            links->ClosedMailSaveRequests = 0; // Done with this class however it ended: the next one gets its own two saves
        }
    }
    // MW-DEV chunk 31-B23 (B23-PLAN 5.1 L3, 5.3; design check S6 a): the lent part, when the body already is the wanted one (the active Ragnarok class's
    // link is the identity in use).  When the body must change first, the swap below reads the part (L2).  A load or drop UpdateLentIdentity deferred
    // (a cast, a teleport) is tried again every ROWOW_FORM_ENTRY_RETRY_TIME_IN_MS from LentRetryTick.  Before the identity select's same-ID branch, which
    // clears IsIdentitySelectPending and returns
    if (links->IsLentSelectPending == true || links->IsIdentitySelectPending == true)
    {
        uint16 const activeClassID = GetActiveROClassID(player);
        ObjectGuid::LowType const activeLinkID = activeClassID != 0 ? GetClassLinkInMemory(player, activeClassID) : 0;
        bool const isRetryDue = links->IsIdentitySelectPending == true || links->LentRetryTick == 0 ||
            GetTick() - links->LentRetryTick >= ROWOW_FORM_ENTRY_RETRY_TIME_IN_MS;
        if (activeLinkID == identity->IdentityID && (activeClassID == 0 || links->LinksByClassID.count(activeClassID) != 0) && isRetryDue == true)
            UpdateLentIdentity(player, *identity, "the session update", ROWOW_LENT_LOAD_SESSION);
    }
    // MW-DEV chunk R3's fix batch (R3-REVIEW S4): a pending form entry goes on too (a retry: the identity select was done, EnterROForm was refused)
    bool const isFormEntryRetry = links->IsIdentitySelectPending == false;
    if (isFormEntryRetry == true && links->IsFormEntryPending == false)
        return;
    // The identity in use: the active Ragnarok class's, else (MW-DEV chunk R3, R3-PLAN P22, research 15e D531) the empty identity, 0: no save slot is
    // picked any more
    uint16 classID = GetActiveROClassID(player);
    ObjectGuid::LowType wantedID = 0;
    if (classID != 0)
    {
        auto linkIter = links->LinksByClassID.find(classID);
        if (linkIter == links->LinksByClassID.end())
        {
            if (links->IsIdentitySelectPending == true) // MW-DEV chunk 35-R1b fix batch (REVIEW N-2): a mark only when the flag changes (a retry runs every update)
                MarkROProgression(player); // MW-DEV chunk 35-R1b (M10)
            links->IsIdentitySelectPending = false; // Not linked (its commit failed): the next login's repair links it
            return;
        }
        wantedID = linkIter->second.IdentityID;
    }
    // MW-DEV chunk R3 (R3-PLAN C5 b, N5; research 15e D541): the Midgard entry, the one change of the identity in use on a Ragnarok map: out of the form,
    // with the Primary a Midgard class (the class wanted here, GetActiveROClassID's first).  The arrival could not swap its identity in (the core's arrival
    // repair seated the class on the map thread; an NPC run held the identity; a made identity was still in use), so EnterROForm refused and left
    // IsFormEntryPending: the swap runs here, then the form starts
    MWActiveClass const& primary = player->GetPrimaryClass();
    bool const isMidgardEntry = IsROMap(player->GetMapId()) == true && identity->IsInForm == false && primary.IsSet() && primary.cls.world == MW_WORLD_MIDGARD &&
        primary.cls.id == classID;
    if (isFormEntryRetry == true && isMidgardEntry == false)
        return; // (R3-REVIEW S4: a retry only ever does the Midgard entry; no other identity change without a select pending)
    if (wantedID == identity->IdentityID) // (R3: a swap to 0 is one too; the early return was "wantedID == 0 ||" before)
    {
        // MW-DEV chunk 35-R1b fix batch (REVIEW N-2): a mark only when the flag changes; a form entry retry (combat on a Ragnarok map) runs this every update
        if (links->IsIdentitySelectPending == true)
            MarkROProgression(player); // MW-DEV chunk 35-R1b (M10)
        links->IsIdentitySelectPending = false;
        uint16 const oldClassID = identity->ClassID;
        identity->ClassID = GetIdentityClassID(player, identity->IdentityID);
        if (identity->ClassID != oldClassID)
            player->MarkSpellOwnersChanged(); // MW-DEV 75e: 0x560 lists its skills by its class
        // (Swapped in elsewhere since the refusal; or R3-REVIEW S4, the retry: the core refused the form after the swap.  Not every tick: EnterROForm
        // interrupts the casts and the core logs each refusal, so every ROWOW_FORM_ENTRY_RETRY_TIME_IN_MS, and never during a cast, the travel spell's included.
        // The core's own arrival repair and hold's end call EnterGameFormNow too: this is the module's own way, not the only one)
        if (isMidgardEntry == true && links->IsFormEntryPending == true && (isFormEntryRetry == false || (GetTick() - links->FormEntryRetryTick >=
            ROWOW_FORM_ENTRY_RETRY_TIME_IN_MS && player->IsNonMeleeSpellCast(false) == false)))
        {
            links->FormEntryRetryTick = GetTick();
            EnterROForm(player);
        }
        return;
    }
    // Out of the form and its world, with nothing under way (as the page's slot change was, an NPC run holding the identity included): else at a later
    // update.  The Midgard entry asks its own guards (GetMidgardEntryBlockedText: from the empty identity only an NPC run)
    if ((isMidgardEntry == true ? GetMidgardEntryBlockedText(player, *identity) : GetIdentityChangeBlockedText(player, *identity)) != nullptr)
        return;
    if (UseClassIdentity(player, wantedID, isMidgardEntry) == true)
    {
        links->IsIdentitySelectPending = false;
        MarkROProgression(player); // MW-DEV chunk 35-R1b (M10; the swap marked too, M6)
        if (isMidgardEntry == true)
        {
            links->FormEntryRetryTick = GetTick(); // (R3-REVIEW S4: a refusal now is tried again after ROWOW_FORM_ENTRY_RETRY_TIME_IN_MS)
            EnterROForm(player); // In the world: CompleteROFormChange finishes the arrival's part at once; IsFormEntryPending is cleared when the form is on
        }
    }
}

ROWOWClassLinks* ROWOWMod::GetClassLinksInMemory(Player* player) const
{
    // MW-DEV chunk R3's fix batch (R3-REVIEW N1): CustomData.Get only; null when missing or not read yet (GetClassLinks reads them at the first call)
    ROWOWClassLinks* links = player != nullptr ? player->CustomData.Get<ROWOWClassLinks>(ClassLinksKey) : nullptr;
    return links != nullptr && links->IsLoaded == true ? links : nullptr;
}

ObjectGuid::LowType ROWOWMod::GetClassLinkInMemory(Player const* player, uint16 classID) const
{
    // MW-DEV chunk R3: CustomData.Get only (GetClassLinks may read the database): 0 for no link, or the links not read yet
    ROWOWClassLinks const* links = player != nullptr ? player->CustomData.Get<ROWOWClassLinks>(ClassLinksKey) : nullptr;
    if (links == nullptr || links->IsLoaded == false)
        return 0;
    auto linkIter = links->LinksByClassID.find(classID);
    return linkIter != links->LinksByClassID.end() ? linkIter->second.IdentityID : 0;
}

ROWOWIdentity* ROWOWMod::UseMidgardPrimaryIdentityAtArrival(Player* player)
{
    // MW-DEV chunk R3 (R3-PLAN C5 a, N4; research 15e 2.2, D541): an arrival on a Ragnarok map out of the form (the login, or MSG_MOVE_WORLDPORT_ACK: the
    // world thread, the maps idle, the character in no map yet), before EnterROForm.  The border seated the Primary on the old map; its identity comes into
    // use here, so the form plays it from its first tick.  Only from the empty identity (R3-DESIGN-CHECK S8: a made identity in use, a stale one whose exit
    // swap was still waiting or an astral Secondary's, is left to the session update, which saves it), and only with no NPC run holding it (S3: the
    // swap erases the identity object a run's context points to).  Then nothing is saved and no item moves (SwapIdentityInUse from the empty identity),
    // so the swap is safe before the character is added to its map.  Otherwise EnterROForm refuses and the session update swaps (C5 b)
    ROWOWIdentity* identity = GetIdentity(player);
    MWActiveClass const& primary = player->GetPrimaryClass();
    if (IsEnabled == false || identity->IsInForm == true || IsROMap(player->GetMapId()) == false || primary.IsSet() == false || primary.cls.world != MW_WORLD_MIDGARD)
        return identity;
    ObjectGuid::LowType const linkID = GetClassLinkInMemory(player, primary.cls.id);
    if (linkID == 0 || linkID == identity->IdentityID)
        return identity; // (No link: EnterROForm logs it)
    if (identity->IdentityID != 0)
    {
        LOG_INFO("module.ROWOW", "{} ({}) arrives on map {}: its Primary {} {}'s identity {} comes into use at the session update (identity {} is in use)", player->GetName(),
            player->GetGUID().GetCounter(), player->GetMapId(), primary.cls.id, GetROClassName(primary.cls.id), linkID, identity->IdentityID);
        return identity;
    }
    if (GetMidgardEntryBlockedText(player, *identity) != nullptr)
    {
        LOG_INFO("module.ROWOW", "{} ({}) arrives on map {}: an NPC run holds the empty identity, so its Primary {} {}'s identity {} comes into use at the session update",
            player->GetName(), player->GetGUID().GetCounter(), player->GetMapId(), primary.cls.id, GetROClassName(primary.cls.id), linkID);
        return identity;
    }
    identity = SwapIdentityInUse(player, linkID);
    LOG_INFO("module.ROWOW", "{} ({}) arrives on map {}: the identity in use is {} ({}) for its Primary {} {}, in place of the empty identity (nothing saved)",
        player->GetName(), player->GetGUID().GetCounter(), player->GetMapId(), linkID, identity->Exists == true ? "made" : "not made yet: the form makes it",
        primary.cls.id, GetROClassName(primary.cls.id));
    return identity;
}

void ROWOWMod::ClearFormEntryPending(Player* player, char const* why) const
{
    // MW-DEV chunk R3 (R3-DESIGN-CHECK S5): memory only (CustomData.Get: never a load at logout)
    ROWOWClassLinks* links = player != nullptr ? player->CustomData.Get<ROWOWClassLinks>(ClassLinksKey) : nullptr;
    if (links == nullptr || links->IsFormEntryPending == false)
        return;
    links->IsFormEntryPending = false;
    MarkROProgression(player); // MW-DEV chunk 35-R1b (M10)
    LOG_INFO("module.ROWOW", "{} ({}): the form's entry no longer waits for the Primary's identity ({})", player->GetName(), player->GetGUID().GetCounter(), why);
}

bool ROWOWMod::UseClassIdentity(Player* player, ObjectGuid::LowType identityID, bool isMidgardEntry)
{
    // The identity in use becomes another (the active class's, or none: the empty identity, D531), by SwapIdentityInUse, on the world thread while the
    // maps are idle (UpdateClassIdentity, from the player's session update).  MW-DEV chunk R3 (R3-PLAN P23): no save slot; 0 is accepted (the empty
    // identity: nothing of it is made, the checks downstream read Exists).  Nothing is written to the slot tables
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false)
        return false;
    if (identity->IdentityID == identityID)
        return true;
    if ((isMidgardEntry == true ? GetMidgardEntryBlockedText(player, *identity) : GetIdentityChangeBlockedText(player, *identity)) != nullptr)
        return false;
    ObjectGuid::LowType oldIdentityID = identity->IdentityID;
    identity = SwapIdentityInUse(player, identityID);
    LOG_INFO("module.ROWOW", "{} ({}): the identity in use is {} ({}) in place of {}, for {}", player->GetName(), player->GetGUID().GetCounter(), identityID,
        identityID == 0 ? "the empty identity" : (identity->Exists == true ? "made" : "not made yet"), oldIdentityID, GetActiveROClassID(player) != 0 ?
        Acore::StringFormat("its Ragnarok class {} {}", identity->ClassID, GetROClassName(identity->ClassID)) : std::string("no Ragnarok class is active"));

    SendROStatusToClient(player);
    // MW-DEV chunk N6 (F2DEP-REVIEW N6): a body whose status is not sent out of the form (the empty identity after an unseat, an unmade one, a worn set
    // not yet in use: SendROStatusToClient's own gate, CanSendROStatusOutOfForm) leaves the client's last ROWOWSTATUS standing, field 12 "1" keyed to the
    // class just unseated (the arrival repair's switch, an out-of-form login that unseats).  ROWOWFORM 0 restates "out of the form", and RO_Identity
    // clears canRaise on it (RO_Identity_OnFormChanged).  Once per swap (the early return above), off the Ragnarok maps only (GetIdentityChangeBlockedText);
    // not the Midgard entry, whose EnterROForm follows at once.  A later status of this body sets field 12 again
    if (isMidgardEntry == false && identity->IsInForm == false && CanSendROStatusOutOfForm(player, *identity) == false)
        SendROFormStateToClient(player);
    SendLentTreesToClient(player, *identity, true); // MW-DEV chunk 31-B23 (B23-PLAN 5.2 step 6, L2): the new body's lent tree (or an empty one) and ROWOWTREES
    SendHairToClient(player);
    SendSpriteJobsToClient(player);
    return true;
}

bool ROWOWMod::CanSwitchROClass(Player* player, uint8 /*slot*/, uint16 /*toClassID*/, std::string& reason, bool border, bool isGMForceSet, bool inPlace)
{
    // A Ragnarok class going into or out of a slot: never in its world or its form (the identity in use changes with it), nor while the identity is busy
    // (the engine itself refuses in combat, dead, in a form, and while the page's bags are on the character).  The class matrix and "offered" are the
    // engine's; the Primary slot is the core's gate's (open since chunk 10.10).  MW-DEV chunk 10.10 (research 15a section 2.3): a border request (the
    // system's own change for the place, GM .mwclass set until chunk 10.11) is let through on a Ragnarok map, never in the form
    // MW-DEV chunk G5 (gate plan, Lane Core's C1): GM .mwclass forceset (ignorePlace, a test tool) is let through on a Ragnarok map out of the form
    // too (the GM form-off hold, T831/T845: no identity is in use), since C1 holds forceset to the place's class rule and Midgard is then the one place
    // an RO class can be seated.  A player's request still isn't (D10, changing class inside Midgard, is Nathan's)
    // MW-DEV chunk G6 (Nathan D10, Lane Core classset31 step D): the player's in-place change in Midgard (request.inPlace, set only by the core's
    // player request handler on a Midgard map with the form on or wanted) passes both clauses: the core leaves the form before the switch, asks
    // again out of it on the RO map, and puts the form back at the next update; EnterROForm waits for the new Primary's identity to come into use
    // (UpdateClassIdentity).  The busy states below still refuse.  Under the GM form-off hold a request is not in place: the map clause stands
    ROWOWIdentity const* identity = GetIdentity(player);
    if (inPlace == false && (identity->IsInForm == true || (border == false && isGMForceSet == false && IsROMap(player->GetMapId()) == true)))
    {
        reason = "You can't change a Ragnarok Online class in the Ragnarok Online world.";
        return false;
    }
    // MW-DEV chunk 10.11: a border's switch runs inside the travel the world travel spell started (on the old map, before the transfer), so a border request
    // passes the travel's own busy states
    if (identity->IsLeavingForReset == true || (border == false && (IsWorldTravelRequested(player) == true || player->IsBeingTeleported() == true)) ||
        player->GetTradeData() != nullptr)
    {
        reason = "You can't change your Ragnarok Online class right now.";
        return false;
    }
    return true;
}

bool ROWOWMod::SetClassLevelFromCore(Player* player, uint16 classID, uint8 level, std::string* refusal)
{
    // GM .mwclass level for a Ragnarok class: the identity's base level, as .ro level sets it (its status points by the level), then reported.  Only for
    // the class's identity in use
    ROWOWIdentity* identity = GetIdentity(player);
    ROWOWJob const* job = GetJob(identity->JobID);
    if (IsEnabled == false || identity->ClassID != classID || identity->Exists == false || job == nullptr)
    {
        if (refusal != nullptr)
            *refusal = "its Ragnarok Online character is not the one in use, or not made yet (.ro level sets the level of the one in use)";
        return false;
    }
    uint32 newBaseLevel = std::max<uint32>(1, std::min<uint32>(level, job->MaxBaseLevel));
    auto oldPointsIter = StatusPointsByBaseLevel.find(identity->BaseLevel);
    auto newPointsIter = StatusPointsByBaseLevel.find(newBaseLevel);
    int64 statusPointChange = int64(newPointsIter != StatusPointsByBaseLevel.end() ? newPointsIter->second : 0) -
        int64(oldPointsIter != StatusPointsByBaseLevel.end() ? oldPointsIter->second : 0);
    identity->StatusPoints = uint32(std::max<int64>(0, int64(identity->StatusPoints) + statusPointChange));
    uint32 oldBaseLevel = identity->BaseLevel;
    identity->BaseLevel = newBaseLevel;
    identity->BaseExp = 0;
    RefreshROForm(player);
    GrantMidgardAchievements(player);
    LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {}'s identity {} base level {} -> {} (the core's .mwclass level)", player->GetName(), player->GetGUID().GetCounter(),
        classID, GetROClassName(classID), identity->IdentityID, oldBaseLevel, newBaseLevel);
    ReportClassProgress(player, *identity, true); // MW-DEV4 F1: a GM's level, down too
    return true;
}

bool ROWOWMod::MailClosedClassIdentity(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links, uint16 classID)
{
    // MW-DEV stage 10 chunk 10.5 (MWDevNotes research 15 section 5.3, R8): the session update (the world thread, the maps idle), with no identity select
    // pending.  True when this class is done with (mailed, nothing to mail, or refused with a line: the next login or change of roles or alignment offers it again);
    // false to look again at a later update.  The rules (a wait costs no query: every test before the first query is in memory):
    // 1. Only a class still closed by the roles or the alignment and in no slot (a later change may have opened it again), with a linked identity.
    // 2. Only while nothing the identity's things can be part of is under way (GetIdentityChangeBlockedText's: the RO world or form, combat, death, a trade,
    //    a loot, a cast, a world travel, an NPC run holding it).
    // 3. MW-DEV chunk W3b (research 19 X12, plan G11): the WORN set only.  The carried half is gone with the carried sets: a Ragnarok class's bags are its
    //    class inventory, which the core mails itself (_MailClosedClassEquipment's candidates, before it hands the class here: W2a's W2.5, D589),
    //    a cut identity's set waits in the pending table for its adoption, and an identity the cut has not marked keeps its old put away rows (record,
    //    never read: the next start's cut moves them).
    // 4. Memory and the database agree: nothing of the worn set has a change not saved yet (else a save is asked for and a later update looks again, at
    //    most twice); after a flush the rows are read back and must hold exactly what memory holds; no item of them has any other row (a bag, a bank, an
    //    auction, a mail, a class inventory, an unmarked identity's put away row, a pending row) and every one is the character's.  Any disagreement:
    //    nothing is mailed.
    // 5. ONE transaction, waited for: the character's row locked, the mails (the core's dormant mail, Player::PrepareClassModuleMail), per item its
    //    mail_items row taken FROM its own row (INSERT ... SELECT) and that row deleted by its item guid.  Memory changes only once it committed: the
    //    worn items leave the world equipment set, and the core hands them to the mails.  A failed commit changes nothing: every item stays where it was,
    //    with an error line.
    // Not mailed (they stay the identity's): its cart, its storage (the account's Ragnarok bank), its zeny, its pets.  The identity, its link, its
    // record and every other row of it stay as they are
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
    MWClassId const cls(MW_WORLD_MIDGARD, classID);
    std::string const className = GetROClassName(classID);

    // MW-DEV4 chunk R8b-4 (R8b-PLAN 3.8; R15e Y.7-4): with the class's equipment (IsWornIndexFromClass) a Ragnarok class's worn gear is its core class
    // equipment, which the core's dormant mail takes when the class closes (its groups' character_world_item kind 1 rows; the core calls OnClassClosed
    // only for a class with no equipment group).  So the module mails no worn set then.  An identity's legacy world-1 set (kind 0 rows, not worn since
    // E1) is the worn-gear migration's (R8b-5, D763), not mailed here.  Its other things stay the identity's, as before
    // MW-DEV4 chunk R8b-5 (D4, R8b-5-PLAN 3 "Closed class"): an identity that still has an old world-1 set (kind 0, the migration's) gets that set
    // mailed by the worn half below, with its audit rows; with none the module mails nothing, as before
    if (IsWornIndexFromClass() == true)
    {
        auto wornLinkIter = links.LinksByClassID.find(classID);
        if (wornLinkIter == links.LinksByClassID.end() || HasWornMigrationSet(player, wornLinkIter->second.IdentityID) == false)
        {
            LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed: its equipment is the core's class equipment, mailed by the core; the module mails nothing",
                player->GetName(), guid, classID, className);
            return true;
        }
    }

    // 1. (Roles or alignment unset: no class is closed; GetClassClosedReasons would answer ALIGNMENT and ROLE for every class then)
    bool const hasValues = player->HasClassMatrixAttributes();
    uint32 const closedReasons = hasValues == true ? player->GetClassClosedReasons(cls) : 0;
    bool isActive = false;
    for (MWActiveClass const* slot : { &player->GetPrimaryClass(), &player->GetSecondaryClass(), &player->GetBonusClass() })
        if (slot->IsSet() && slot->cls == cls)
            isActive = true;
    if (closedReasons == 0 || (closedReasons & MW_CLASS_CLOSED_UNKNOWN) != 0 || (closedReasons & (MW_CLASS_CLOSED_ALIGNMENT | MW_CLASS_CLOSED_ROLE)) == 0 || isActive == true)
    {
        LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is {} now: nothing of its identity is mailed", player->GetName(), guid, classID, className,
            isActive == true ? "active" : "open again");
        return true;
    }
    auto linkIter = links.LinksByClassID.find(classID);
    if (linkIter == links.LinksByClassID.end())
    {
        LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed and has no identity linked: nothing to mail", player->GetName(), guid, classID, className);
        return true;
    }
    ObjectGuid::LowType const identityID = linkIter->second.IdentityID;
    bool const isInUse = identity.IdentityID == identityID;

    // 2. Waits that cost nothing: every test here is in memory, so a wait runs no query at any update
    if (GetIdentityChangeBlockedText(player, identity) != nullptr || player->IsWorldEquipmentLoaded() == false ||
        (isInUse == true && identity.IsWorldEquipmentActivationPending == true))
        return false;

    // 3. Memory: the worn set (in use or put away, it is in memory from the login).  Anything not saved yet asks for a save (at most twice) before any
    //    query is made
    std::map<uint8, Item*> wornItems;
    for (uint8 slot = 0; slot < ROWOW_WORN_SLOT_COUNT; slot++)
        if (Item* item = player->GetWorldEquipmentSetItem(ROWOW_MAP_WORLD, identityID, slot))
            wornItems[slot] = item;
    bool isUnsaved = false;
    for (auto const& wornPair : wornItems)
        if (wornPair.second->GetState() != ITEM_UNCHANGED)
            isUnsaved = true;
    auto askSave = [&](char const* why) -> bool
    {
        if (links.ClosedMailSaveRequests >= 2)
        {
            LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}'s identity {}: {} after two saves, so nothing of it is mailed and nothing changed (the next change of roles "
                "or alignment, or the next login, offers it again)", player->GetName(), guid, classID, className, identityID, why);
            links.ClosedMailSaveRequests = 0;
            return true;
        }
        links.ClosedMailSaveRequests++;
        LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {}'s identity {}: {}, so the character is saved and the mail waits for a later update", player->GetName(), guid,
            classID, className, identityID, why);
        player->SaveToDB(false, false);
        return false;
    };
    if (isUnsaved == true)
        return askSave("its things have changes not saved yet");

    // 4. A flush (everything queued for the character before this is written: a save, the commit of an identity select that put this identity away),
    //    then the rows
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        CharacterDatabasePreparedStatement* lockStmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
        lockStmt->SetData(0, guid);
        flushTrans->Append(lockStmt);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }
    std::map<uint8, ObjectGuid::LowType> wornRows;
    if (QueryResult result = CharacterDatabase.Query("SELECT `slot`, `item` FROM `character_world_item` WHERE `guid` = {} AND `kind` = 0 AND `world` = {} AND `set_key` = {}", guid,
        uint32(ROWOW_MAP_WORLD), identityID))
    {
        do
        {
            Field* fields = result->Fetch();
            wornRows[fields[0].Get<uint8>()] = fields[1].Get<uint32>();
        } while (result->NextRow());
    }
    bool isEqual = wornRows.size() == wornItems.size();
    for (auto const& wornPair : wornItems)
    {
        auto rowIter = wornRows.find(wornPair.first);
        if (rowIter == wornRows.end() || rowIter->second != wornPair.second->GetGUID().GetCounter())
            isEqual = false;
    }
    if (isEqual == false)
        return askSave("its worn set in memory and its rows differ");

    // Every item's other rows: none may hold it (a bag, a bank, an auction, a mail, a class inventory, a put away list, a pending row), and every one is
    // the character's
    std::string wornIDs;
    for (auto const& wornPair : wornItems)
        wornIDs += Acore::StringFormat("{}{}", wornIDs.empty() == true ? "" : ",", wornPair.second->GetGUID().GetCounter());
    if (wornIDs.empty() == true)
    {
        LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed: its identity {} wears nothing, so nothing is mailed by the module (its bags are its class "
            "inventory's, or wait to be adopted)", player->GetName(), guid, classID, className, identityID);
        return true;
    }
    std::string const& allIDs = wornIDs;
    std::string otherRowsText;
    // MW-DEV chunk W3a: a cut identity's record rows are not put away rows (they may name a worn item without holding it), and a pending row holds its item
    char const* const stowedCountSql = AreCarriedSetCutTablesReady() == true ? "(SELECT COUNT(*) FROM `mod_rowow_identity_stowed_item` WHERE `item_guid` IN ({0}) AND `guid` NOT "
        "IN (SELECT `identity` FROM `mod_rowow_identity_carried_migration`))" : "(SELECT COUNT(*) FROM `mod_rowow_identity_stowed_item` WHERE `item_guid` IN ({0}))";
    char const* const pendingCountSql = AreCarriedSetCutTablesReady() == true ? "(SELECT COUNT(*) FROM `mod_rowow_identity_carried_pending` WHERE `item` IN ({0}))" : "0";
    std::string const otherRowsSql = Acore::StringFormat("SELECT (SELECT COUNT(*) FROM `character_inventory` WHERE `item` IN ({{0}})), (SELECT COUNT(*) FROM "
        "`account_bank_item` WHERE `item` IN ({{0}})), (SELECT COUNT(*) FROM `auctionhouse` WHERE `itemguid` IN ({{0}})), (SELECT COUNT(*) FROM `mail_items` WHERE `item_guid` IN "
        "({{0}})), (SELECT COUNT(*) FROM `guild_bank_item` WHERE `item_guid` IN ({{0}})), (SELECT COUNT(*) FROM `character_world_item` WHERE `item` IN ({{0}})), {}, (SELECT "
        "COUNT(*) FROM `item_instance` WHERE `guid` IN ({{0}}) AND `owner_guid` = {{1}}), (SELECT COUNT(*) FROM `mw_character_inventory` WHERE `item` IN ({{0}})), (SELECT "
        "COUNT(*) FROM `mw_character_combo_inventory` WHERE `item` IN ({{0}})), {}", stowedCountSql, pendingCountSql);
    if (QueryResult result = CharacterDatabase.Query(otherRowsSql, allIDs, guid))
    {
        Field* fields = result->Fetch();
        uint64 const wornCount = wornItems.size();
        if (fields[0].Get<uint64>() != 0 || fields[1].Get<uint64>() != 0 || fields[2].Get<uint64>() != 0 || fields[3].Get<uint64>() != 0 || fields[4].Get<uint64>() != 0 ||
            fields[6].Get<uint64>() != 0 || fields[8].Get<uint64>() != 0 || fields[9].Get<uint64>() != 0 || fields[10].Get<uint64>() != 0)
            otherRowsText = Acore::StringFormat("{} bag, {} bank, {} auction, {} mail, {} guild bank, {} put away, {} class inventory, {} engine inbox and {} pending rows "
                "hold some of them", fields[0].Get<uint64>(), fields[1].Get<uint64>(), fields[2].Get<uint64>(), fields[3].Get<uint64>(), fields[4].Get<uint64>(),
                fields[6].Get<uint64>(), fields[8].Get<uint64>(), fields[9].Get<uint64>(), fields[10].Get<uint64>());
        else if (fields[5].Get<uint64>() != wornCount)
            otherRowsText = Acore::StringFormat("{} world item rows for {} worn", fields[5].Get<uint64>(), wornCount);
        else if (fields[7].Get<uint64>() != wornCount)
            otherRowsText = Acore::StringFormat("{} of their {} item rows are the character's", fields[7].Get<uint64>(), wornCount);
    }
    else
        otherRowsText = "the check of their rows could not be read";
    if (otherRowsText.empty() == false)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}'s identity {}: {}, so nothing of it is mailed and nothing changed", player->GetName(), guid, classID, className,
            identityID, otherRowsText);
        return true;
    }

    // The mail's order (the dormant mail's): the worn set by slot
    std::vector<MWClassModuleMailItem> mailItems;
    for (auto const& wornPair : wornItems)
    {
        MWClassModuleMailItem mailItem;
        mailItem.item = wornPair.second;
        mailItem.carried = false;
        mailItem.bag = 0;
        mailItem.slot = wornPair.first;
        mailItems.push_back(mailItem);
    }
    // 5. The core's own test for a worn item leaving its set (Player::RemoveWorldEquipmentSetItem: not looted, not in a trade), asked before the commit, so
    //    the worn items can always leave memory after it (step 2 excludes both already; this keeps the kick below unreachable by construction)
    for (auto const& wornPair : wornItems)
    {
        if (player->GetLootGUID() == wornPair.second->GetGUID() || wornPair.second->IsInTrade() == true)
            return false; // In memory: a later update
    }
    MWClassEquipmentMailPlan plan;
    std::string refusal;
    if (player->PrepareClassModuleMail(cls, mailItems, plan, &refusal) == false)
        return true;
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    CharacterDatabasePreparedStatement* lockStmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
    lockStmt->SetData(0, guid);
    trans->Append(lockStmt);
    player->AppendClassModuleMailRows(plan, trans);
    for (uint32 index = 0; index < uint32(mailItems.size()); index++)
    {
        uint32 const mailID = Player::GetClassModuleMailId(plan, index);
        ObjectGuid::LowType const itemGUID = mailItems[index].item->GetGUID().GetCounter();
        trans->Append("INSERT INTO `mail_items` (`mail_id`, `item_guid`, `receiver`) SELECT {}, `item`, {} FROM `character_world_item` WHERE `guid` = {} AND `kind` = 0 AND `world` = {} "
            "AND `set_key` = {} AND `item` = {}", mailID, guid, guid, uint32(ROWOW_MAP_WORLD), identityID, itemGUID);
        trans->Append("DELETE FROM `character_world_item` WHERE `guid` = {} AND `kind` = 0 AND `world` = {} AND `set_key` = {} AND `item` = {}", guid, uint32(ROWOW_MAP_WORLD),
            identityID, itemGUID);
        // MW-DEV4 chunk R8b-5 (design check S5): with the class's equipment this is the migration's MAIL outcome, recorded in the same transaction
        if (IsWornIndexFromClass() == true)
        {
            ROWOWWornMigrationItem auditItem;
            auditItem.Slot = mailItems[index].slot;
            auditItem.ItemGUID = itemGUID;
            auditItem.Entry = mailItems[index].item->GetEntry();
            auditItem.Reason = "closed class: mailed";
            AppendWornMigrationAudit(trans, guid, identityID, classID, auditItem, ROWOW_WORN_MIGRATION_MAILED);
        }
    }
    if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}'s identity {}: the mail's transaction did not commit, so nothing of it is mailed and nothing changed: its {} worn "
            "items stay where they were (the next login or change of roles or alignment offers it again)", player->GetName(), guid, classID, className, identityID,
            wornItems.size());
        return true;
    }

    // Memory follows the committed rows: the worn items out of the world equipment set (their rows went with the mail, so the transaction the core's
    // call appends its own deletes to is never committed); then the core hands them all to the mails
    bool isDetached = true;
    for (auto const& wornPair : wornItems)
    {
        CharacterDatabaseTransaction unusedTrans = CharacterDatabase.BeginTransaction();
        Item* removedItem = player->RemoveWorldEquipmentSetItem(ROWOW_MAP_WORLD, identityID, wornPair.first, unusedTrans);
        if (removedItem != wornPair.second)
            isDetached = false;
    }
    if (isDetached == false)
    {
        // Cannot happen after the checks above (the core refuses an item that is looted or traded, both excluded by step 2).  The mails are in the
        // database with every item; memory is not trusted: the session ends and the next login reads the mails
        LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}'s identity {}: its items are mailed in the database but a worn item would not leave its set in memory; the "
            "session is closed so the next login reads the mails", player->GetName(), guid, classID, className, identityID);
        player->GetSession()->KickPlayer("ROWOWMod::MailClosedClassIdentity");
        return true;
    }
    if (isInUse == true)
    {
        RebuildWornEquipment(player, identity);
        RefreshWorldIdentityLook(player);
        // MW-DEV chunk R7a (design check S4): its worn items left; out of the form the status without them (nothing when its class is no longer the
        // active seat's, CanSendROStatusOutOfForm)
        if (identity.IsInForm == false)
            SendROStatusToClient(player);
    }
    player->FinishClassEquipmentMail(plan);
    LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed: its identity {} ({}) had its {} worn items mailed (its bags are its class inventory's, mailed by "
        "the core, or wait to be adopted); the identity, its link and its record stay", player->GetName(), guid, classID, className, identityID, isInUse == true ? "in use" :
        "put away", wornItems.size());
    links.ClosedMailSaveRequests = 0;
    return true;
}

bool ROWOWMod::IsLinkedIdentityMade(Player* player, ROWOWIdentity const& identity, ObjectGuid::LowType identityID)
{
    // MW-DEV chunk W3b phase B (PHASEB-PLAN 5.3 step 0, 6): memory only.  The identity in use answers itself; another by its summary (R2: an entry exists
    // only when its row does)
    if (identityID == 0)
        return false;
    if (identityID == identity.IdentityID)
        return identity.Exists;
    ROWOWIdentitySummaries const* summaries = GetIdentitySummaries(player);
    return summaries->IsLoaded == true && summaries->ByID.count(identityID) != 0;
}

void ROWOWMod::RunAdoptionPass(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links)
{
    // MW-DEV chunk W3b phase B (research 19 3.4 step 2, D588; PHASEB-PLAN 5.2; W2a notes 2, 12, 15).  The session update (the world thread, the maps idle,
    // the player settled: UpdateClassIdentity's tests).  The free tests first (memory, and the queue's size): a class waits with no read when its back-off
    // has not run out, it stopped this session, its identity is not made (its making is a trigger), it is seated but its inventory is not loaded (the
    // next switch's end or login is a trigger), its inventory is loaded while the slots are borrowed (another world's form), or the characters
    // database's queue is above the core's limit (asked before our own flush, so the flush never defeats the core's guard).  Then at most ONE attempt
    // per world tick for the whole server (AdoptionTick: set before the attempt's first read, and an attempt counts whatever it ends with)
    if (links.AdoptionClassIDs.empty() == true)
        return;
    uint32 const nowMS = getMSTime();
    std::vector<uint16> classIDs(links.AdoptionClassIDs.begin(), links.AdoptionClassIDs.end());
    for (uint16 classID : classIDs)
    {
        auto linkIter = links.LinksByClassID.find(classID);
        if (linkIter == links.LinksByClassID.end() || links.AdoptionStoppedClassIDs.count(classID) != 0)
        {
            links.AdoptionClassIDs.erase(classID); // Unlinked since, or stopped: nothing to do (a link or the next login asks again)
            continue;
        }
        if (auto retryIter = links.AdoptionRetryAtMS.find(classID); retryIter != links.AdoptionRetryAtMS.end() && int32(retryIter->second - nowMS) > 0)
            continue;
        if (IsLinkedIdentityMade(player, identity, linkIter->second.IdentityID) == false)
            continue;
        MWClassId const cls(MW_WORLD_MIDGARD, classID);
        uint8 const inventory = player->GetCarriedInventoryOfClass(cls);
        if (inventory == MW_CARRIED_INVENTORY_COUNT && IsROClassInSlot(player, classID) == true)
            continue;
        if (inventory != MW_CARRIED_INVENTORY_COUNT && player->AreCarriedSlotsBorrowed() == true)
            continue;
        if (CharacterDatabase.QueueSize() > ROWOW_ADOPT_QUEUE_LIMIT)
            return;
        if (AdoptionTick == WorldTick)
            return; // This tick's attempt is spent (this player or another): the next tick
        AdoptionTick = WorldTick;
        ROWOWAdoptionResult const result = RunAdoption(player, identity, links, classID);
        if (result == ROWOW_ADOPTION_DONE)
        {
            links.AdoptionClassIDs.erase(classID);
            links.AdoptionRetryAtMS.erase(classID);
            links.AdoptionBackOffMS.erase(classID);
        }
        else if (result == ROWOW_ADOPTION_STOPPED)
        {
            links.AdoptionClassIDs.erase(classID);
            links.AdoptionStoppedClassIDs.insert(classID);
        }
        else
        {
            // 5 s, doubling to 60 s; a trigger for the class clears it (RequestAdoption)
            uint32& backOffMS = links.AdoptionBackOffMS[classID];
            backOffMS = backOffMS == 0 ? ROWOW_ADOPT_BACK_OFF_FIRST_MS : std::min<uint32>(backOffMS * 2, ROWOW_ADOPT_BACK_OFF_MAX_MS);
            links.AdoptionRetryAtMS[classID] = getMSTime() + backOffMS;
            LOG_INFO("module.ROWOW", "{} ({}): the adoption of Ragnarok class {} {} waits {} s (tick {})", player->GetName(), player->GetGUID().GetCounter(), classID,
                GetROClassName(classID), backOffMS / 1000, WorldTick);
        }
        return;
    }
}

ROWOWMod::ROWOWAdoptionResult ROWOWMod::RunAdoption(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links, uint16 classID)
{
    // MW-DEV chunk W3b phase B (research 19 3.4 step 2, D588; W3b-PLAN 4.2; PHASEB-PLAN 5.3; W2a's handoff section 10).  One attempt for one class: the
    // three core steps (Prepare, Append, Finish) in ONE call stack with no update, packet or item change between them; Prepare's objects are the plan's
    // (a local: dropping it deletes them; the module never loads or deletes one).  Branches on plan.refusal, never on its text.  Every transaction of ours
    // locks the character's row first (AppendCarriedRowLock) and is waited for.  Idempotent: the marker is set WHERE adopted_at = 0 and the pending rows
    // go by item, so a second run finds nothing.  Crash safe: before the commit every item is in the pending table only; after it, in the class
    // inventory's rows or a mail
    uint32 const startMS = getMSTime();
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
    ObjectGuid::LowType const identityID = links.LinksByClassID[classID].IdentityID;
    MWClassId const cls(MW_WORLD_MIDGARD, classID);
    std::string const className = GetROClassName(classID);
    uint32 const tick = WorldTick;

    // 1. Everything queued for the character written (one waited row lock), then 2. the marker and the pending rows with the validity test
    FlushCharacterWrites(guid);
    ROWOWAdoptableSet set;
    if (ReadAdoptableSet(guid, identityID, set) == false)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}: identity {}'s set can't be adopted: the carried-set cut's tables are missing", player->GetName(), guid,
            classID, className, identityID);
        return ROWOW_ADOPTION_STOPPED;
    }
    // 3. No marker (S1): wait (its making writes it with its first save).  Adopted already: the refill's gate
    if (set.HasMarker == false)
    {
        LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {}: identity {} has no carried-set marker yet: its adoption waits (tick {})", player->GetName(), guid, classID,
            className, identityID, tick);
        return ROWOW_ADOPTION_WAIT;
    }
    if (set.AdoptedAt != 0)
    {
        if (set.ClassID != classID)
            LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {}: identity {}'s set was adopted by class {} at {}: taken as adopted", player->GetName(), guid, classID,
                className, identityID, set.ClassID, set.AdoptedAt);
        links.AdoptedClassIDs.insert(classID);
        links.IsRefillPending = true;
        return ROWOW_ADOPTION_DONE;
    }

    // 4. The list, in the order the core's "first wins" (D2) wants: the bags at their bag places, then the backpack, then what is in the bags, then
    //    the rest (no home).  The home shape is filtered here, since the core ERRORs on a bad one and one ERROR stops the class: a bag place's item
    //    that is no INVTYPE_BAG, a bag's content whose bag is not listed as a bag or whose slot is past the bag's size, a place out of the ranges: no
    //    home (0, 0), listed all the same
    std::vector<MWClassInventoryAdoptItem> bagItems;
    std::vector<MWClassInventoryAdoptItem> backpackItems;
    std::vector<MWClassInventoryAdoptItem> contentItems;
    std::vector<MWClassInventoryAdoptItem> otherItems;
    std::map<uint8, std::pair<ObjectGuid::LowType, uint32>> bagByPlace; // Bag place 19-22: its bag's item guid and ContainerSlots
    uint32 leftOutCount = 0;
    uint32 noHomeCount = 0;
    for (ROWOWAdoptableRow const& row : set.Rows)
    {
        if (row.Problem.empty() == false)
        {
            LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {}: identity {}'s pending item {} (entry {}) at {}/{} {}: left out (it stays in the pending table; .ro "
                "carried list)", player->GetName(), guid, classID, className, identityID, row.Item, row.Entry, uint32(row.Bag), uint32(row.Slot), row.Problem);
            leftOutCount++;
            continue;
        }
        if (row.IsInEverQuestProfile == true)
            LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {}: identity {}'s pending item {} (entry {}) is also named by a pre-rewrite EverQuest profile row (not a "
                "place): adopted all the same", player->GetName(), guid, classID, className, identityID, row.Item, row.Entry);
        if (row.Bag == 255 && row.Slot >= INVENTORY_SLOT_BAG_START && row.Slot < INVENTORY_SLOT_BAG_END)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(row.Entry);
            MWClassInventoryAdoptItem item;
            item.itemGuid = row.Item;
            if (proto != nullptr && proto->InventoryType == INVTYPE_BAG)
            {
                item.slot = row.Slot;
                bagByPlace.emplace(row.Slot, std::make_pair(row.Item, proto->ContainerSlots)); // First wins, as the core's rule (D2; fix batch N1)
            }
            else
                noHomeCount++;
            bagItems.push_back(item);
            continue;
        }
        if (row.Bag == 255 && row.Slot >= INVENTORY_SLOT_ITEM_START && row.Slot < INVENTORY_SLOT_ITEM_END)
        {
            MWClassInventoryAdoptItem item;
            item.itemGuid = row.Item;
            item.slot = row.Slot;
            backpackItems.push_back(item);
            continue;
        }
        if (row.Bag >= INVENTORY_SLOT_BAG_START && row.Bag < INVENTORY_SLOT_BAG_END)
        {
            contentItems.push_back({ row.Item, ObjectGuid::LowType(row.Bag), row.Slot }); // The bag place for now: its bag's guid below
            continue;
        }
        otherItems.push_back({ row.Item, 0, 0 });
        noHomeCount++;
    }
    for (MWClassInventoryAdoptItem& item : contentItems)
    {
        auto bagIter = bagByPlace.find(uint8(item.bagGuid));
        if (bagIter == bagByPlace.end() || item.slot >= bagIter->second.second)
        {
            item.bagGuid = 0;
            item.slot = 0;
            noHomeCount++;
            continue;
        }
        item.bagGuid = bagIter->second.first;
    }
    std::vector<MWClassInventoryAdoptItem> items;
    for (std::vector<MWClassInventoryAdoptItem> const* part : { &bagItems, &backpackItems, &contentItems, &otherItems })
        items.insert(items.end(), part->begin(), part->end());
    uint32 const now = uint32(GameTime::GetGameTime().count());
    std::string const markerSql = Acore::StringFormat("UPDATE `mod_rowow_identity_carried_migration` SET `class_id` = {}, `adopted_at` = {} WHERE `identity` = {} AND "
        "`adopted_at` = 0", classID, now, identityID);

    // 5. Nothing valid to adopt (a new identity, a state 0 one with no set, or every row left out): the marker only.  No Prepare (an empty list is ERROR)
    if (items.empty() == true)
    {
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        player->AppendCarriedRowLock(trans);
        trans->Append(markerSql);
        if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
        {
            LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}: identity {}'s marker-only adoption did not commit: nothing changed (tried again)", player->GetName(),
                guid, classID, className, identityID);
            return ROWOW_ADOPTION_WAIT;
        }
        links.AdoptedClassIDs.insert(classID);
        links.IsRefillPending = true;
        LOG_INFO("module.ROWOW", "Adoption: {} ({}) identity {} class {} {}: mode marker-only, items 0, left out {}, {} ms (tick {})", player->GetName(), guid,
            identityID, classID, className, leftOutCount, getMSTimeDiff(startMS, getMSTime()), tick);
        return ROWOW_ADOPTION_DONE;
    }

    // 6. Prepare.  UNSAVED: the character is saved and Prepare asked again in this same call stack (its flush waits for that save), at most twice
    MWClassInventoryAdoptPlan plan;
    std::string refusal;
    bool isPrepared = player->PrepareAdoptClassInventoryItems(cls, items, plan, &refusal);
    for (uint8 saveCount = 0; isPrepared == false && plan.refusal == MW_ADOPT_UNSAVED && saveCount < 2; saveCount++)
    {
        LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {}: the adoption found rows not saved yet ({}): the character is saved and it is asked again", player->GetName(),
            guid, classID, className, refusal);
        player->SaveToDB(false, false);
        plan = MWClassInventoryAdoptPlan();
        refusal.clear();
        isPrepared = player->PrepareAdoptClassInventoryItems(cls, items, plan, &refusal);
    }
    if (isPrepared == false)
    {
        char const* const kindText = plan.refusal == MW_ADOPT_WAIT ? "WAIT" : (plan.refusal == MW_ADOPT_UNSAVED ? "UNSAVED" : "ERROR");
        LOG_INFO("module.ROWOW", "Adoption: {} ({}) identity {} class {} {}: not adopted ({}: {}), items {}, left out {}, {} ms (tick {})", player->GetName(), guid,
            identityID, classID, className, kindText, refusal, items.size(), leftOutCount, getMSTimeDiff(startMS, getMSTime()), tick);
        if (plan.refusal == MW_ADOPT_ERROR)
        {
            LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}: identity {}'s adoption was refused as an error ({}): nothing changed; not tried again this session",
                player->GetName(), guid, classID, className, identityID, refusal);
            return ROWOW_ADOPTION_STOPPED;
        }
        return ROWOW_ADOPTION_WAIT; // WAIT, or UNSAVED after two saves
    }

    // 7. One transaction: the row lock, the core's rows (and mails), the pending rows of the listed items, the marker.  Waited for
    std::string listedIDs;
    for (MWClassInventoryAdoptItem const& item : items)
        listedIDs += Acore::StringFormat("{}{}", listedIDs.empty() == true ? "" : ",", item.itemGuid);
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    player->AppendCarriedRowLock(trans);
    player->AppendAdoptClassInventoryItems(plan, trans);
    trans->Append("DELETE FROM `mod_rowow_identity_carried_pending` WHERE `identity` = {} AND `item` IN ({})", identityID, listedIDs);
    trans->Append(markerSql);
    if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
    {
        // 9. The plan goes with this call (its objects are deleted); nothing in memory changed
        LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}: identity {}'s adoption of {} items did not commit: nothing changed (tried again)", player->GetName(), guid,
            classID, className, identityID, items.size());
        return ROWOW_ADOPTION_WAIT;
    }

    // 8. Committed: memory follows
    MWClassInventoryAdoptMode const mode = plan.mode;
    uint32 const preparedAtMS = plan.preparedAtMS;
    uint32 homeCount = 0;
    uint32 movedCount = 0;
    uint32 mailedCount = 0;
    for (MWClassInventoryAdoptPlaced const& placed : plan.placed)
    {
        if (placed.outcome == MW_ADOPT_HOME)
            homeCount++;
        else if (placed.outcome == MW_ADOPT_MOVED)
            movedCount++;
        else
            mailedCount++;
    }
    player->FinishAdoptClassInventoryItems(plan);
    links.AdoptedClassIDs.insert(classID);
    links.IsRefillPending = true;
    // S13 (G24): the identity in use's legacy worn rows whose items just came into the selected inventory are put on
    if (identity.IdentityID == identityID && identity.Exists == true && identity.IsWorldEquipmentActivationPending == false &&
        identity.LegacyEquipmentRows.empty() == false && MigrateLegacyEquipmentRows(player, identity) == true)
    {
        links.IsWornMigrationPending = true; // MW-DEV4 chunk R8b-5 (design check S15): a legacy row moved into the world-1 set migrates next
        RebuildWornEquipment(player, identity);
        identity.IsEquipmentChanged = true;
        if (identity.IsInForm == true)
            RefreshROForm(player);
        else
            SendROStatusToClient(player); // MW-DEV chunk R7a (design check S4): the migrated worn rows count in the out-of-form status
    }
    // S8: a class closed by the roles or the alignment and in no slot (adopted by its rows): its inventory leaves now, as a closed class's does
    if (mode == MW_ADOPT_MODE_ROWS && IsROClassInSlot(player, classID) == false && player->HasClassMatrixAttributes() == true)
    {
        uint32 const closedReasons = player->GetClassClosedReasons(cls);
        if (closedReasons != 0 && (closedReasons & MW_CLASS_CLOSED_UNKNOWN) == 0 && (closedReasons & (MW_CLASS_CLOSED_ALIGNMENT | MW_CLASS_CLOSED_ROLE)) != 0)
        {
            uint32 key = 0;
            std::string mailRefusal;
            if (player->GetClassInventoryKey(cls, key) == false)
                LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed and its set was just adopted, but its key can't be told (two records of the class): "
                    "not mailed now (the core mails it at the next change)", player->GetName(), guid, classID, className);
            else if (player->MailClassEquipment(cls, key, nullptr, nullptr, &mailRefusal) == false)
                LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed and its set was just adopted, but the core did not mail it ({}): it mails it at the "
                    "next change", player->GetName(), guid, classID, className, mailRefusal);
            else
                LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed: its just adopted inventory was mailed by the core", player->GetName(), guid, classID,
                    className);
        }
    }
    // S10: the timing line
    LOG_INFO("module.ROWOW", "Adoption: {} ({}) identity {} class {} {}: mode {}, items {} (home {}, moved {}, mailed {}; no home asked {}), left out {}, {} ms (prepare at "
        "+{} ms; tick {})", player->GetName(), guid, identityID, classID, className, mode == MW_ADOPT_MODE_LOADED ? "LOADED" : (mode == MW_ADOPT_MODE_ROWS ? "ROWS" : "NONE"), items.size(),
        homeCount, movedCount, mailedCount, noHomeCount, leftOutCount, getMSTimeDiff(startMS, getMSTime()), preparedAtMS != 0 ? getMSTimeDiff(startMS, preparedAtMS) : 0,
        tick);
    return ROWOW_ADOPTION_DONE;
}

bool ROWOWMod::CanChangeJobOnClassLine(Player* player, ROWOWIdentity const& identity, uint16 jobID, bool fromAdoption) const
{
    // D45: a linked identity moves only to the next step of its class's line, the job of that step for the character's own gender (Bard or Dancer, Clown
    // or Gypsy).  One off its line (a GM's .ro job put it there) moves no further until a GM puts it back.  An unaligned identity: any job, as before.
    // MW-DEV chunk R1 (research 32 3.2, D1502, D1503; 15e K4): the step is the identity's ADULT job's (a Baby read as its adult job), and four moves:
    // - an adult to the next step's adult job (as before);
    // - a Baby to the next step's Baby job (pc_mapid2jobid of that job's class with JOBL_BABY, the gender's), when that step is not transcendent;
    // - an adult to the Baby job of its own step, only for an adoption (fromAdoption: PCAdoption alone passes it);
    // - a Baby to an adult job: never (a GM's .ro job excepted, logged by PCJobChange)
    if (identity.ClassID == 0)
        return true;
    std::vector<MWClassStage> const& stages = sMWClassMgr->GetClassStages(MWClassId(MW_WORLD_MIDGARD, identity.ClassID));
    if (stages.empty() == true)
        return true;
    ROWOWJob const* currentJob = GetJob(identity.JobID);
    ROWOWJob const* newJob = GetJob(jobID);
    if (currentJob == nullptr || newJob == nullptr)
        return false;
    int32 step = GetJobStepOnClassLine(stages, currentJob->NormalJobID);
    if (step < 0)
        return false;
    bool const isFemale = ROWOWGetOwnGender(player) == GENDER_FEMALE;
    bool const isMale = ROWOWGetOwnGender(player) == GENDER_MALE;
    auto getBabyJobID = [this, isMale](uint16 adultJobID) -> int32
    {
        int64 jobClass = PCJobIDToMapID(int32(adultJobID));
        int32 babyJobID = jobClass >= 0 ? PCMapIDToJobID(uint64(jobClass) | ROWOW_JOBL_BABY, isMale) : -1;
        return babyJobID >= 0 && GetJob(uint16(babyJobID)) != nullptr ? babyJobID : -1;
    };
    if (currentJob->IsBaby == false && newJob->IsBaby == true)
        return fromAdoption == true && int32(jobID) == getBabyJobID(identity.JobID);
    if (currentJob->IsBaby == true && newJob->IsBaby == false)
        return false;
    for (MWClassStage const& stage : stages)
    {
        if (int32(stage.Step) != step + 1)
            continue;
        uint16 const nextJobID = isFemale == true && stage.StageIdFemale != 0 ? stage.StageIdFemale : stage.StageId;
        if (currentJob->IsBaby == false)
            return nextJobID == jobID;
        ROWOWJob const* nextJob = GetJob(nextJobID);
        return nextJob != nullptr && nextJob->IsUpper == false && int32(jobID) == getBabyJobID(nextJobID);
    }
    return false; // The line's end
}


bool ROWOWMod::CanResetLevelOnClassLine(Player* /*player*/, ROWOWIdentity const& identity, int32 type) const
{
    // Rebirth (pc_resetlvl type 1, the Valkyrie's, after the change to High Novice) for a linked identity only at its line's High Novice step: the job is
    // High Novice and the line has it.  The other types (a level back to 1) are no job change
    if (identity.ClassID == 0 || type != 1)
        return true;
    std::vector<MWClassStage> const& stages = sMWClassMgr->GetClassStages(MWClassId(MW_WORLD_MIDGARD, identity.ClassID));
    return identity.JobID == ROWOW_JOB_NOVICE_HIGH && GetJobStepOnClassLine(stages, ROWOW_JOB_NOVICE_HIGH) >= 0;
}

std::string ROWOWMod::GetBabyLineEndText(Player* player, ROWOWIdentity const& identity) const
{
    // MW-DEV chunk R6 (research 15e V.5, D573): the sentence the adoption popup adds to "This can't be undone.", built here because the server knows the
    // line.  A Baby can never be reborn (the Valkyrie takes no Baby), and it can only become the Baby job of a step: so for a Baby its line ends at the
    // last step, from the start, whose job is not transcendent and has a Baby job (pc_mapid2jobid of its class with JOBL_BABY, as pc_adoption takes it,
    // and a job of the job table): a second job on a transcendent line, the Super Novice on its own, the Novice on the Gunslinger, Ninja, Star Gladiator
    // and Soul Linker lines (pre-renewal has no Baby TaeKwon, Gunslinger or Ninja).  The line is the linked class's; an unaligned identity, or one off its
    // line, is told every line its job is on (a first job's two), or, on more than two (the Novice's), only that it goes no further than a second job.
    // Reads the identity (the caller's, on the thread that may read it), the class registry and the job table (both frozen at startup): no lock
    bool isMale = ROWOWGetOwnGender(player) == GENDER_MALE;
    auto getStageName = [this, isMale](MWClassStage const& stage)
    {
        // The registry's name, but the gender's own job for a step that differs by gender ("Bard / Dancer"): the job table's
        if (stage.StageIdFemale == 0)
            return stage.Name;
        std::string name = GetJobDisplayName(isMale == true ? stage.StageId : stage.StageIdFemale);
        return name.empty() == false ? name : stage.Name;
    };
    auto getLineEndName = [this, isMale, &getStageName](std::vector<MWClassStage> const& stages)
    {
        // MW-DEV chunk R1: the walk is GetBabyLineEndStep's (research 32 D1501), shared with the adoption's refusal (D1504); the text is unchanged
        int32 const endStep = GetBabyLineEndStep(stages, isMale);
        auto stageIter = std::find_if(stages.begin(), stages.end(), [endStep](MWClassStage const& stage) { return int32(stage.Step) == endStep; });
        return endStep >= 0 && stageIter != stages.end() ? std::string(getStageName(*stageIter)) : std::string();
    };

    std::string const notReborn = "A Baby can never be reborn: ";
    if (identity.ClassID != 0)
    {
        std::vector<MWClassStage> const& stages = sMWClassMgr->GetClassStages(MWClassId(MW_WORLD_MIDGARD, identity.ClassID));
        std::string endName = GetJobStepOnClassLine(stages, GetNonBabyJobID(identity.JobID)) >= 0 ? getLineEndName(stages) : std::string();
        if (endName.empty() == false)
        {
            // The class's name, but the gender's own for a class whose last job differs by gender (a woman's "Clown / Gypsy" is her Gypsy line)
            std::string className = GetROClassName(identity.ClassID);
            for (MWClassStage const& stage : stages)
                if (stage.StageId == identity.ClassID && stage.StageIdFemale != 0)
                    className = getStageName(stage);
            return notReborn + "as a Baby your " + className + " line ends at " + endName + ".";
        }
    }
    std::string jobName;
    std::vector<std::string> endNames;
    for (uint16 classID : GetClassIDsOfJob(identity.JobID))
    {
        std::vector<MWClassStage> const& stages = sMWClassMgr->GetClassStages(MWClassId(MW_WORLD_MIDGARD, classID));
        int32 step = GetJobStepOnClassLine(stages, GetNonBabyJobID(identity.JobID));
        for (MWClassStage const& stage : stages)
            if (jobName.empty() == true && int32(stage.Step) == step)
                jobName = getStageName(stage);
        std::string endName = getLineEndName(stages);
        if (endName.empty() == false && std::find(endNames.begin(), endNames.end(), endName) == endNames.end())
            endNames.push_back(endName);
    }
    if (jobName.empty() == false && endNames.size() == 1)
        return notReborn + "as a Baby your " + jobName + " line ends at " + endNames[0] + ".";
    if (jobName.empty() == false && endNames.size() == 2)
        return notReborn + "as a Baby your " + jobName + " line ends at " + endNames[0] + " or " + endNames[1] + ".";
    return notReborn + "as a Baby you go no further than a second job.";
}

int32 ROWOWMod::GetBabyLineEndStep(std::vector<MWClassStage> const& stages, bool isMale) const
{
    // MW-DEV chunk R1 (research 32 D1501; R6's walk, moved here from GetBabyLineEndText): from step 0, each step's job of the gender made Baby
    // (pc_mapid2jobid of its class with JOBL_BABY, as pc_adoption takes it, and a job of the job table), until a transcendent step or one with no Baby
    // job: the last step reached, -1 for none.  The registry and the job table, frozen at startup: any thread
    int32 endStep = -1;
    for (uint32 step = 0; step < stages.size(); step++) // Steps run from 0 with none missing: at most one a row
    {
        auto stageIter = std::find_if(stages.begin(), stages.end(), [step](MWClassStage const& stage) { return stage.Step == step; });
        if (stageIter == stages.end())
            break;
        uint16 jobID = isMale == false && stageIter->StageIdFemale != 0 ? stageIter->StageIdFemale : stageIter->StageId;
        ROWOWJob const* job = GetJob(jobID);
        int64 jobClass = PCJobIDToMapID(int32(jobID));
        int32 babyJobID = jobClass >= 0 ? PCMapIDToJobID(uint64(jobClass) | ROWOW_JOBL_BABY, isMale) : -1;
        if (job == nullptr || job->IsUpper == true || babyJobID < 0 || GetJob(uint16(babyJobID)) == nullptr)
            break;
        endStep = int32(step);
    }
    return endStep;
}

bool ROWOWMod::IsBabyLineDeadEnd(Player* baby, ROWOWIdentity const& identity, std::string* className) const
{
    // MW-DEV chunk R1 (research 32 3.3, D1504; O-038's default: refuse): a linked identity at its line's Baby end (GetBabyLineEndStep) whose line has a
    // next step that is not transcendent: that step has no Baby job, so a Baby there could never go on.  Of the adoptable jobs (Novice to Thief, Super
    // Novice) only a Novice on the Gunslinger, Ninja, Star Gladiator or Soul Linker line.  An unlinked child is not refused here (placed later as its
    // adult job).  Reads the identity (the caller's thread), the registry and the job table: no lock
    if (identity.ClassID == 0)
        return false;
    std::vector<MWClassStage> const& stages = sMWClassMgr->GetClassStages(MWClassId(MW_WORLD_MIDGARD, identity.ClassID));
    if (stages.empty() == true)
        return false;
    bool const isMale = ROWOWGetOwnGender(baby) == GENDER_MALE;
    int32 step = GetJobStepOnClassLine(stages, GetNonBabyJobID(identity.JobID));
    if (step < 0 || step != GetBabyLineEndStep(stages, isMale))
        return false;
    for (MWClassStage const& stage : stages)
    {
        if (int32(stage.Step) != step + 1)
            continue;
        ROWOWJob const* nextJob = GetJob(isMale == false && stage.StageIdFemale != 0 ? stage.StageIdFemale : stage.StageId);
        if (nextJob == nullptr || nextJob->IsUpper == true)
            return false;
        if (className != nullptr)
            *className = GetROClassName(identity.ClassID);
        return true;
    }
    return false; // Already at the line's end (the Super Novice)
}

void ROWOWMod::ListIdentityPlacement(Player* player, std::vector<std::string>& lines)
{
    // GM .ro placement list (research 15e 4.4): every identity of the character (its save slots', its links', its placement rows'), with what its row and
    // its identity row say.  The world thread while the maps are idle; blocking reads
    if (IsEnabled == false || player == nullptr)
        return;
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
    ROWOWIdentity* identity = GetIdentity(player);
    ROWOWClassLinks* links = GetClassLinks(player);
    FlushCharacterWrites(guid); // R1's fix batch (R1-REVIEW S4): before the rows too (the pass's are queued commits)
    std::map<ObjectGuid::LowType, ROWOWPlacementRow> rows = ReadPlacementRows(guid);
    std::vector<ObjectGuid::LowType> identityIDs;
    auto addID = [&identityIDs](ObjectGuid::LowType identityID)
    {
        if (identityID != 0 && std::find(identityIDs.begin(), identityIDs.end(), identityID) == identityIDs.end())
            identityIDs.push_back(identityID);
    };
    // MW-DEV chunk R2 (R2-PLAN A12, R2-DESIGN-CHECK M1): the in-memory set (GetCharacterIdentitySet's parts: the save slots' IDs, the links, the identity in
    // use, the summaries) with the rows just read, in the order of before (slots, links, rows, in use), the summaries last.  The rows stay in: an identity
    // a GM unlinked before it was ever made is named by its row only.  MW-DEV chunk R3 (R3-PLAN P25): the save slots' IDs are the record's (read only)
    ROWOWIdentitySummaries const* summaries = GetIdentitySummaries(player);
    for (ObjectGuid::LowType recordedID : summaries->RecordedSlotIdentityIDs)
        addID(recordedID);
    for (auto const& linkPair : links->LinksByClassID)
        addID(linkPair.second.IdentityID);
    for (auto const& rowPair : rows)
        addID(rowPair.first);
    addID(identity->IdentityID);
    for (ObjectGuid::LowType identityID : GetCharacterIdentitySet(player))
        addID(identityID);
    std::map<ObjectGuid::LowType, ROWOWIdentityFacts> factsByID = ReadIdentityFacts(identityIDs);
    lines.push_back(Acore::StringFormat("{}'s Ragnarok identities ({}; roles and alignment {}):", player->GetName(), identityIDs.size(),
        player->HasClassMatrixAttributes() == true ? "set" : "not set"));
    for (ObjectGuid::LowType identityID : identityIDs)
    {
        ROWOWIdentityFacts facts;
        facts.JobID = ROWOW_JOB_NOVICE;
        if (identityID == identity->IdentityID && identity->Exists == true)
            IsInUseIdentityOpenForClass(player, *identity, *links, 0, nullptr, &facts);
        else if (auto factsIter = factsByID.find(identityID); factsIter != factsByID.end())
            facts = factsIter->second;
        int32 step = -1;
        uint16 memoClassID = 0;
        bool isMemoContradicted = false;
        GetIdentityClassLines(facts, step, memoClassID, isMemoContradicted);
        std::string slotText = "in no save";
        for (uint8 slotIndex = 0; slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
            if (summaries->RecordedSlotIdentityIDs[slotIndex] == identityID)
                slotText = Acore::StringFormat("save {}", slotIndex + 1);
        uint16 const linkClassID = GetIdentityClassID(player, identityID);
        auto rowIter = rows.find(identityID);
        std::string rowText = rowIter == rows.end() ? std::string("no placement row") : Acore::StringFormat("outcome {} ({}), class {}, \"{}\", by {}", uint32(rowIter->second.Outcome),
            GetPlacementOutcomeName(rowIter->second.Outcome), rowIter->second.ClassID, rowIter->second.Reason, rowIter->second.ChangedBy == 0 ? std::string("the pass") :
            Acore::StringFormat("GM account {}", rowIter->second.ChangedBy));
        lines.push_back(Acore::StringFormat("  {} ({}{}): {}, job {} {} base {} job {}, step {}, memo {}{}; {}; {}", identityID, slotText, identityID == identity->IdentityID ?
            ", in use" : "", facts.IsMade == true ? "made" : "not made", facts.JobID, GetROJobNameText(facts.JobID), facts.BaseLevel, facts.JobLevel, step, facts.AdvJobID,
            isMemoContradicted == true ? " (fits none of its lines)" : "", linkClassID != 0 ? Acore::StringFormat("linked to {} {}", linkClassID, GetROClassName(linkClassID)) :
            std::string("linked to no class"), rowText));
    }
}

namespace
{
    // GM .ro placement link, unlink and swap: what every one of them refuses (research 15e 4.4: the same guards as a change of the identity in use, and the class in
    // no slot).  Null when none
    char const* GetPlacementCommandBlockedText(Player* player, ROWOWIdentity const& identity, uint16 classID)
    {
        if (char const* blockedText = ROWOW->GetIdentityChangeBlockedText(player, identity))
            return blockedText;
        // R1's fix batch (R1-REVIEW S3): the core refuses a class record between the switch's two commits (SetClassProgress)
        if (player->IsClassSwitchPending() == true)
            return "A class switch is under way: try again once it has ended.";
        if (ROWOW->GetClassLinks(player)->IsIdentitySelectPending == true)
            return "The identity in use is about to change (a class switch just ended): try again in a moment.";
        if (classID != 0 && IsROClassInSlot(player, classID) == true)
            return "That class is in one of the character's slots (Primary, Secondary or Bonus).";
        return nullptr;
    }

    // MW-DEV chunk W3b phase B (W2.7a, G19, PHASEB-PLAN 7.2 and 7.3; S6 a/c, S7): the class side of a GM unlink or swap.  The class inventory is not
    // loaded; its rows are read strictly by the core (W2.7a ReadUnloadedClassInventoryRows: one bad row, two rows on one place included (S7), refuses the
    // class whole); the old identity's marker read again in this call stack (S6 c); refused while its own set still waits for adoption (S6 a: its
    // pending rows and these rows would mix).  Rows with no marker have nowhere to wait: refused.  Each row is turned into a pending row of the old
    // identity: (bag 0, slot s) -> (255, s); (bag B, slot s) -> (B's bag place 19-22, s); a row inside a bag that is not at a bag place refuses the whole
    // (never a row skipped: the INSERT set is the delete set).  The GM path on the world thread (W2a note 13).  Null when it may go on
    struct ROWOWClassRowsToPending
    {
        std::vector<MWClassInventoryRow> Rows;
        std::vector<ObjectGuid::LowType> ItemGUIDs;
        std::vector<std::array<uint32, 3>> PendingRows; // item, bag, slot
        bool HasMarker = false;
    };
    std::string ReadClassRowsToPending(Player* player, MWClassId cls, ObjectGuid::LowType identityID, ROWOWClassRowsToPending& out)
    {
        if (player->GetCarriedInventoryOfClass(cls) != MW_CARRIED_INVENTORY_COUNT)
            return "Its class inventory is loaded (the class left its slot only now): try again after the character's next login.";
        std::string refusal;
        if (player->ReadUnloadedClassInventoryRows(cls, out.Rows, &refusal) == false)
            return Acore::StringFormat("The core refused its class inventory's rows ({}): nothing changed.", refusal);
        ROWOWAdoptableSet set;
        if (ROWOW->ReadAdoptableSet(player->GetGUID().GetCounter(), identityID, set) == false)
            return "The carried-set cut's tables are missing: nothing changed.";
        out.HasMarker = set.HasMarker;
        // MW-DEV chunk RO-H1b (W3b-PHASEB-PROOF-W2b F-8): true also for an identity not made yet (it adopts only once made), for the unlink and the swap.
        // MW-DEV chunk RO-H1b fix batch (H1B-REVIEW N3): an adoption stopped this session (AdoptionStoppedClassIDs) waits for the next login
        if (set.HasMarker == true && set.AdoptedAt == 0 && set.Rows.empty() == false)
            return Acore::StringFormat("Identity {}'s Ragnarok bags are not adopted yet ({} pending rows): they are adopted after a login or the class's "
                "next switch once the identity is made (the Ragnarok page or the first arrival makes it); an adoption stopped this session waits for the next login; "
                "then try again.", identityID, set.Rows.size());
        if (out.Rows.empty() == false && set.HasMarker == false)
            return Acore::StringFormat("Identity {} has no carried-set marker, so its class's {} rows would have nowhere to wait: nothing changed.", identityID,
                out.Rows.size());
        std::map<ObjectGuid::LowType, uint8> bagPlaceByGUID;
        for (MWClassInventoryRow const& row : out.Rows)
            if (row.bagGuid == 0 && row.slot >= INVENTORY_SLOT_BAG_START && row.slot < INVENTORY_SLOT_BAG_END)
                bagPlaceByGUID[row.itemGuid] = row.slot;
        for (MWClassInventoryRow const& row : out.Rows)
        {
            uint32 bag = 255;
            if (row.bagGuid != 0)
            {
                auto placeIter = bagPlaceByGUID.find(row.bagGuid);
                if (placeIter == bagPlaceByGUID.end())
                    return Acore::StringFormat("Item {} is inside bag {}, which is not at a bag place: nothing changed.", row.itemGuid, row.bagGuid);
                bag = placeIter->second;
            }
            out.ItemGUIDs.push_back(row.itemGuid);
            out.PendingRows.push_back({ uint32(row.itemGuid), bag, uint32(row.slot) });
        }
        return std::string();
    }

    // Into the GM path's transaction, after the row lock: the rows above into the old identity's pending rows (a plain INSERT: a key clash fails the
    // commit), the class rows deleted by the core (W2.7a), and the marker back to "not adopted" (class_id 0, adopted_at 0)
    void AppendClassRowsToPending(Player* player, MWClassId cls, ObjectGuid::LowType identityID, ROWOWClassRowsToPending const& rowsToPending,
        CharacterDatabaseTransaction trans)
    {
        for (std::array<uint32, 3> const& pendingRow : rowsToPending.PendingRows)
            trans->Append("INSERT INTO `mod_rowow_identity_carried_pending` (`identity`, `item`, `bag`, `slot`) VALUES ({}, {}, {}, {})", identityID, pendingRow[0],
                pendingRow[1], pendingRow[2]);
        if (rowsToPending.ItemGUIDs.empty() == false)
            player->AppendDeleteUnloadedClassInventoryRows(cls, rowsToPending.ItemGUIDs, trans);
        if (rowsToPending.HasMarker == true)
            trans->Append("UPDATE `mod_rowow_identity_carried_migration` SET `class_id` = 0, `adopted_at` = 0 WHERE `identity` = {}", identityID);
    }
}

bool ROWOWMod::LinkIdentityPlacementByGM(Player* player, ObjectGuid::LowType identityID, uint16 classID, uint32 accountID, std::string& reply)
{
    // GM .ro placement link <identity> <class> (research 15e 4.4): a waiting identity of this character to a class with no link that it may hold
    // (IsIdentityEligibleForClass).  The link (source 4), the record and the row (outcome 8, changed_by the GM's account) in one transaction, waited for.
    // MW-DEV chunk W3b phase B (G17, G19): the committed link is an adoption trigger
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
    ROWOWIdentity* identity = GetIdentity(player);
    ROWOWClassLinks* links = GetClassLinks(player);
    MWClassId const cls(MW_WORLD_MIDGARD, classID);
    if (sMWClassMgr->GetClassInfo(cls) == nullptr)
    {
        reply = Acore::StringFormat("{} is not a Ragnarok class.", classID);
        return false;
    }
    if (char const* blockedText = GetPlacementCommandBlockedText(player, *identity, classID))
    {
        reply = blockedText;
        return false;
    }
    if (identityID == identity->IdentityID)
    {
        reply = "That identity is the one in use.";
        return false;
    }
    if (auto linkIter = links->LinksByClassID.find(classID); linkIter != links->LinksByClassID.end())
    {
        reply = Acore::StringFormat("{} has identity {} already (use swap).", GetROClassName(classID), linkIter->second.IdentityID);
        return false;
    }
    FlushCharacterWrites(guid); // (R1's fix batch, R1-REVIEW S4: before the rows too)
    std::map<ObjectGuid::LowType, ROWOWPlacementRow> rows = ReadPlacementRows(guid);
    // MW-DEV chunk R2 (R2-PLAN A12, R2-DESIGN-CHECK M1): the rows just read with the in-memory set (save slots' IDs, links, summaries, in use)
    std::vector<ObjectGuid::LowType> const ownIDs = GetCharacterIdentitySet(player);
    bool const isOwn = rows.count(identityID) != 0 || std::find(ownIDs.begin(), ownIDs.end(), identityID) != ownIDs.end();
    if (isOwn == false)
    {
        reply = Acore::StringFormat("Identity {} is none of {}'s (its save slots and placement rows).", identityID, player->GetName());
        return false;
    }
    std::map<ObjectGuid::LowType, ROWOWIdentityFacts> factsByID = ReadIdentityFacts({ identityID });
    auto factsIter = factsByID.find(identityID);
    if (factsIter == factsByID.end())
    {
        reply = Acore::StringFormat("Identity {} is not made.", identityID);
        return false;
    }
    ROWOWIdentityFacts const& facts = factsIter->second;
    if (IsIdentityEligibleForClass(player, *links, identityID, facts, classID) == false)
    {
        reply = Acore::StringFormat("Identity {} ({}) may not hold {}: it is linked already, or the class is not one of its lines (the Valkyrie's memo included), not offered, or "
            "closed by the roles or alignment.", identityID, GetROJobNameText(facts.JobID), GetROClassName(classID));
        return false;
    }
    int32 step = -1;
    uint16 memoClassID = 0;
    bool isMemoContradicted = false;
    GetIdentityClassLines(facts, step, memoClassID, isMemoContradicted);
    ROWOWPlacementRow row;
    row.IdentityID = identityID;
    row.Outcome = ROWOW_PLACEMENT_OUTCOME_GM_LINKED;
    row.ClassID = classID;
    row.JobID = facts.JobID;
    row.BaseLevel = facts.BaseLevel;
    row.JobLevel = facts.JobLevel;
    row.Step = step;
    row.AdvJobID = facts.AdvJobID;
    row.Reason = "linked by a GM";
    row.UpdatedAt = uint32(GameTime::GetGameTime().count());
    row.ChangedBy = accountID;
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    trans->Append("INSERT INTO `mod_rowow_class_identity` (`guid`, `class_id`, `identity`, `linked_at`, `source`) VALUES ({}, {}, {}, {}, {})", guid, classID, identityID,
        row.UpdatedAt, uint32(ROWOW_CLASS_LINK_SOURCE_PLACEMENT));
    uint8 const linkedLevel = uint8(std::clamp<uint32>(facts.BaseLevel, 1, 255));
    uint8 level = linkedLevel;
    uint32 xp = facts.BaseExp;
    bool const isRecordKept = KeepHigherClassRecord(player, classID, level, xp); // MW-DEV4 F1: a level is never lowered
    if (player->SetClassProgress(cls, level, xp, trans) == false) // (R1's fix batch, R1-REVIEW S3)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): GM account {}'s .ro placement link of identity {} to Ragnarok class {} {}: the core refused the class record, so nothing was committed",
            player->GetName(), guid, accountID, identityID, classID, GetROClassName(classID));
        reply = "The core refused the class record (see the server log): nothing changed.";
        return false;
    }
    AppendPlacementRow(trans, guid, row);
    if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
    {
        player->UndoClassProgress(cls); // MW-DEV chunk 10.10b
        LOG_ERROR("module.ROWOW", "{} ({}): GM account {}'s .ro placement link of identity {} to Ragnarok class {} {} did not commit: nothing changed", player->GetName(), guid,
            accountID, identityID, classID, GetROClassName(classID));
        reply = "The link did not commit: nothing changed.";
        return false;
    }
    ROWOWClassLink& link = links->LinksByClassID[classID];
    link.IdentityID = identityID;
    link.LinkedAt = row.UpdatedAt;
    link.Source = ROWOW_CLASS_LINK_SOURCE_PLACEMENT;
    MarkROProgression(player); // MW-DEV chunk 35-R1b (M8)
    MarkClassBook(player); // MW-DEV 68b (PLAN-68b S1): GM link
    links->RequestAdoption(classID); // MW-DEV chunk W3b phase B: an adoption trigger
    links->IsWornMigrationPending = true; // MW-DEV4 chunk R8b-5: the linked identity's old world-1 set migrates in session
    if (isRecordKept == true)
        LogKeptClassRecord(player, classID, identityID, linkedLevel, level, "by GM placement link");
    LOG_INFO("module.ROWOW", "{} ({}): GM account {}'s .ro placement link: identity {} ({} {}, base {} exp {}) is Ragnarok class {} {}'s (record level {}; outcome 8)",
        player->GetName(), guid, accountID, identityID, facts.JobID, GetROJobNameText(facts.JobID), facts.BaseLevel, facts.BaseExp, classID, GetROClassName(classID),
        uint32(level));
    reply = Acore::StringFormat("Identity {} ({}, base {}) is now {}'s {} (outcome 8).{}", identityID, GetROJobNameText(facts.JobID), facts.BaseLevel, player->GetName(),
        GetROClassName(classID), isRecordKept == true ? GetKeptClassRecordReplyText(linkedLevel, level) : std::string());
    return true;
}

bool ROWOWMod::UnlinkIdentityPlacementByGM(Player* player, uint16 classID, uint32 accountID, std::string& reply)
{
    // GM .ro placement unlink <class> (research 15e 4.4): the link row deleted (the new table only), the identity back to waiting (outcome 9: placed again at a
    // later login unless another identity is linked to the class first, R1-DESIGN-CHECK M4), the class's record left as it is (the identity's last values).
    // Its row is kept (the identity -> character index).  A mail of the class's closed sets still queued is dropped (R1-DESIGN-CHECK S6).
    // MW-DEV chunk W3b phase B (G19, PHASEB-PLAN 7.2; W2.2, W2.7a): the class's bags go back to the identity: its class inventory's rows become the
    // identity's pending rows, and its marker reads "not adopted", in the link's own transaction (the row lock first, waited for), so the next class it is
    // linked to adopts them (ReadClassRowsToPending's refusals first: nothing changes)
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
    ROWOWIdentity* identity = GetIdentity(player);
    ROWOWClassLinks* links = GetClassLinks(player);
    auto linkIter = links->LinksByClassID.find(classID);
    if (linkIter == links->LinksByClassID.end())
    {
        reply = Acore::StringFormat("{} has no identity linked.", GetROClassName(classID));
        return false;
    }
    ObjectGuid::LowType const identityID = linkIter->second.IdentityID;
    if (char const* blockedText = GetPlacementCommandBlockedText(player, *identity, classID))
    {
        reply = blockedText;
        return false;
    }
    if (identityID == identity->IdentityID)
    {
        reply = "Its identity is the one in use.";
        return false;
    }
    FlushCharacterWrites(guid);
    std::map<ObjectGuid::LowType, ROWOWIdentityFacts> factsByID = ReadIdentityFacts({ identityID });
    ROWOWIdentityFacts facts;
    facts.JobID = ROWOW_JOB_NOVICE;
    if (auto factsIter = factsByID.find(identityID); factsIter != factsByID.end())
        facts = factsIter->second;
    int32 step = -1;
    uint16 memoClassID = 0;
    bool isMemoContradicted = false;
    GetIdentityClassLines(facts, step, memoClassID, isMemoContradicted);
    ROWOWPlacementRow row;
    row.IdentityID = identityID;
    row.Outcome = ROWOW_PLACEMENT_OUTCOME_GM_UNLINKED;
    row.ClassID = 0;
    row.JobID = facts.JobID;
    row.BaseLevel = facts.IsMade == true ? facts.BaseLevel : 0;
    row.JobLevel = facts.IsMade == true ? facts.JobLevel : 0;
    row.Step = step;
    row.AdvJobID = facts.AdvJobID;
    row.Reason = Acore::StringFormat("unlinked from {} by a GM", GetROClassName(classID));
    row.UpdatedAt = uint32(GameTime::GetGameTime().count());
    row.ChangedBy = accountID;
    MWClassId const cls(MW_WORLD_MIDGARD, classID);
    ROWOWClassRowsToPending rowsToPending;
    if (std::string refusalText = ReadClassRowsToPending(player, cls, identityID, rowsToPending); refusalText.empty() == false)
    {
        LOG_INFO("module.ROWOW", "{} ({}): GM account {}'s .ro placement unlink of Ragnarok class {} {} (identity {}) refused: {}", player->GetName(), guid, accountID,
            classID, GetROClassName(classID), identityID, refusalText);
        reply = refusalText;
        return false;
    }
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    player->AppendCarriedRowLock(trans);
    trans->Append("DELETE FROM `mod_rowow_class_identity` WHERE `guid` = {} AND `class_id` = {} AND `identity` = {}", guid, classID, identityID);
    AppendPlacementRow(trans, guid, row);
    AppendClassRowsToPending(player, cls, identityID, rowsToPending, trans);
    if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): GM account {}'s .ro placement unlink of Ragnarok class {} {} (identity {}) did not commit: nothing changed", player->GetName(), guid,
            accountID, classID, GetROClassName(classID), identityID);
        reply = "The unlink did not commit: nothing changed.";
        return false;
    }
    links->LinksByClassID.erase(classID);
    MarkROProgression(player); // MW-DEV chunk 35-R1b (M8)
    MarkClassBook(player); // MW-DEV 68b (PLAN-68b S1): GM unlink
    links->ClosedClassIDsToMail.erase(classID);
    links->AdoptedClassIDs.erase(classID);
    links->AdoptionClassIDs.erase(classID);
    links->AdoptionRetryAtMS.erase(classID);
    links->AdoptionBackOffMS.erase(classID);
    LOG_INFO("module.ROWOW", "{} ({}): GM account {}'s .ro placement unlink: Ragnarok class {} {} has no identity now; identity {} ({}) waits (outcome 9); the record is left as it is; "
        "its class inventory's {} rows are its pending rows now (marker {})", player->GetName(), guid, accountID, classID, GetROClassName(classID), identityID,
        GetROJobNameText(facts.JobID), rowsToPending.PendingRows.size(), rowsToPending.HasMarker == true ? "not adopted" : "none");
    reply = Acore::StringFormat("{} is unlinked; identity {} ({}) waits (outcome 9). The next login places it again unless another identity is linked to a class it fits "
        "first: use .ro placement swap {} <identity> to choose who holds the class.", GetROClassName(classID), identityID, GetROJobNameText(facts.JobID), classID);
    return true;
}

bool ROWOWMod::SwapIdentityPlacementByGM(Player* player, uint16 classID, ObjectGuid::LowType identityID, uint32 accountID, std::string& reply)
{
    // GM .ro placement swap <class> <identity> (research 15e 4.4): the class's identity unlinked (outcome 9) and the given waiting identity linked (outcome
    // 8, source 4, the record from it) in ONE transaction, waited for; the guards of both.
    // MW-DEV chunk W3b phase B (G19, PHASEB-PLAN 7.3, Integrator I-4; W2.7a): the old identity's side exactly as unlink (its class rows become its pending
    // rows, its marker "not adopted") in the same transaction, the row lock first.  The new identity needs a marker not adopted yet (S1, S6 b); its set is
    // adopted after the commit by the normal adoption (a trigger: validity test and translation included), never written here (the core's Prepare in
    // ROWS reads the class rows, which the old side still holds inside this transaction)
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
    ROWOWIdentity* identity = GetIdentity(player);
    ROWOWClassLinks* links = GetClassLinks(player);
    MWClassId const cls(MW_WORLD_MIDGARD, classID);
    auto linkIter = links->LinksByClassID.find(classID);
    if (linkIter == links->LinksByClassID.end())
    {
        reply = Acore::StringFormat("{} has no identity linked (use link).", GetROClassName(classID));
        return false;
    }
    ObjectGuid::LowType const oldIdentityID = linkIter->second.IdentityID;
    if (char const* blockedText = GetPlacementCommandBlockedText(player, *identity, classID))
    {
        reply = blockedText;
        return false;
    }
    if (oldIdentityID == identity->IdentityID || identityID == identity->IdentityID)
    {
        reply = "One of the two identities is the one in use.";
        return false;
    }
    if (oldIdentityID == identityID)
    {
        reply = "That identity holds the class already.";
        return false;
    }
    FlushCharacterWrites(guid); // (R1's fix batch, R1-REVIEW S4: before the rows too)
    std::map<ObjectGuid::LowType, ROWOWPlacementRow> rows = ReadPlacementRows(guid);
    // MW-DEV chunk R2 (R2-PLAN A12, R2-DESIGN-CHECK M1): the rows just read with the in-memory set (save slots' IDs, links, summaries, in use)
    std::vector<ObjectGuid::LowType> const ownIDs = GetCharacterIdentitySet(player);
    bool const isOwn = rows.count(identityID) != 0 || std::find(ownIDs.begin(), ownIDs.end(), identityID) != ownIDs.end();
    if (isOwn == false)
    {
        reply = Acore::StringFormat("Identity {} is none of {}'s (its save slots and placement rows).", identityID, player->GetName());
        return false;
    }
    std::map<ObjectGuid::LowType, ROWOWIdentityFacts> factsByID = ReadIdentityFacts({ identityID, oldIdentityID });
    auto factsIter = factsByID.find(identityID);
    if (factsIter == factsByID.end())
    {
        reply = Acore::StringFormat("Identity {} is not made.", identityID);
        return false;
    }
    ROWOWIdentityFacts const& facts = factsIter->second;
    if (IsIdentityEligibleForClass(player, *links, identityID, facts, classID) == false)
    {
        reply = Acore::StringFormat("Identity {} ({}) may not hold {}: it is linked already, or the class is not one of its lines (the Valkyrie's memo included), not offered, or "
            "closed by the roles or alignment.", identityID, GetROJobNameText(facts.JobID), GetROClassName(classID));
        return false;
    }
    ROWOWIdentityFacts oldFacts;
    oldFacts.JobID = ROWOW_JOB_NOVICE;
    if (auto oldFactsIter = factsByID.find(oldIdentityID); oldFactsIter != factsByID.end())
        oldFacts = oldFactsIter->second;
    uint32 const now = uint32(GameTime::GetGameTime().count());
    int32 step = -1;
    uint16 memoClassID = 0;
    bool isMemoContradicted = false;
    ROWOWPlacementRow oldRow;
    GetIdentityClassLines(oldFacts, step, memoClassID, isMemoContradicted);
    oldRow.IdentityID = oldIdentityID;
    oldRow.Outcome = ROWOW_PLACEMENT_OUTCOME_GM_UNLINKED;
    oldRow.ClassID = 0;
    oldRow.JobID = oldFacts.JobID;
    oldRow.BaseLevel = oldFacts.IsMade == true ? oldFacts.BaseLevel : 0;
    oldRow.JobLevel = oldFacts.IsMade == true ? oldFacts.JobLevel : 0;
    oldRow.Step = step;
    oldRow.AdvJobID = oldFacts.AdvJobID;
    oldRow.Reason = Acore::StringFormat("unlinked from {} by a GM's swap", GetROClassName(classID));
    oldRow.UpdatedAt = now;
    oldRow.ChangedBy = accountID;
    ROWOWAdoptableSet newSet;
    bool const newSetRead = ReadAdoptableSet(guid, identityID, newSet);
    if (newSetRead == false || newSet.HasMarker == false || newSet.AdoptedAt != 0)
    {
        // MW-DEV chunk W3b phase B fix batch (review N2): a false read means the cut's tables are missing
        reply = newSetRead == false ? Acore::StringFormat("The carried-set cut's tables are missing: identity {}'s set can't be read, so nothing changed.", identityID) :
            newSet.HasMarker == false ? Acore::StringFormat("Identity {} has no carried-set marker (it waits for the next start's cut): nothing changed.", identityID) :
            Acore::StringFormat("Identity {}'s set reads as adopted by class {} already: nothing changed.", identityID, newSet.ClassID);
        return false;
    }
    ROWOWClassRowsToPending rowsToPending;
    if (std::string refusalText = ReadClassRowsToPending(player, cls, oldIdentityID, rowsToPending); refusalText.empty() == false)
    {
        LOG_INFO("module.ROWOW", "{} ({}): GM account {}'s .ro placement swap of Ragnarok class {} {} (identity {} for {}) refused: {}", player->GetName(), guid, accountID,
            classID, GetROClassName(classID), identityID, oldIdentityID, refusalText);
        reply = refusalText;
        return false;
    }
    ROWOWPlacementRow row;
    GetIdentityClassLines(facts, step, memoClassID, isMemoContradicted);
    row.IdentityID = identityID;
    row.Outcome = ROWOW_PLACEMENT_OUTCOME_GM_LINKED;
    row.ClassID = classID;
    row.JobID = facts.JobID;
    row.BaseLevel = facts.BaseLevel;
    row.JobLevel = facts.JobLevel;
    row.Step = step;
    row.AdvJobID = facts.AdvJobID;
    row.Reason = "linked by a GM's swap";
    row.UpdatedAt = now;
    row.ChangedBy = accountID;
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    player->AppendCarriedRowLock(trans);
    trans->Append("DELETE FROM `mod_rowow_class_identity` WHERE `guid` = {} AND `class_id` = {} AND `identity` = {}", guid, classID, oldIdentityID);
    trans->Append("INSERT INTO `mod_rowow_class_identity` (`guid`, `class_id`, `identity`, `linked_at`, `source`) VALUES ({}, {}, {}, {}, {})", guid, classID, identityID, now,
        uint32(ROWOW_CLASS_LINK_SOURCE_PLACEMENT));
    // MW-DEV4 F1: a level is never lowered.  Only the class's record is written: the identity swapped out goes to no class (outcome 9, class 0), and
    // its own next link (LinkClassIdentity, the fill, a GM link) keeps a higher record by this same rule
    uint8 const linkedLevel = uint8(std::clamp<uint32>(facts.BaseLevel, 1, 255));
    uint8 level = linkedLevel;
    uint32 xp = facts.BaseExp;
    bool const isRecordKept = KeepHigherClassRecord(player, classID, level, xp);
    if (player->SetClassProgress(cls, level, xp, trans) == false) // (R1's fix batch, R1-REVIEW S3)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): GM account {}'s .ro placement swap of Ragnarok class {} {} (identity {} for {}): the core refused the class record, so nothing was "
            "committed", player->GetName(), guid, accountID, classID, GetROClassName(classID), identityID, oldIdentityID);
        reply = "The core refused the class record (see the server log): nothing changed.";
        return false;
    }
    AppendPlacementRow(trans, guid, oldRow);
    AppendPlacementRow(trans, guid, row);
    AppendClassRowsToPending(player, cls, oldIdentityID, rowsToPending, trans);
    if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
    {
        player->UndoClassProgress(cls); // MW-DEV chunk 10.10b
        LOG_ERROR("module.ROWOW", "{} ({}): GM account {}'s .ro placement swap of Ragnarok class {} {} (identity {} for {}) did not commit: nothing changed", player->GetName(),
            guid, accountID, classID, GetROClassName(classID), identityID, oldIdentityID);
        reply = "The swap did not commit: nothing changed.";
        return false;
    }
    ROWOWClassLink& link = links->LinksByClassID[classID];
    link.IdentityID = identityID;
    link.LinkedAt = now;
    link.Source = ROWOW_CLASS_LINK_SOURCE_PLACEMENT;
    MarkROProgression(player); // MW-DEV chunk 35-R1b (M8)
    MarkClassBook(player); // MW-DEV 68b (PLAN-68b S1): GM swap
    links->ClosedClassIDsToMail.erase(classID);
    links->AdoptedClassIDs.erase(classID);
    links->RequestAdoption(classID); // The new identity's set is adopted by the session update (ROWS: the class is in no slot)
    if (isRecordKept == true)
        LogKeptClassRecord(player, classID, identityID, linkedLevel, level, "by GM placement swap");
    LOG_INFO("module.ROWOW", "{} ({}): GM account {}'s .ro placement swap: Ragnarok class {} {} is identity {}'s ({} {}, base {} exp {}; outcome 8) in place of identity {} (outcome 9; "
        "its class inventory's {} rows are its pending rows now); the new identity's set is adopted next", player->GetName(), guid, accountID, classID,
        GetROClassName(classID), identityID, facts.JobID, GetROJobNameText(facts.JobID), facts.BaseLevel, facts.BaseExp, oldIdentityID, rowsToPending.PendingRows.size());
    reply = Acore::StringFormat("{}'s {} is now identity {} ({}, base {}; outcome 8); identity {} waits (outcome 9).{}", player->GetName(), GetROClassName(classID), identityID,
        GetROJobNameText(facts.JobID), facts.BaseLevel, oldIdentityID, isRecordKept == true ? GetKeptClassRecordReplyText(linkedLevel, level) : std::string());
    return true;
}

// The player's session update, once a world tick on the world thread while the maps are idle: the identity in use after a class switch, the check of a
// linked identity's record after a load, a report the core could not take (UpdateClassIdentity)
class ROWOW_ClassSessionScript : public SessionScript
{
public:
    ROWOW_ClassSessionScript() : SessionScript("ROWOW_ClassSessionScript", { SESSIONHOOK_ON_UPDATE }) {}

    void OnSessionUpdate(WorldSession* session, uint32 /*diff*/) override
    {
        if (ROWOW->IsEnabled == false || session == nullptr)
            return;
        if (Player* player = session->GetPlayer())
            ROWOW->UpdateClassIdentity(player);
    }
};

void AddROWOWClassScripts()
{
    new ROWOW_ClassSessionScript();
}
