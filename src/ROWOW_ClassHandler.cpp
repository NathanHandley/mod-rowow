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

        bool CanSwitch(Player* player, uint8 slot, MWClassId /*from*/, MWClassId to, MWClassSwitchRequest const& request, std::string& reason) const override
        {
            return ROWOW->CanSwitchROClass(player, slot, to.world == MW_WORLD_MIDGARD ? to.id : 0, reason, request.border);
        }

        // MW-DEV chunk 10.10: a Ragnarok class may be the Primary (the core's gate asks this; a constant, any thread)
        bool CanBePrimary() const override { return true; }

        // MW-DEV chunk 10.12: the border resolver's question for each Primary it would seat, on the destination map (CanSeatROClassOnMap)
        bool CanSeatClassOnMap(Player const* player, MWClassId cls, uint8 slot, uint32 mapId, std::string& reason) const override
        {
            return cls.world != MW_WORLD_MIDGARD || ROWOW->CanSeatROClassOnMap(player, cls.id, slot, mapId, reason);
        }

        // MW-DEV chunk 10.11: the class the character already has a claim to in Midgard (the core's resolver, step (c)): the identity in use's linked class,
        // else the first listed offered class whose line holds that identity's job (a Novice: every line's first step, so the first listed class).  Memory only:
        // the core also asks it from packet handlers (GetLevelForMap), so an identity not loaded yet answers none.  The player's own thread, or the world
        // thread while the maps are idle
        MWClassId GetFirstClassFor(Player const* player) const override
        {
            if (ROWOW->IsEnabled == false || player == nullptr)
                return MWClassId();
            ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
            if (identity == nullptr || identity->IsLoaded == false)
                return MWClassId();
            if (identity->ClassID != 0)
                return MWClassId(MW_WORLD_MIDGARD, identity->ClassID);
            uint16 bestClassID = 0;
            uint32 bestOrder = 0;
            for (uint16 classID : GetClassIDsOfJob(identity->JobID))
            {
                MWClassId const cls(MW_WORLD_MIDGARD, classID);
                MWClassInfo const* classInfo = sMWClassMgr->GetClassInfo(cls);
                if (classInfo == nullptr || sMWClassMgr->IsClassOffered(cls) == false)
                    continue;
                uint32 order = classInfo->ListOrder != 0 ? uint32(classInfo->ListOrder) : 0x10000u;
                if (bestClassID == 0 || order < bestOrder)
                {
                    bestClassID = classID;
                    bestOrder = order;
                }
            }
            return bestClassID != 0 ? MWClassId(MW_WORLD_MIDGARD, bestClassID) : MWClassId();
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
            LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed by a change of roles or alignment: its identity {}'s worn and carried sets are mailed once the "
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

    uint32 adoptedLevel = 0;
    uint16 adoptedJobID = 0;
    ObjectGuid::LowType adoptedID = 0;
    // MW-DEV chunk 10.12's fix batch (review M1): the identity in use first, when it is open to the class (IsInUseIdentityOpenForClass): a made one is
    // adopted as D50's, one not made yet (a first-timer's save slot) is the class's new identity, made at its first arrival in Midgard.  So a class
    // seated on a Ragnarok map (CanSeatROClassOnMap) is played by the identity in use, which cannot change there; else D50's rule (PickAdoptedClassIdentity)
    bool inUseMade = false;
    uint32 inUseLevel = 0;
    uint16 inUseJobID = 0;
    bool const inUseOpen = IsInUseIdentityOpenForClass(identity, *links, stages, &inUseMade, &inUseLevel, &inUseJobID);
    if (inUseOpen == true && inUseMade == true)
    {
        adoptedID = identity.IdentityID;
        adoptedLevel = inUseLevel;
        adoptedJobID = inUseJobID;
    }
    else if (inUseOpen == false)
        adoptedID = PickAdoptedClassIdentity(identity, *links, stages, adoptedLevel, adoptedJobID);

    ObjectGuid::LowType identityID = 0;
    uint8 source = 0;
    uint8 level = 1;
    uint32 xp = 0;
    if (inUseOpen == true && inUseMade == false)
    {
        identityID = identity.IdentityID;
        source = ROWOW_CLASS_LINK_SOURCE_NEW;
    }
    else if (adoptedID != 0)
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
        // MW-DEV chunk 10.10b: the class record SetClassProgress changed in memory goes back exactly (a seated Primary's own level never moved: the core
        // moves it only at the next update)
        player->UndoClassProgress(cls);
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

ObjectGuid::LowType ROWOWMod::PickAdoptedClassIdentity(ROWOWIdentity const& identity, ROWOWClassLinks const& links, std::vector<MWClassStage> const& stages,
    uint32& adoptedLevel, uint16& adoptedJobID) const
{
    // LinkClassIdentity's rule (D50), moved here unchanged by MW-DEV chunk 10.12 so CanSeatROClassOnMap asks the same: an unaligned identity of the
    // character (linked to no class) whose job is on the class's line, made, not a Baby job; the highest base level.  Memory only
    ObjectGuid::LowType adoptedID = 0;
    adoptedLevel = 0;
    adoptedJobID = 0;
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
        bool isLinked = false;
        for (auto const& linkPair : links.LinksByClassID)
            if (linkPair.second.IdentityID == identitySlot.IdentityID)
                isLinked = true;
        if (exists == false || isLinked == true)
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
    return adoptedID;
}

bool ROWOWMod::IsInUseIdentityOpenForClass(ROWOWIdentity const& identity, ROWOWClassLinks const& links, std::vector<MWClassStage> const& stages, bool* made,
    uint32* baseLevel, uint16* jobIDOut) const
{
    // MW-DEV chunk 10.12's fix batch (review M1): the identity in use can be a class's own when no class holds it and it is not made yet (a first-timer's
    // save slot: OnClassActivated's link and the first arrival in Midgard make its Novice), or it is made with a job on the class's line that is not a
    // Baby job (the rule D50 adopts by).  Before the identity itself is loaded (SelectActiveClassIdentityAtLoad's login repair runs between the save
    // slots' load and the identity's) its save slot's line says whether it is made; an identity in use in no save slot and not loaded is not open.
    // made, baseLevel, jobIDOut (when given): what it is.  Memory only
    if (identity.IdentityID == 0)
        return false;
    for (auto const& linkPair : links.LinksByClassID)
        if (linkPair.second.IdentityID == identity.IdentityID)
            return false;
    bool isMade = false;
    uint16 jobID = ROWOW_JOB_NOVICE;
    uint32 level = 1;
    if (identity.IsLoaded == true)
    {
        isMade = identity.Exists;
        jobID = identity.JobID;
        level = identity.BaseLevel;
    }
    else
    {
        ROWOWIdentitySlot const* inUseSlot = nullptr;
        for (ROWOWIdentitySlot const& identitySlot : identity.Slots)
            if (identitySlot.IdentityID == identity.IdentityID)
                inUseSlot = &identitySlot;
        if (inUseSlot == nullptr)
            return false;
        isMade = inUseSlot->Exists;
        jobID = inUseSlot->JobID;
        level = inUseSlot->BaseLevel;
    }
    if (made != nullptr)
        *made = isMade;
    if (baseLevel != nullptr)
        *baseLevel = level;
    if (jobIDOut != nullptr)
        *jobIDOut = jobID;
    if (isMade == false)
        return true;
    ROWOWJob const* job = GetJob(jobID);
    return job != nullptr && job->IsBaby == false && GetJobStepOnClassLine(stages, jobID) >= 0;
}

bool ROWOWMod::CanSeatROClassOnMap(Player const* player, uint16 classID, uint8 slot, uint32 mapID, std::string& reason) const
{
    // MW-DEV chunk 10.12 (research 15b's read at ~356) and its fix batch (review M1): the identity in use changes only out of the Ragnarok world
    // (GetIdentitySlotBlockedText; the change remakes the identity object on the world thread, SwapIdentityInUse), and the form plays the identity in use.
    // So on a Ragnarok map a Ragnarok class becomes the Primary only when it is played by the identity in use: its link is that identity, or it has no
    // link and the identity in use is open to it (IsInUseIdentityOpenForClass: LinkClassIdentity then links it to that identity).  A class linked to
    // another identity (made or not: the form would play the identity in use under another's level) is refused.  A Secondary never selects an
    // identity (D404).  reason: the player's text.  Memory only: links not read yet answer yes (as before)
    if (IsEnabled == false || player == nullptr || slot != MW_CLASS_SLOT_PRIMARY || IsROMap(mapID) == false)
        return true;
    ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    ROWOWClassLinks const* links = player->CustomData.Get<ROWOWClassLinks>(ClassLinksKey);
    if (identity == nullptr || identity->IsLoaded == false || links == nullptr || links->IsLoaded == false)
        return true;
    std::string const className = GetROClassName(classID);
    if (auto linkIter = links->LinksByClassID.find(classID); linkIter != links->LinksByClassID.end())
    {
        if (linkIter->second.IdentityID == identity->IdentityID)
            return true;
        reason = Acore::StringFormat("Your {} is played by another of your Ragnarok characters, and the character in use can only be changed outside Midgard.", className);
        return false;
    }
    if (IsInUseIdentityOpenForClass(*identity, *links, sMWClassMgr->GetClassStages(MWClassId(MW_WORLD_MIDGARD, classID))))
        return true;
    reason = Acore::StringFormat("Your Ragnarok character in use cannot become a {}, and the character in use can only be changed outside Midgard.", className);
    return false;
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
            player->UndoClassProgress(MWClassId(MW_WORLD_MIDGARD, classID));   // MW-DEV chunk 10.10b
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
    if (links == nullptr || (links->IsCheckPending == false && links->IsReportPending == false && links->IsIdentitySelectPending == false &&
        links->ClosedClassIDsToMail.empty() == true && links->IsClosedCheckPending == false))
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
    // Chunk 10.5: after a login, every linked class the roles or the alignment close (the core's test in _MailClosedClassEquipment) and that is in no slot is
    // marked again, so a mark a logout dropped is not lost; one line per class
    // (Only for a character whose roles and alignment are set: with them unset no class is closed, the core's own walk returns there too, and
    // GetClassClosedReasons would answer ALIGNMENT and ROLE for every class, mailing a character's things it never asked to close)
    if (links->IsClosedCheckPending == true && player->GetClassSet().loaded == true)
    {
        links->IsClosedCheckPending = false;
        for (auto const& linkPair : links->LinksByClassID)
        {
            if (player->HasClassMatrixAttributes() == false)
                break;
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
            LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed by the roles or the alignment at this login: its identity {}'s worn and carried sets are mailed "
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

bool ROWOWMod::CanSwitchROClass(Player* player, uint8 /*slot*/, uint16 /*toClassID*/, std::string& reason, bool border)
{
    // A Ragnarok class going into or out of a slot: never in its world or its form (the identity in use changes with it), nor while the identity is busy
    // (the engine itself refuses in combat, dead, in a form, and while the page's bags are on the character).  The class matrix and "offered" are the
    // engine's; the Primary slot is the core's gate's (open since chunk 10.10).  MW-DEV chunk 10.10 (research 15a section 2.3): a border request (the
    // system's own change for the place, GM .mwclass set until chunk 10.11) is let through on a Ragnarok map, never in the form
    ROWOWIdentity const* identity = GetIdentity(player);
    if (identity->IsInForm == true || (border == false && IsROMap(player->GetMapId()) == true))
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
    ReportClassProgress(player, *identity);
    return true;
}

bool ROWOWMod::MailClosedClassIdentity(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links, uint16 classID)
{
    // MW-DEV stage 10 chunk 10.5 (MWDevNotes research 15 section 5.3, R8): the session update (the world thread, the maps idle), with no identity select
    // pending.  True when this class is done with (mailed, nothing to mail, or refused with a line: the next login or change of roles or alignment offers it again);
    // false to look again at a later update.  The rules (a wait costs no query: every test before the first query is in memory):
    // 1. Only a class still closed by the roles or the alignment and in no slot (a later change may have opened it again), with a linked identity.
    // 2. Only while nothing the identity's things can be part of is under way (GetIdentitySlotBlockedText's: the RO world or form, combat, death, a trade,
    //    a loot, a cast, a world travel, an NPC run holding it), and not while the Ragnarok page shows the form's bags.
    // 3. The carried set is the identity's put away set only while the character's own set is on the character (carried_set 1, in memory and in the
    //    identity's row).  With 2 the put away set is the CHARACTER's own: never mailed (it waits).  With 0 nothing was ever set apart (the identity's
    //    things are mixed into the character's bags): only the worn set is mailed, and a line says so.
    // 4. Memory and the database agree: nothing of the identity's things has a change not saved yet (else a save is asked for and a later update looks
    //    again, at most twice); after a flush the rows are read back and must hold exactly what memory holds; no item of them has any other row (a bag,
    //    a bank, an auction, a mail, another set) and every one is the character's.  Any disagreement: nothing is mailed.
    // 5. ONE transaction, waited for: the character's row locked, the mails (the core's dormant mail, Player::PrepareClassModuleMail), per item its
    //    mail_items row taken FROM its own row (INSERT ... SELECT) and that row deleted by its item guid.  Memory changes only once it committed: the
    //    worn items leave the world equipment set, the put away items the identity's list, and the core hands them to the mails.  A failed commit
    //    changes nothing: every item stays where it was, with an error line.
    // Not mailed (they stay the identity's): its cart, its storage (the account's Ragnarok bank), its zeny, its pets.  The identity, its link, its
    // record and every other row of it stay as they are
    ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
    MWClassId const cls(MW_WORLD_MIDGARD, classID);
    std::string const className = GetROClassName(classID);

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
    if (GetIdentitySlotBlockedText(player, identity) != nullptr || identity.IsViewingROSet == true || player->IsWorldEquipmentLoaded() == false ||
        (isInUse == true && (identity.IsWorldEquipmentActivationPending == true || identity.CarriedSet == ROWOW_CARRIED_SET_RO)))
        return false;

    // 3. Memory: the worn set (in use or put away, it is in memory from the login) and, for the identity in use, its carried set state and put away list.
    //    Anything not saved yet asks for a save (at most twice) before any query is made
    std::map<uint8, Item*> wornItems;
    for (uint8 slot = 0; slot < ROWOW_WORN_SLOT_COUNT; slot++)
        if (Item* item = player->GetWorldEquipmentSetItem(ROWOW_MAP_WORLD, identityID, slot))
            wornItems[slot] = item;
    bool isUnsaved = false;
    for (auto const& wornPair : wornItems)
        if (wornPair.second->GetState() != ITEM_UNCHANGED)
            isUnsaved = true;
    if (isInUse == true)
    {
        // CarriedSet against SavedCarriedSet: the page's bags put away again (StopViewingROSet) is not saved until the next save with the inventory
        if (identity.AreStowedItemsChanged == true || identity.CarriedSet != identity.SavedCarriedSet)
            isUnsaved = true;
        if (identity.CarriedSet == ROWOW_CARRIED_SET_WOW)
            for (ROWOWStowedItem const& stowedItem : identity.StowedItems)
                if (stowedItem.StowedItem == nullptr || stowedItem.StowedItem->GetState() != ITEM_UNCHANGED)
                    isUnsaved = true;
    }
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
    //    then the rows.  The carried set's state first: the put away set is the identity's own only while the character's own set is on the
    //    character (carried_set 1, in memory and in the row).  With 2 the put away set is the CHARACTER's own: never mailed.  With 0 nothing was ever
    //    set apart (the identity's things are mixed into the character's bags): only the worn set is mailed, and a line says so
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        CharacterDatabasePreparedStatement* lockStmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
        lockStmt->SetData(0, guid);
        flushTrans->Append(lockStmt);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }
    uint8 storedCarriedSet = ROWOW_CARRIED_SET_NONE;
    bool hasIdentityRow = false;
    if (QueryResult result = CharacterDatabase.Query("SELECT `carried_set` FROM `mod_rowow_identity` WHERE `guid` = {}", identityID))
    {
        storedCarriedSet = result->Fetch()[0].Get<uint8>();
        hasIdentityRow = true;
    }
    if (isInUse == true && storedCarriedSet != identity.SavedCarriedSet)
        return askSave("its carried set state in memory and in its row differ");
    if (storedCarriedSet == ROWOW_CARRIED_SET_RO)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}'s identity {} is not in use but its row says the form's carried set is on the character (carried_set 2): its "
            "put away set is the character's own, so nothing of it is mailed and nothing changed", player->GetName(), guid, classID, className, identityID);
        return true;
    }
    bool const isCarriedMailed = hasIdentityRow == true && storedCarriedSet == ROWOW_CARRIED_SET_WOW;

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

    // The carried set: the identity in use's list against its rows; a put away identity's rows, its items loaded for the mail (deleted again unless mailed)
    struct CarriedEntry
    {
        Item* StowedItem = nullptr;
        uint8 Bag = 0;
        uint8 Slot = 0;
    };
    std::vector<CarriedEntry> carriedItems;
    std::vector<Item*> loadedItems;
    auto dropLoaded = [&loadedItems]()
    {
        for (Item* item : loadedItems)
            delete item;
        loadedItems.clear();
    };
    if (isCarriedMailed == true && isInUse == true)
    {
        std::map<ObjectGuid::LowType, std::pair<uint8, uint8>> stowedRows;
        if (QueryResult result = CharacterDatabase.Query("SELECT `item_guid`, `bag`, `slot` FROM `mod_rowow_identity_stowed_item` WHERE `guid` = {}", identityID))
        {
            do
            {
                Field* fields = result->Fetch();
                stowedRows[fields[0].Get<uint32>()] = { fields[1].Get<uint8>(), fields[2].Get<uint8>() };
            } while (result->NextRow());
        }
        isEqual = stowedRows.size() == identity.StowedItems.size();
        for (ROWOWStowedItem const& stowedItem : identity.StowedItems)
        {
            auto rowIter = stowedRows.find(stowedItem.StowedItem->GetGUID().GetCounter());
            if (rowIter == stowedRows.end() || rowIter->second.first != stowedItem.Bag || rowIter->second.second != stowedItem.Slot)
                isEqual = false;
            CarriedEntry entry;
            entry.StowedItem = stowedItem.StowedItem;
            entry.Bag = stowedItem.Bag;
            entry.Slot = stowedItem.Slot;
            carriedItems.push_back(entry);
        }
        if (isEqual == false)
            return askSave("its put away set in memory and its rows differ");
    }
    else if (isCarriedMailed == true)
    {
        // As LoadIdentityStowedItems loads them (Item::LoadFromDB's columns), never one that is in memory anywhere already
        if (QueryResult result = CharacterDatabase.Query("SELECT `instance`.`creatorGuid`, `instance`.`giftCreatorGuid`, `instance`.`count`, `instance`.`duration`, "
            "`instance`.`charges`, `instance`.`flags`, `instance`.`enchantments`, `instance`.`randomPropertyId`, `instance`.`durability`, `instance`.`playedTime`, `instance`.`text`, "
            "`stowed`.`bag`, `stowed`.`slot`, `stowed`.`item_guid`, `instance`.`itemEntry`, `instance`.`owner_guid` FROM `mod_rowow_identity_stowed_item` `stowed` LEFT JOIN "
            "`item_instance` `instance` ON `instance`.`guid` = `stowed`.`item_guid` WHERE `stowed`.`guid` = {}", identityID))
        {
            do
            {
                Field* fields = result->Fetch();
                ObjectGuid::LowType itemGUID = fields[13].Get<uint32>();
                uint32 itemTemplateID = fields[14].Get<uint32>();
                ItemTemplate const* itemTemplate = sObjectMgr->GetItemTemplate(itemTemplateID);
                std::string problem;
                if (itemTemplate == nullptr)
                    problem = "has no item row or no item template";
                else if (fields[15].Get<uint32>() != guid)
                    problem = "is another character's";
                else if (player->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGUID)) != nullptr || player->GetMItem(itemGUID) != nullptr)
                    problem = "is in memory already";
                Item* item = nullptr;
                if (problem.empty() == true)
                {
                    item = NewItemOrBag(itemTemplate);
                    if (item->LoadFromDB(itemGUID, player->GetGUID(), fields, itemTemplateID) == false)
                    {
                        delete item;
                        item = nullptr;
                        problem = "could not be loaded";
                    }
                }
                if (problem.empty() == false)
                {
                    LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}'s identity {}: its put away item {} (entry {}) {}, so nothing of it is mailed and nothing changed", player->GetName(),
                        guid, classID, className, identityID, itemGUID, itemTemplateID, problem);
                    dropLoaded();
                    return true;
                }
                loadedItems.push_back(item);
                CarriedEntry entry;
                entry.StowedItem = item;
                entry.Bag = fields[11].Get<uint8>();
                entry.Slot = fields[12].Get<uint8>();
                carriedItems.push_back(entry);
            } while (result->NextRow());
        }
    }

    // Every item's other rows: none may hold it (a bag, a bank, an auction, a mail, another set or put away list), and every one is the character's
    std::string wornIDs;
    std::string carriedIDs;
    for (auto const& wornPair : wornItems)
        wornIDs += Acore::StringFormat("{}{}", wornIDs.empty() == true ? "" : ",", wornPair.second->GetGUID().GetCounter());
    for (CarriedEntry const& entry : carriedItems)
        carriedIDs += Acore::StringFormat("{}{}", carriedIDs.empty() == true ? "" : ",", entry.StowedItem->GetGUID().GetCounter());
    if (wornIDs.empty() == true && carriedIDs.empty() == true)
    {
        LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed: its identity {} wears nothing{}, so nothing is mailed", player->GetName(), guid, classID, className,
            identityID, isCarriedMailed == true ? " and has no put away set" : (hasIdentityRow == false ? " (the identity is not made yet)" :
            " and its things were never set apart from the character's bags (carried_set 0): they stay where they are"));
        return true;
    }
    std::string allIDs = wornIDs + (wornIDs.empty() == false && carriedIDs.empty() == false ? "," : "") + carriedIDs;
    std::string otherRowsText;
    if (QueryResult result = CharacterDatabase.Query("SELECT (SELECT COUNT(*) FROM `character_inventory` WHERE `item` IN ({0})), (SELECT COUNT(*) FROM `account_bank_item` WHERE `item` "
        "IN ({0})), (SELECT COUNT(*) FROM `auctionhouse` WHERE `itemguid` IN ({0})), (SELECT COUNT(*) FROM `mail_items` WHERE `item_guid` IN ({0})), (SELECT COUNT(*) FROM "
        "`guild_bank_item` WHERE `item_guid` IN ({0})), (SELECT COUNT(*) FROM `character_world_item` WHERE `item` IN ({0})), (SELECT COUNT(*) FROM "
        "`mod_rowow_identity_stowed_item` WHERE `item_guid` IN ({0})), (SELECT COUNT(*) FROM `item_instance` WHERE `guid` IN ({0}) AND `owner_guid` = {1}), (SELECT COUNT(*) FROM "
        "`mw_character_inventory` WHERE `item` IN ({0})), (SELECT COUNT(*) FROM `mw_character_combo_inventory` WHERE `item` IN ({0}))", allIDs, guid))
    {
        Field* fields = result->Fetch();
        uint64 const wornCount = wornItems.size();
        uint64 const carriedCount = carriedItems.size();
        if (fields[0].Get<uint64>() != 0 || fields[1].Get<uint64>() != 0 || fields[2].Get<uint64>() != 0 || fields[3].Get<uint64>() != 0 || fields[4].Get<uint64>() != 0 ||
            fields[8].Get<uint64>() != 0 || fields[9].Get<uint64>() != 0)
            otherRowsText = Acore::StringFormat("{} bag, {} bank, {} auction, {} mail, {} guild bank, {} class inventory and {} engine inbox rows hold some of them",
                fields[0].Get<uint64>(), fields[1].Get<uint64>(), fields[2].Get<uint64>(), fields[3].Get<uint64>(), fields[4].Get<uint64>(), fields[8].Get<uint64>(),
                fields[9].Get<uint64>());
        else if (fields[5].Get<uint64>() != wornCount || fields[6].Get<uint64>() != carriedCount)
            otherRowsText = Acore::StringFormat("{} world item rows for {} worn and {} put away rows for {} carried", fields[5].Get<uint64>(), wornCount, fields[6].Get<uint64>(), carriedCount);
        else if (fields[7].Get<uint64>() != wornCount + carriedCount)
            otherRowsText = Acore::StringFormat("{} of their {} item rows are the character's", fields[7].Get<uint64>(), wornCount + carriedCount);
    }
    else
        otherRowsText = "the check of their rows could not be read";
    if (otherRowsText.empty() == false)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}'s identity {}: {}, so nothing of it is mailed and nothing changed", player->GetName(), guid, classID, className,
            identityID, otherRowsText);
        dropLoaded();
        return true;
    }

    // The mail's order (the dormant mail's): the worn set by slot, then the backpack, then each bag place's contents followed by its bag; a place the
    // put away set should not have goes last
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
    std::vector<bool> isOrdered(carriedItems.size(), false);
    auto addCarried = [&](size_t index)
    {
        MWClassModuleMailItem mailItem;
        mailItem.item = carriedItems[index].StowedItem;
        mailItem.carried = true;
        mailItem.bag = carriedItems[index].Bag;
        mailItem.slot = carriedItems[index].Slot;
        mailItems.push_back(mailItem);
        isOrdered[index] = true;
    };
    for (size_t index = 0; index < carriedItems.size(); index++)
        if (carriedItems[index].Bag == INVENTORY_SLOT_BAG_0 && carriedItems[index].Slot >= INVENTORY_SLOT_ITEM_START && carriedItems[index].Slot < INVENTORY_SLOT_ITEM_END)
            addCarried(index);
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; bagSlot++)
    {
        for (size_t index = 0; index < carriedItems.size(); index++)
            if (carriedItems[index].Bag == bagSlot)
                addCarried(index);
        for (size_t index = 0; index < carriedItems.size(); index++)
            if (carriedItems[index].Bag == INVENTORY_SLOT_BAG_0 && carriedItems[index].Slot == bagSlot)
                addCarried(index);
    }
    for (size_t index = 0; index < carriedItems.size(); index++)
        if (isOrdered[index] == false)
            addCarried(index);

    // 5. The core's own test for a worn item leaving its set (Player::RemoveWorldEquipmentSetItem: not looted, not in a trade), asked before the commit, so
    //    the worn items can always leave memory after it (step 2 excludes both already; this keeps the kick below unreachable by construction)
    for (auto const& wornPair : wornItems)
    {
        if (player->GetLootGUID() == wornPair.second->GetGUID() || wornPair.second->IsInTrade() == true)
        {
            dropLoaded();
            return false; // In memory: a later update
        }
    }
    MWClassEquipmentMailPlan plan;
    std::string refusal;
    if (player->PrepareClassModuleMail(cls, mailItems, plan, &refusal) == false)
    {
        dropLoaded();
        return true;
    }
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    CharacterDatabasePreparedStatement* lockStmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
    lockStmt->SetData(0, guid);
    trans->Append(lockStmt);
    player->AppendClassModuleMailRows(plan, trans);
    for (uint32 index = 0; index < uint32(mailItems.size()); index++)
    {
        uint32 const mailID = Player::GetClassModuleMailId(plan, index);
        ObjectGuid::LowType const itemGUID = mailItems[index].item->GetGUID().GetCounter();
        if (mailItems[index].carried == false)
        {
            trans->Append("INSERT INTO `mail_items` (`mail_id`, `item_guid`, `receiver`) SELECT {}, `item`, {} FROM `character_world_item` WHERE `guid` = {} AND `kind` = 0 AND `world` = {} "
                "AND `set_key` = {} AND `item` = {}", mailID, guid, guid, uint32(ROWOW_MAP_WORLD), identityID, itemGUID);
            trans->Append("DELETE FROM `character_world_item` WHERE `guid` = {} AND `kind` = 0 AND `world` = {} AND `set_key` = {} AND `item` = {}", guid, uint32(ROWOW_MAP_WORLD),
                identityID, itemGUID);
        }
        else
        {
            trans->Append("INSERT INTO `mail_items` (`mail_id`, `item_guid`, `receiver`) SELECT {}, `item_guid`, {} FROM `mod_rowow_identity_stowed_item` WHERE `guid` = {} AND "
                "`item_guid` = {}", mailID, guid, identityID, itemGUID);
            trans->Append("DELETE FROM `mod_rowow_identity_stowed_item` WHERE `guid` = {} AND `item_guid` = {}", identityID, itemGUID);
        }
    }
    if (CharacterDatabase.AsyncCommitTransaction(trans).m_future.get() == false)
    {
        LOG_ERROR("module.ROWOW", "{} ({}): Ragnarok class {} {}'s identity {}: the mail's transaction did not commit, so nothing of it is mailed and nothing changed: its {} worn "
            "and {} carried items stay where they were (the next login or change of roles or alignment offers it again)", player->GetName(), guid, classID, className, identityID,
            wornItems.size(), carriedItems.size());
        dropLoaded();
        return true;
    }

    // Memory follows the committed rows: the worn items out of the world equipment set (their rows went with the mail, so the transaction the core's
    // call appends its own deletes to is never committed), the put away items out of the identity's list; then the core hands them all to the mails
    bool isDetached = true;
    for (auto const& wornPair : wornItems)
    {
        CharacterDatabaseTransaction unusedTrans = CharacterDatabase.BeginTransaction();
        Item* removedItem = player->RemoveWorldEquipmentSetItem(ROWOW_MAP_WORLD, identityID, wornPair.first, unusedTrans);
        if (removedItem != wornPair.second)
            isDetached = false;
    }
    if (isInUse == true && isCarriedMailed == true)
        identity.StowedItems.clear(); // Every one of them is in the mails now (the list and its rows were equal)
    loadedItems.clear(); // The mails' from now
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
        if (identity.IsPageShown == true)
            SendRagnarokPageToClient(player);
        RefreshWorldIdentityLook(player);
    }
    player->FinishClassEquipmentMail(plan);
    LOG_INFO("module.ROWOW", "{} ({}): Ragnarok class {} {} is closed: its identity {} ({}) had its {} worn and {} carried items mailed{}; the identity, its link and its record stay",
        player->GetName(), guid, classID, className, identityID, isInUse == true ? "in use" : "put away", wornItems.size(), carriedItems.size(), isCarriedMailed == true ? "" :
        " (its things were never set apart from the character's bags, carried_set 0: none of them was mailed)");
    links.ClosedMailSaveRequests = 0;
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
        ROWOWJob const* job = GetJob(isMale == true ? stage.StageId : stage.StageIdFemale);
        std::string name = job != nullptr ? job->Name : stage.Name;
        std::replace(name.begin(), name.end(), '_', ' ');
        return name;
    };
    auto getLineEndName = [this, isMale, &getStageName](std::vector<MWClassStage> const& stages)
    {
        std::string endName;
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
            endName = getStageName(*stageIter);
        }
        return endName;
    };

    std::string const notReborn = "A Baby can never be reborn: ";
    if (identity.ClassID != 0)
    {
        std::vector<MWClassStage> const& stages = sMWClassMgr->GetClassStages(MWClassId(MW_WORLD_MIDGARD, identity.ClassID));
        std::string endName = GetJobStepOnClassLine(stages, identity.JobID) >= 0 ? getLineEndName(stages) : std::string();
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
        int32 step = GetJobStepOnClassLine(stages, identity.JobID);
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
