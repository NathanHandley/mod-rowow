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
#include "Log.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "Player.h"
#include "QueryResult.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "WorldSession.h"

#include "ROWOW.h"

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
// - The fill (RunClassIdentityFill, every login): an identity whose job is on ONE line only is linked to that line's class, held; one on several lines
//   (Novice, a first job, High Novice, TaeKwon) or a Baby job stays unaligned.  It changes no slot and writes no old table.
// - Taking a class (OnClassActivated): its link, else an unaligned identity on its line adopted (the highest base level), else a new identity ID (Q7:
//   no limit of three; the identity is made as any other, on the Ragnarok page or at the first arrival in Midgard).  The identity in use becomes the
//   class's at the player's next update out of the form (UseClassIdentity, the save slot change's steps); while a Ragnarok class is active the page's
//   slot choice is refused.  Nothing is taken away when the class leaves its slot: the identity stays linked and stored.
// - The job-line rule (D45): a linked identity changes job only to the next step of its class's line (the gender's job of that step); a rebirth only at
//   the line's High Novice step.  "That path is not compatible with your journey."  A GM's .ro job is not held to it (logged).  An unaligned identity
//   changes jobs as before.
// - D367: a Ragnarok class owns no spell or skill line of the character's tables (its skills are its identity's temporary spells, learned only in the
//   form).  D368: no comparable equipment groups (its gear is the identity's world equipment set).  D369: no carried class inventory.  The travel spells
//   are character-wide.  CanBePrimary stays false (chunk 10.10).
//
// Threads.  Startup: RegisterClassHandler runs once in OnAfterConfigLoad (not on a reload), before BuildClassOwnership; the handler object holds no data,
// its lookups read the core's registry (frozen at startup) or answer constants, so any thread may call them.  Per player: ROWOWClassLinks (the links)
// and ROWOWIdentity hang on player->CustomData and are read and written only on the player's own thread: the login (world thread, the player in no
// map), the class switch engine's calls (the player's map thread), the player's update (its map thread), the RO commands and NPC script runs that
// change its identity (the world thread with the maps idle, or its map thread); GM .mwclass info reads them on the world thread while the maps are idle;
// what a load, a report or a switch left pending is done by the player's session update on the world thread while the maps are idle (OnSessionUpdate:
// the identity in use changes there, as the page's save slot change does, so no other player's map thread can be reading it then).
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

    // Every Ragnarok class whose line holds the job.  Registry rows, frozen at startup: any thread, no lock
    std::vector<uint16> GetClassIDsOfJob(uint16 jobID)
    {
        std::vector<uint16> classIDs;
        for (MWClassId const& cls : sMWClassMgr->GetClassIds())
            if (cls.world == MW_WORLD_MIDGARD && GetJobStepOnClassLine(sMWClassMgr->GetClassStages(cls), jobID) >= 0)
                classIDs.push_back(cls.id);
        return classIDs;
    }

    std::string GetROClassName(uint16 classID)
    {
        return sMWClassMgr->GetClassName(MWClassId(MW_WORLD_MIDGARD, classID));
    }

    class ROWOWGameFormHandler : public MWGameFormHandler
    {
    public:
        char const* GetName() const override { return "mod-rowow (the Ragnarok Online form)"; }

        bool WantsGameForm(Player* player, uint32 mapId) const override
        {
            return player != nullptr && ROWOW->IsEnabled == true && ROWOW->IsROMap(mapId) == true;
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

        // Inside the switch, after its transactions (the player's map thread): the link in its own transaction; the identity in use follows at the
        // player's next update, after the switch ended (UpdateClassIdentity)
        void OnClassActivated(Player* player, uint8 slot, MWClassId cls, bool /*firstTime*/) override
        {
            if (ROWOW->IsEnabled == false || cls.world != MW_WORLD_MIDGARD)
                return;
            ROWOW->LinkClassIdentity(player, *ROWOW->GetIdentity(player), cls.id, slot == MW_CLASS_SLOT_PRIMARY ? "taken as the Primary" : "taken as the Secondary");
            ROWOW->GetClassLinks(player)->IsIdentitySelectPending = true;
        }

        // Nothing is taken away: the identity stays linked and stored (research 15 section 3.4)
        void OnClassDeactivated(Player* /*player*/, uint8 /*slot*/, MWClassId /*cls*/) override { }

        bool CanSwitch(Player* player, uint8 slot, MWClassId /*from*/, MWClassId to, MWClassSwitchRequest const& /*request*/, std::string& reason) const override
        {
            return ROWOW->CanSwitchROClass(player, slot, to.world == MW_WORLD_MIDGARD ? to.id : 0, reason);
        }

        // However it ended, the identity in use is looked at again (a class that left: back to the save slot's identity)
        void OnClassSwitchEnded(Player* player, uint8 /*outcome*/) override
        {
            if (ROWOW->IsEnabled == true)
                ROWOW->GetClassLinks(player)->IsIdentitySelectPending = true;
        }

        bool OwnsClassProgress(uint16 /*classId*/) const override { return true; }

        bool SetClassLevelByCore(Player* player, MWClassId cls, uint8 level, std::string* refusal) override
        {
            return ROWOW->SetClassLevelFromCore(player, cls.id, level, refusal);
        }

        uint32 GetEquipmentGroupMask(uint16 /*classId*/) const override { return 0; }     // D368
        bool UsesClassInventory(uint16 /*classId*/) const override { return false; }        // D369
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
        int32 inUseSlot = -1;
        for (uint8 slotIndex = 0; slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
            if (ROWOW->IsIdentitySlotInUse(*identity, slotIndex) == true)
                inUseSlot = slotIndex + 1;
        ROWOWJob const* job = ROWOW->GetJob(identity->JobID);
        // (No word of the regressions' filter, "slot|dormant|level|roles", is in these lines: their cinfo keeps the lines that name one)
        lines.push_back(Acore::StringFormat("Ragnarok identity in use: {} ({}), {}, job {} {}, base {} exp {}, job lv {}; {}; the page's save picked {}", identity->IdentityID,
            inUseSlot > 0 ? Acore::StringFormat("save {}", inUseSlot) : std::string("in none of the three saves"), identity->Exists == true ? "made" : "not made yet", identity->JobID,
            job != nullptr ? job->Name : "?", identity->BaseLevel, identity->BaseExp, identity->JobLevel, identity->ClassID != 0 ?
            Acore::StringFormat("linked to class {} {}", identity->ClassID, GetROClassName(identity->ClassID)) : std::string("unaligned"), uint32(identity->Slot)));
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
            std::string placeText = "in none of the three saves";
            for (uint8 slotIndex = 0; slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
                if (identity->Slots[slotIndex].IdentityID == link.IdentityID)
                    placeText = Acore::StringFormat("save {}", slotIndex + 1);
            lines.push_back(Acore::StringFormat("Ragnarok class {} {}: {} / identity {} ({}, {}, {}) job {} base {} exp {}: {}; linked by {} at {}", classID,
                GetROClassName(classID), recordText, link.IdentityID, isInUse == true ? "in use" : "held", placeText, isInUse == true && hasValues == true ? "memory" :
                (hasValues == true ? "its row" : "no row"), jobID, baseLevel, baseExp, compareText, link.Source == ROWOW_CLASS_LINK_SOURCE_FILL ? "the fill" :
                (link.Source == ROWOW_CLASS_LINK_SOURCE_NEW ? "a class taken new" : "a class taken (adopted)"), link.LinkedAt));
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

ROWOWClassLinks* ROWOWMod::GetClassLinks(Player* player)
{
    ROWOWClassLinks* links = player->CustomData.GetDefault<ROWOWClassLinks>(ClassLinksKey);
    if (links->IsLoaded == true)
        return links;
    links->IsLoaded = true;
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

bool ROWOWMod::IsIdentitySlotInUse(ROWOWIdentity const& identity, uint8 slotIndex) const
{
    // A save slot's identity is the one in use; with a class's identity in no save slot in use, none is (before chunk 10.3: the slot picked)
    return slotIndex < ROWOW_IDENTITY_SLOT_COUNT && identity.Slots[slotIndex].IdentityID != 0 && identity.Slots[slotIndex].IdentityID == identity.IdentityID;
}

void ROWOWMod::SelectActiveClassIdentityAtLoad(Player* player, ROWOWIdentity& identity)
{
    // GetIdentity's, between the save slots' load and the identity's: with a Ragnarok class active, its identity is the one loaded, so a login on a Ragnarok
    // map enters the form as the class's.  An active class with no link (a crash between the switch's commit and its handler's) is linked here, during the
    // login only (the world thread, the player in no map): never from a lazy load on another thread
    if (IsEnabled == false)
        return;
    uint16 classID = GetActiveROClassID(player);
    if (classID == 0)
        return;
    ROWOWClassLinks* links = GetClassLinks(player);
    ObjectGuid::LowType identityID = 0;
    if (auto linkIter = links->LinksByClassID.find(classID); linkIter != links->LinksByClassID.end())
        identityID = linkIter->second.IdentityID;
    else if (player->GetSession() != nullptr && player->GetSession()->PlayerLoading() == true && player->IsProfileSwapReloading() == false)
        identityID = LinkClassIdentity(player, identity, classID, "the login's repair: active with no identity");
    if (identityID == 0 || identityID == identity.IdentityID)
        return;
    identity.IdentityID = identityID;
    for (uint8 slotIndex = 0; slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
        if (identity.Slots[slotIndex].IdentityID == identityID)
            identity.Slot = slotIndex + 1;
    LOG_INFO("module.ROWOW", "{} ({}): its Ragnarok class {} {} is active, so its identity {} is the one in use ({})", player->GetName(), player->GetGUID().GetCounter(),
        classID, GetROClassName(classID), identityID, IsIdentitySlotInUse(identity, identity.Slot - 1) == true ? Acore::StringFormat("save slot {}", uint32(identity.Slot)) :
        std::string("in no save slot"));
}

ObjectGuid::LowType ROWOWMod::LinkClassIdentity(Player* player, ROWOWIdentity& identity, uint16 classID, char const* why)
{
    // A class taken (research 15 section 3.4): its link if it has one; else an unaligned identity of the character whose job is on the class's line (the
    // highest base level: D50), adopted; else a new identity ID (Q7: no limit of three), the identity made as any other (the Ragnarok page, or the first
    // arrival in Midgard).  The link and the record in one transaction of their own, waited for (the player's own thread).  0 when it could not be done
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

    ObjectGuid::LowType adoptedID = 0;
    uint32 adoptedLevel = 0;
    uint16 adoptedJobID = 0;
    for (uint8 slotIndex = 0; slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
    {
        ROWOWIdentitySlot const& identitySlot = identity.Slots[slotIndex];
        if (identitySlot.IdentityID == 0)
            continue;
        // The identity in use, once loaded, is read from memory (the slot list's line of it may be older)
        bool isLoadedInUse = identity.Exists == true && identitySlot.IdentityID == identity.IdentityID;
        bool exists = isLoadedInUse == true || identitySlot.Exists == true;
        uint16 jobID = isLoadedInUse == true ? identity.JobID : identitySlot.JobID;
        uint32 baseLevel = isLoadedInUse == true ? identity.BaseLevel : identitySlot.BaseLevel;
        if (exists == false || GetIdentityClassID(player, identitySlot.IdentityID) != 0)
            continue;
        ROWOWJob const* job = GetJob(jobID);
        if (job == nullptr || job->IsBaby == true || GetJobStepOnClassLine(stages, jobID) < 0)
            continue;
        if (adoptedID == 0 || baseLevel > adoptedLevel)
        {
            adoptedID = identitySlot.IdentityID;
            adoptedLevel = baseLevel;
            adoptedJobID = jobID;
        }
    }

    ObjectGuid::LowType identityID = 0;
    uint8 source = 0;
    uint8 level = 1;
    uint32 xp = 0;
    if (adoptedID != 0)
    {
        identityID = adoptedID;
        source = ROWOW_CLASS_LINK_SOURCE_ADOPTED;
        if (identity.Exists == true && adoptedID == identity.IdentityID)
        {
            level = uint8(std::clamp<uint32>(identity.BaseLevel, 1, 255));
            xp = identity.BaseExp;
        }
        else if (QueryResult result = CharacterDatabase.Query("SELECT `base_level`, `base_exp` FROM `mod_rowow_identity` WHERE `guid` = {}", adoptedID))
        {
            level = std::max<uint8>(1, result->Fetch()[0].Get<uint8>());
            xp = result->Fetch()[1].Get<uint32>();
        }
    }
    else
    {
        identityID = ++LastIdentityID;
        source = ROWOW_CLASS_LINK_SOURCE_NEW;
    }

    uint32 linkedAt = uint32(GameTime::GetGameTime().count());
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    trans->Append("INSERT INTO `mod_rowow_class_identity` (`guid`, `class_id`, `identity`, `linked_at`, `source`) VALUES ({}, {}, {}, {}, {})",
        player->GetGUID().GetCounter(), classID, identityID, linkedAt, source);
    player->SetClassProgress(cls, level, xp, trans);
    if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): the link of Ragnarok class {} {} to identity {} did not commit, so the class has no identity yet ({}; the next login tries again)",
            player->GetName(), player->GetGUID().GetCounter(), classID, GetROClassName(classID), identityID, why);
        return 0;
    }
    ROWOWClassLink& link = links->LinksByClassID[classID];
    link.IdentityID = identityID;
    link.LinkedAt = linkedAt;
    link.Source = source;
    if (identity.IdentityID == identityID)
        identity.ClassID = classID;
    ROWOWJob const* adoptedJob = GetJob(adoptedJobID);
    LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} {}: linked to {} identity {} (record level {} xp {})", player->GetName(), player->GetGUID().GetCounter(), classID,
        GetROClassName(classID), why, source == ROWOW_CLASS_LINK_SOURCE_ADOPTED ? Acore::StringFormat("its unaligned {}", adoptedJob != nullptr ? adoptedJob->Name : "?") :
        std::string("a new"), identityID, uint32(level), xp);
    return identityID;
}

void ROWOWMod::RunClassIdentityFill(Player* player)
{
    // Research 15 section 3.3, at every login (OnPlayerLogin, the world thread, the identity loaded by the arrival): each identity of the save slots with
    // no link whose job is on ONE class's line is linked to that class, held (no slot changes); one on several lines, or a Baby job, stays unaligned (D50:
    // the player chooses at the migration).  Two that would take one class: the higher base level does (the other stays unaligned; nothing is deleted).
    // The identity in use is read from memory (a form may be on: the form's own values), the others from their rows.  Each link with its record in one
    // transaction of its own, committed before the login goes on.  Re-runnable: a linked identity is never looked at again
    if (IsEnabled == false || player->GetClassSet().loaded == false)
        return;
    ROWOWIdentity* identity = GetIdentity(player);
    ROWOWClassLinks* links = GetClassLinks(player);

    struct Candidate
    {
        ObjectGuid::LowType IdentityID = 0;
        uint8 Slot = 0;
        uint16 JobID = 0;
        uint32 BaseLevel = 0;
        uint32 BaseExp = 0;
        uint32 HP = 0;
    };
    std::vector<Candidate> candidates;
    std::string storedIDs;
    for (uint8 slotIndex = 0; slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
    {
        ROWOWIdentitySlot const& identitySlot = identity->Slots[slotIndex];
        if (identitySlot.IdentityID == 0 || GetIdentityClassID(player, identitySlot.IdentityID) != 0)
            continue;
        Candidate candidate;
        candidate.IdentityID = identitySlot.IdentityID;
        candidate.Slot = slotIndex + 1;
        if (identitySlot.IdentityID == identity->IdentityID)
        {
            if (identity->Exists == false)
                continue;
            candidate.JobID = identity->JobID;
            candidate.BaseLevel = identity->BaseLevel;
            candidate.BaseExp = identity->BaseExp;
            candidate.HP = identity->HP;
        }
        else
        {
            if (identitySlot.Exists == false)
                continue;
            storedIDs += Acore::StringFormat("{}{}", storedIDs.empty() == true ? "" : ",", identitySlot.IdentityID);
        }
        candidates.push_back(candidate);
    }
    if (storedIDs.empty() == false)
    {
        if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `job`, `base_level`, `base_exp`, `hp` FROM `mod_rowow_identity` WHERE `guid` IN ({})", storedIDs))
        {
            do
            {
                Field* fields = result->Fetch();
                for (Candidate& candidate : candidates)
                {
                    if (candidate.IdentityID != fields[0].Get<uint32>())
                        continue;
                    candidate.JobID = fields[1].Get<uint16>();
                    candidate.BaseLevel = fields[2].Get<uint8>();
                    candidate.BaseExp = fields[3].Get<uint32>();
                    candidate.HP = fields[4].Get<uint32>();
                }
            } while (result->NextRow());
        }
    }
    if (candidates.empty() == true)
        return;

    // Which class each would take; the higher base level of two for one class
    std::map<uint16, Candidate> chosenByClassID;
    for (Candidate const& candidate : candidates)
    {
        ROWOWJob const* job = GetJob(candidate.JobID);
        std::vector<uint16> classIDs = job != nullptr && job->IsBaby == false ? GetClassIDsOfJob(candidate.JobID) : std::vector<uint16>();
        std::string reason;
        if (job == nullptr)
            reason = "its job has no row in the job table";
        else if (job->IsBaby == true)
            reason = "a Baby job (D46)";
        else if (classIDs.size() != 1)
            reason = Acore::StringFormat("its job is on {} classes' lines", classIDs.size());
        else if (links->LinksByClassID.count(classIDs[0]) != 0)
            reason = Acore::StringFormat("class {} {} has identity {} already", classIDs[0], GetROClassName(classIDs[0]), links->LinksByClassID[classIDs[0]].IdentityID);
        if (reason.empty() == false)
        {
            LOG_INFO("module.ROWOW", "{} ({}): the class fill leaves identity {} (save slot {}, job {} {}, base level {} exp {}, hp {}) unaligned: {}", player->GetName(),
                player->GetGUID().GetCounter(), candidate.IdentityID, uint32(candidate.Slot), candidate.JobID, job != nullptr ? job->Name : "?", candidate.BaseLevel,
                candidate.BaseExp, candidate.HP, reason);
            continue;
        }
        auto chosenIter = chosenByClassID.find(classIDs[0]);
        if (chosenIter == chosenByClassID.end())
            chosenByClassID[classIDs[0]] = candidate;
        else
        {
            Candidate const& lower = chosenIter->second.BaseLevel >= candidate.BaseLevel ? candidate : chosenIter->second;
            LOG_INFO("module.ROWOW", "{} ({}): the class fill leaves identity {} (save slot {}, base level {}) unaligned: another identity of class {} {} has a higher base level",
                player->GetName(), player->GetGUID().GetCounter(), lower.IdentityID, uint32(lower.Slot), lower.BaseLevel, classIDs[0], GetROClassName(classIDs[0]));
            if (chosenIter->second.BaseLevel < candidate.BaseLevel)
                chosenIter->second = candidate;
        }
    }

    for (auto const& chosenPair : chosenByClassID)
    {
        uint16 const classID = chosenPair.first;
        Candidate const& candidate = chosenPair.second;
        uint8 level = uint8(std::clamp<uint32>(candidate.BaseLevel, 1, 255));
        uint32 linkedAt = uint32(GameTime::GetGameTime().count());
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        trans->Append("INSERT INTO `mod_rowow_class_identity` (`guid`, `class_id`, `identity`, `linked_at`, `source`) VALUES ({}, {}, {}, {}, {})",
            player->GetGUID().GetCounter(), classID, candidate.IdentityID, linkedAt, uint32(ROWOW_CLASS_LINK_SOURCE_FILL));
        player->SetClassProgress(MWClassId(MW_WORLD_MIDGARD, classID), level, candidate.BaseExp, trans);
        if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
        {
            LOG_ERROR("module.ROWOW", "{} ({}): the class fill's link of identity {} to Ragnarok class {} {} did not commit (the next login tries again)", player->GetName(),
                player->GetGUID().GetCounter(), candidate.IdentityID, classID, GetROClassName(classID));
            continue;
        }
        ROWOWClassLink& link = links->LinksByClassID[classID];
        link.IdentityID = candidate.IdentityID;
        link.LinkedAt = linkedAt;
        link.Source = ROWOW_CLASS_LINK_SOURCE_FILL;
        if (candidate.IdentityID == identity->IdentityID)
            identity->ClassID = classID;
        ROWOWJob const* job = GetJob(candidate.JobID);
        LOG_INFO("module.ROWOW", "{} ({}): the class fill links identity {} (save slot {}, job {} {}, hp {}) to Ragnarok class {} {}, held: record level {} xp {}", player->GetName(),
            player->GetGUID().GetCounter(), candidate.IdentityID, uint32(candidate.Slot), candidate.JobID, job != nullptr ? job->Name : "?", candidate.HP, classID,
            GetROClassName(classID), uint32(level), candidate.BaseExp);
    }
}

void ROWOWMod::ReportClassProgress(Player* player, ROWOWIdentity const& identity)
{
    // The linked identity's base level and base exp to its class record.  Only the identity's own values in memory, never the unit's level or experience
    // (in or out of the form: TODO T193's lesson), and only for the identity this character has loaded.  A switch pending (the core refuses a report
    // then): sent again at the next update
    if (IsEnabled == false || identity.ClassID == 0 || identity.Exists == false || identity.IsLoaded == false || player->GetClassSet().loaded == false)
        return;
    if (player->IsClassSwitchPending() == true)
    {
        GetClassLinks(player)->IsReportPending = true;
        return;
    }
    uint8 level = uint8(std::clamp<uint32>(identity.BaseLevel, 1, 255));
    MWClassRecordRow const* row = player->GetClassRecord(MW_WORLD_MIDGARD, identity.ClassID);
    if (row != nullptr && row->level == level && row->xp == identity.BaseExp)
        return;
    player->SetClassProgress(MWClassId(MW_WORLD_MIDGARD, identity.ClassID), level, identity.BaseExp);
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
    LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}'s record ({}) differs from its identity {} (base level {} exp {}): the identity wins, the record is corrected",
        player->GetName(), player->GetGUID().GetCounter(), identity.ClassID, GetROClassName(identity.ClassID), row != nullptr ? Acore::StringFormat("level {} xp {}",
        uint32(row->level), row->xp) : std::string("none"), identity.IdentityID, identity.BaseLevel, identity.BaseExp);
    ReportClassProgress(player, identity);
}

void ROWOWMod::UpdateClassIdentity(Player* player)
{
    // The player's session update (ROWOW_ClassSessionScript: the world thread, while the maps are idle, as the page's save slot change runs): what a load, a
    // report or a class switch left, for a moment the player is settled.  It runs for every session every world tick, so with nothing pending it is one
    // lookup of the player's links and three flags
    if (IsEnabled == false)
        return;
    ROWOWClassLinks* links = player->CustomData.Get<ROWOWClassLinks>(ClassLinksKey);
    if (links == nullptr || (links->IsCheckPending == false && links->IsReportPending == false && links->IsIdentitySelectPending == false))
        return;
    if (player->IsInWorld() == false || player->IsBeingTeleported() == true || player->IsClassSwitchPending() == true || player->IsProfileSwapReloading() == true ||
        player->GetSession() == nullptr || player->GetSession()->PlayerLoading() == true || player->GetSession()->PlayerLogout() == true)
        return;
    ROWOWIdentity* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (identity == nullptr || identity->IsLoaded == false)
        return;
    if (links->IsCheckPending == true)
    {
        links->IsCheckPending = false;
        CheckClassProgressAtLoad(player, *identity);
    }
    if (links->IsReportPending == true)
    {
        links->IsReportPending = false;
        ReportClassProgress(player, *identity);
    }
    if (links->IsIdentitySelectPending == false)
        return;
    // The identity in use: the active Ragnarok class's, else the save slot picked's
    uint16 classID = GetActiveROClassID(player);
    ObjectGuid::LowType wantedID = identity->Slots[identity->Slot - 1].IdentityID;
    if (classID != 0)
    {
        auto linkIter = links->LinksByClassID.find(classID);
        if (linkIter == links->LinksByClassID.end())
        {
            links->IsIdentitySelectPending = false; // Not linked (its commit failed): the next login's repair links it
            return;
        }
        wantedID = linkIter->second.IdentityID;
    }
    if (wantedID == 0 || wantedID == identity->IdentityID)
    {
        links->IsIdentitySelectPending = false;
        identity->ClassID = GetIdentityClassID(player, identity->IdentityID);
        return;
    }
    // Out of the form and its world, with nothing under way (as the page's slot change, an NPC run holding the identity included): else at a later update
    if (GetIdentitySlotBlockedText(player, *identity) != nullptr)
        return;
    if (UseClassIdentity(player, wantedID) == true)
        links->IsIdentitySelectPending = false;
}

bool ROWOWMod::UseClassIdentity(Player* player, ObjectGuid::LowType identityID)
{
    // The identity in use becomes another (the active class's, or back to the save slot picked's), by the save slot change's steps (SwapIdentityInUse), on
    // the world thread while the maps are idle (UpdateClassIdentity, from the player's session update).  A save slot's identity makes its slot the one
    // picked, one in no save slot leaves the slot picked as it is.  Nothing is written to the slot table
    ROWOWIdentity* identity = GetIdentity(player);
    if (IsEnabled == false || identityID == 0)
        return false;
    if (identity->IdentityID == identityID)
        return true;
    if (GetIdentitySlotBlockedText(player, *identity) != nullptr)
        return false;
    bool wasPageShown = identity->IsPageShown;
    ObjectGuid::LowType oldIdentityID = identity->IdentityID;
    uint8 slot = identity->Slot;
    for (uint8 slotIndex = 0; slotIndex < ROWOW_IDENTITY_SLOT_COUNT; slotIndex++)
        if (identity->Slots[slotIndex].IdentityID == identityID)
            slot = slotIndex + 1;
    identity = SwapIdentityInUse(player, identityID, slot, [](CharacterDatabaseTransaction /*trans*/, ROWOWIdentity& /*oldIdentity*/) { });
    LOG_INFO("module.ROWOW", "{} ({}): the identity in use is {} ({}, {}) in place of {}, for {}", player->GetName(), player->GetGUID().GetCounter(), identityID,
        IsIdentitySlotInUse(*identity, slot - 1) == true ? Acore::StringFormat("save slot {}", uint32(slot)) : std::string("in no save slot"),
        identity->Exists == true ? "made" : "not made yet", oldIdentityID, GetActiveROClassID(player) != 0 ? Acore::StringFormat("its Ragnarok class {} {}",
        identity->ClassID, GetROClassName(identity->ClassID)) : std::string("the save slot picked (no Ragnarok class is active)"));

    // The page (no area name here: that lookup is the world thread's page commands')
    identity->IsPageShown = wasPageShown;
    if (wasPageShown == true)
        SendRagnarokPageToClient(player);
    SendROStatusToClient(player);
    SendHairToClient(player);
    SendSpriteJobsToClient(player);
    return true;
}

bool ROWOWMod::CanSwitchROClass(Player* player, uint8 /*slot*/, uint16 /*toClassID*/, std::string& reason)
{
    // A Ragnarok class going into or out of a slot: never in its world or its form (the identity in use changes with it), nor while the identity is busy
    // (the engine itself refuses in combat, dead, in a form, and while the page's bags are on the character).  The class matrix and "offered" are the
    // engine's; the Primary slot is closed by the core's gate until chunk 10.10
    ROWOWIdentity const* identity = GetIdentity(player);
    if (identity->IsInForm == true || IsROMap(player->GetMapId()) == true)
    {
        reason = "You can't change a Ragnarok Online class in the Ragnarok Online world.";
        return false;
    }
    if (identity->IsLeavingForReset == true || IsWorldTravelRequested(player) == true || player->IsBeingTeleported() == true || player->GetTradeData() != nullptr)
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
    ReportClassProgress(player, *identity);
    return true;
}

bool ROWOWMod::CanChangeJobOnClassLine(Player* player, ROWOWIdentity const& identity, uint16 jobID) const
{
    // D45: a linked identity moves only to the next step of its class's line, the job of that step for the character's own gender (Bard or Dancer, Clown
    // or Gypsy).  One off its line (a GM's .ro job put it there) moves no further until a GM puts it back.  An unaligned identity: any job, as before
    if (identity.ClassID == 0)
        return true;
    std::vector<MWClassStage> const& stages = sMWClassMgr->GetClassStages(MWClassId(MW_WORLD_MIDGARD, identity.ClassID));
    if (stages.empty() == true)
        return true;
    int32 step = GetJobStepOnClassLine(stages, identity.JobID);
    if (step < 0)
        return false;
    bool isFemale = ROWOWGetOwnGender(player) == GENDER_FEMALE;
    for (MWClassStage const& stage : stages)
        if (int32(stage.Step) == step + 1)
            return (isFemale == true && stage.StageIdFemale != 0 ? stage.StageIdFemale : stage.StageId) == jobID;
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
