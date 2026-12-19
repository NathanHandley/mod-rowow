//  Author: Nathan Handley (nathanhandley@protonmail.com)
//  Copyright (c) 2026 Nathan Handley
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

// MW-DEV chunk 35-R1b (35R1b-PLAN, 35R1b-DESIGN-CHECK; research 35 D1821; LAYOUT-0x57C-v1): the Ragnarok rows of the Progression summary
// (SMSG_MW_PROGRESSION_SUMMARY, 0x57C).  The core builds a row for every seated class and gives a Ragnarok class (its world owns its progress) its
// record's xp and xpForNext 0; this fills, on every seated Midgard class's row:
// - kind 5 (MW_PROGRESSION_KIND_RAGNAROK_SKILLS): count the skill points of the class's identity; flags 1|8 (can spend, a green badge added to the
//   total) when they can be spent now (CanSpendROSkillsNow) and there are some, 0 when that identity can spend but has none, 2 (read-only) in every
//   other case (the identity in use out of the form, a pair's other class, an identity not made, no link).  Never 8 without 1 (Lane UI, Q3)
// - xp/xpForNext: base exp and the exp to the next base level; jobXp/jobXpForNext and jobLevel: the same for the job.  At the top level the pair
//   is 0/0 (the layout's rule: PCNext*Exp gives the cap there, not a next level).  A row with no source keeps the core's xp and xpForNext
// The source of a row is its class's link (never GetActiveROClassID, which is wrong while a swap waits): the identity in use when the link is it,
// else the link's summary (ROWOWIdentitySummaries, kept at every put away).  Memory only (CustomData.Get): the hook runs on the player's map thread
// (the world thread for .mwinv progression), at most once a second; it never loads, reads the database, sends or marks (a mark made in the hook is
// cleared after the build).  The writers mark instead (MarkROProgression): see the BUILD file's mark table (35R1b-BUILD.md)
// Also here: .ro skills <classKey>, the read-only tree of a class whose identity is not in use (ROWOWSKILLVIEW, below)

#include "Chat.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWProgression.h"
#include "Player.h"
#include "QueryResult.h"
#include "ScriptMgr.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "ROWOW.h"
#include "ROWOW_Script.h"

#include <cctype>
#include <limits>
#include <memory>

void ROWOWMod::MarkROProgression(Player* player) const
{
    if (player == nullptr || IsEnabled == false)
        return;
    player->MarkProgressionSummaryDirty();
}

bool ROWOWMod::CanSpendROSkillsNow(Player* player, ROWOWIdentity const& identity) const
{
    // The one predicate (35R1b-PLAN 2.1): the identity made (never the empty one), the active Ragnarok class's, no identity select or form entry
    // waiting (the identity in use may change at the next session update).  MW-DEV chunk 31-B23 (B23-PLAN section 0 item 1, 8.2; O-140, "editable
    // anywhere"): the IsInForm term is dropped, the out-of-form spend is in.  Memory only (the links by CustomData.Get)
    if (IsEnabled == false || player == nullptr || identity.Exists == false || identity.IdentityID == 0 || identity.ClassID == 0 ||
        identity.ClassID != GetActiveROClassID(player))
        return false;
    ROWOWClassLinks const* links = GetClassLinksInMemory(player);
    return links != nullptr && links->IsIdentitySelectPending == false && links->IsFormEntryPending == false;
}

bool ROWOWMod::CanSpendLentSkillsNow(Player* player, ROWOWIdentity const& body) const
{
    // MW-DEV chunk 31-B23 (B23-PLAN section 0 item 2, 8.3): the body spendable now, and its lent part made, attached, the seated Secondary's class
    // (record key and class: GetLiveLentClassKey, which also asks no lent select waiting), and the core still lends it.  Memory only
    if (CanSpendROSkillsNow(player, body) == false || GetLiveLentClassKey(player, body) == 0)
        return false;
    return player->IsClassLent(MW_CLASS_SLOT_SECONDARY) == true;
}

void ROWOWMod::FillROProgressionSummary(Player* player, MWProgressionSummary& summary) const
{
    if (IsEnabled == false || player == nullptr)
        return;
    // A refused login: nothing of the module runs for it.  Read from memory (IsLoginRefused may read the database at its first call); not decided yet:
    // nothing either (the login decides it before the first send)
    ROWOWLoginRefusal const* refusal = player->CustomData.Get<ROWOWLoginRefusal>("ROWOWLoginRefusal");
    if (refusal == nullptr || refusal->IsChecked == false || refusal->IsRefused == true)
        return;
    // Design check S1: AreRowsLoaded, not IsLoaded (set before the rows are read)
    ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    ROWOWClassLinks const* links = GetClassLinksInMemory(player);
    ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
    if (identity == nullptr || identity->IsLoaded == false || identity->AreRowsLoaded == false || links == nullptr || summaries == nullptr ||
        summaries->IsLoaded == false)
        return;

    for (MWProgressionClass& row : summary.classes)
    {
        // The seated classes only (slot 1 Primary, 2 Secondary): the Bonus is never a Ragnarok class, and no dormant row is listed for Ragnarok (D1806)
        if (row.world != MW_WORLD_MIDGARD || (row.slot != MW_PROGRESSION_SLOT_PRIMARY && row.slot != MW_PROGRESSION_SLOT_SECONDARY))
            continue;
        // Design check S2: the row's key is the record's class key; the class id is the seated slot's (equal for Midgard today, never assumed)
        MWActiveClass const& active = row.slot == MW_PROGRESSION_SLOT_PRIMARY ? player->GetPrimaryClass() : player->GetSecondaryClass();
        if (active.IsSet() == false || active.cls.world != MW_WORLD_MIDGARD || active.key != row.classKey)
            continue;
        uint16 const classID = active.cls.id;
        ObjectGuid::LowType const linkID = GetClassLinkInMemory(player, classID);

        // The source: the identity in use (memory), else the link's summary, else none.  MW-DEV chunk 31-B23 (B23-PLAN section 0 item 3): the Secondary
        // row of a lent pair is the lent part, from memory (no summary lag)
        bool const isInUse = linkID != 0 && linkID == identity->IdentityID && identity->Exists == true;
        ROWOWIdentity const* lent = row.slot == MW_PROGRESSION_SLOT_SECONDARY && isInUse == false && linkID != 0 && identity->Lent != nullptr &&
            identity->Lent->IdentityID == linkID && identity->Lent->Exists == true ? identity->Lent.get() : nullptr;
        ROWOWIdentitySummary const* source = nullptr;
        if (isInUse == false && lent == nullptr && linkID != 0)
        {
            auto summaryIter = summaries->ByID.find(linkID);
            if (summaryIter != summaries->ByID.end() && linkID != identity->IdentityID)
                source = &summaryIter->second;
        }

        MWProgressionSystem& system = row.GetOrAddSystem(MW_PROGRESSION_KIND_RAGNAROK_SKILLS);
        system.count = 0;
        system.flags = MW_PROGRESSION_FLAG_READ_ONLY;
        if (isInUse == false && lent == nullptr && source == nullptr)
            continue; // No link, or an identity not made: count 0, read-only, the job fields 0, the core's xp and xpForNext

        ROWOWIdentity const* memory = isInUse == true ? identity : lent;
        uint16 const jobID = memory != nullptr ? memory->JobID : source->Facts.JobID;
        uint32 const baseLevel = memory != nullptr ? memory->BaseLevel : source->Facts.BaseLevel;
        uint32 const baseExp = memory != nullptr ? memory->BaseExp : source->Facts.BaseExp;
        uint32 const jobLevel = memory != nullptr ? memory->JobLevel : source->Facts.JobLevel;
        uint32 const jobExp = memory != nullptr ? memory->JobExp : source->JobExp;
        uint32 const skillPoints = memory != nullptr ? memory->SkillPoints : source->SkillPoints;

        system.count = uint16(std::min<uint32>(skillPoints, 0xFFFF));
        if ((isInUse == true && CanSpendROSkillsNow(player, *identity) == true) || (lent != nullptr && CanSpendLentSkillsNow(player, *identity) == true))
            system.flags = skillPoints > 0 ? uint8(MW_PROGRESSION_FLAG_CAN_SPEND | MW_PROGRESSION_FLAG_ADDS_TO_TOTAL) : uint8(0);

        if (PCIsMaxBaseLevel(jobID, baseLevel) == true)
        {
            row.xp = 0;
            row.xpForNext = 0;
        }
        else
        {
            row.xp = baseExp;
            row.xpForNext = uint32(std::min<uint64>(PCNextBaseExp(jobID, baseLevel), std::numeric_limits<uint32>::max()));
        }
        if (PCIsMaxJobLevel(jobID, jobLevel) == true)
        {
            row.jobXp = 0;
            row.jobXpForNext = 0;
        }
        else
        {
            row.jobXp = jobExp;
            row.jobXpForNext = uint32(std::min<uint64>(PCNextJobExp(jobID, jobLevel), std::numeric_limits<uint32>::max()));
        }
        row.jobLevel = uint8(std::min<uint32>(jobLevel, 255));
    }
}

// MW-DEV chunk 35-R1b (35R1b-PLAN 2.3; 35R1b-DESIGN-CHECK MUST-1, MUST-2, S-3, S-4, S-6, N-3, N-4): .ro skills <classKey>, the read-only tree of a seated
// Ragnarok class, under its own prefix (ROWOWSKILLVIEW: "H<tab><classKey><tab><state>", then for state 1 the B, S... and E parts of ROWOWSKILLS).  Bare
// .ro skills is unchanged: ROWOWSKILLS stays the live tree in the form (FrameXML's spell book and the addon's live tree and plan read it).
// - The client names a class key, never an identity: the key must be a seated Midgard class's (Primary or Secondary), resolved to its class id and
//   link here (H 3 otherwise).
// - The identity in use: its tree from memory (a copy of the values the tree reads into a scratch identity).  Another (a Midgard pair's other class):
//   its three tables read (CharacterDatabase.AsyncQuery, the session's query callbacks), after its put away's commit when that is still queued
//   (ROWOWSkillViewShared::PendingPutAwayCommits, SwapIdentityInUse's AfterComplete: Lane Core Q4 b, never the queue's order).
// - Read-only: the scratch identity is a heap object of this file, never in CustomData, never saved (SaveIdentity reads CustomData only), never put in
//   use; the live identity is only read.  No REPLACE, UPDATE or DELETE on any path here.
// - One request in flight per player; one that comes during it is answered after it (the last key wins).  Every callback re-finds the player by its
//   session and GUID, in the world and not logging out, and its state by the shared object it holds (a relog makes another): else it sends nothing
//   and only clears what it held (the client asks again after its own timeout)
namespace
{
    void SendViewAddonMessage(Player* player, std::string const& message)
    {
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_ADDON, nullptr, nullptr, message);
        player->SendDirectMessage(&data);
    }

    void SendSkillViewHeader(Player* player, uint32 classKey, uint8 state)
    {
        SendViewAddonMessage(player, fmt::format("{}\tH\t{}\t{}", ROWOW_SKILL_VIEW_PREFIX, classKey, uint32(state)));
    }

    std::string ToLowerText(std::string text)
    {
        for (char& curChar : text)
            curChar = char(tolower((unsigned char)curChar));
        return text;
    }

    // The variables the tree reads (PCCalcSkillTree, GetSkillUpLimitPoints, IsSkillPermGranted): jobchange_level, the Plagiarism copy (design check S-3)
    // and granted_skill_<id>.  The query selects the same set (a prefix compare, no LIKE); this repeats it on the rows read.  MW-DEV chunk 31-B23: the
    // test is ROWOWMod::IsSkillTreeVariableName (below), which the lent part's load (LoadLentIdentity) shares
    bool IsTreeVariableName(std::string const& lowerName)
    {
        return ROWOWMod::IsSkillTreeVariableName(lowerName);
    }

    // From memory only (IsLoginRefused may read the database at its first call): true when decided and not refused
    bool IsLoginAcceptedInMemory(Player const* player)
    {
        ROWOWLoginRefusal const* refusal = player->CustomData.Get<ROWOWLoginRefusal>("ROWOWLoginRefusal");
        return refusal != nullptr && refusal->IsChecked == true && refusal->IsRefused == false;
    }

    // The player a callback may answer: the session's, the same character, in the world, not logging out, and its view state still the one the callback
    // holds (design check N-3: the session's player, not ObjectAccessor; S-6 a: a relog's new Player has another state).  Null otherwise
    Player* GetSkillViewPlayer(WorldSession* session, ObjectGuid guid, std::shared_ptr<ROWOWSkillViewShared> const& shared)
    {
        Player* player = session != nullptr ? session->GetPlayer() : nullptr;
        if (player == nullptr || player->GetGUID() != guid || player->IsInWorld() == false || session->PlayerLogout() == true)
            return nullptr;
        ROWOWSkillViewState const* state = player->CustomData.Get<ROWOWSkillViewState>("ROWOWSkillViewState");
        return state != nullptr && state->Shared == shared ? player : nullptr;
    }

    // One read of a not-in-use identity: the three results, any order; the last one finishes (design check S-4)
    struct ROWOWSkillViewRead
    {
        uint32 Seq = 0;
        uint32 ClassKey = 0;
        uint16 ClassID = 0;
        ObjectGuid::LowType IdentityID = 0;
        uint8 DoneCount = 0;
        QueryResult IdentityRow;
        QueryResult SkillRows;
        QueryResult VariableRows;
    };

    void StartSkillViewRequest(Player* player, uint32 classKey);

    // The tree of a scratch identity, after its header
    void SendScratchTree(Player* player, ROWOWIdentity& scratch, uint32 classKey)
    {
        ROWOW->PCCalcSkillTree(scratch);
        SendSkillViewHeader(player, classKey, ROWOW_SKILL_VIEW_TREE);
        ROWOW->SendSkillsToClient(player, scratch, true, ROWOW_SKILL_VIEW_PREFIX);
    }

    // The request in flight is done (answered, or dropped): the next one, if one came during it.  Only for the live state (the caller checked)
    void EndSkillViewRequest(Player* player, std::shared_ptr<ROWOWSkillViewShared> const& shared)
    {
        shared->IsReading = false;
        shared->WaitingKey = 0;
        shared->WaitingClassID = 0;
        shared->WaitingID = 0;
        uint32 const queuedKey = shared->QueuedKey;
        shared->QueuedKey = 0;
        if (player != nullptr && queuedKey != 0)
            StartSkillViewRequest(player, queuedKey);
    }

    // The three results: re-checked against memory now (the link may have changed, or the identity come into use, since the read was queued)
    void FinishSkillViewRead(WorldSession* session, ObjectGuid guid, std::shared_ptr<ROWOWSkillViewShared> const& shared, std::shared_ptr<ROWOWSkillViewRead> const& read)
    {
        if (shared->IsReading == false || shared->ReadSeq != read->Seq)
            return; // Another request's (a stale one was let go: ROWOW_SKILL_VIEW_READ_STALE_MS)
        Player* player = GetSkillViewPlayer(session, guid, shared);
        if (player == nullptr)
        {
            // Gone, out of the world for a moment (a far teleport) or logging out: nothing is sent; the state is free again, and the client asks again
            shared->IsReading = false;
            shared->QueuedKey = 0;
            shared->WaitingID = 0;
            return;
        }
        ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        bool const isStillValid = ROWOW->IsEnabled == true && IsLoginAcceptedInMemory(player) == true && identity != nullptr && identity->AreRowsLoaded == true &&
            ROWOW->GetClassLinkInMemory(player, read->ClassID) == read->IdentityID && identity->IdentityID != read->IdentityID;
        if (isStillValid == false)
            SendSkillViewHeader(player, read->ClassKey, ROWOW_SKILL_VIEW_BUSY); // Changed under the read: ask again (the in-use path answers then)
        else if (read->IdentityRow == nullptr)
        {
            // No row.  A made identity has a summary exactly while its row exists (only the identity in use is ever reset), so with its summary still
            // here the read failed (S-4: a failed query and an empty one both come back null): "busy", never "not made" for a made identity
            ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
            if (summaries != nullptr && summaries->ByID.find(read->IdentityID) != summaries->ByID.end())
            {
                LOG_ERROR("module.ROWOW", "ROWOWMod .ro skills {}: {} ({})'s read of made identity {} came back with no row; nothing shown, the client asks again",
                    read->ClassKey, player->GetName(), player->GetGUID().GetCounter(), read->IdentityID);
                SendSkillViewHeader(player, read->ClassKey, ROWOW_SKILL_VIEW_BUSY);
            }
            else
                SendSkillViewHeader(player, read->ClassKey, ROWOW_SKILL_VIEW_NOT_MADE);
        }
        else if (read->SkillRows == nullptr || read->VariableRows == nullptr)
        {
            // Both are anchored on the identity's row (a LEFT JOIN from it): with that row there, each gives at least one row unless its query failed.
            // So a null here is a failed read, never "no skills": no tree that could be wrong (design check S-4)
            LOG_ERROR("module.ROWOW", "ROWOWMod .ro skills {}: {} ({})'s read of identity {} came back incomplete (skills {}, variables {}); nothing shown, the client asks again",
                read->ClassKey, player->GetName(), player->GetGUID().GetCounter(), read->IdentityID, read->SkillRows != nullptr ? "read" : "missing",
                read->VariableRows != nullptr ? "read" : "missing");
            SendSkillViewHeader(player, read->ClassKey, ROWOW_SKILL_VIEW_BUSY);
        }
        else
        {
            std::unique_ptr<ROWOWIdentity> scratch = std::make_unique<ROWOWIdentity>();
            scratch->CharacterGUID = player->GetGUID().GetCounter(); // PCIsTaekwonRanker reads the character's (fame's lists name the character)
            scratch->IdentityID = read->IdentityID;
            scratch->ClassID = read->ClassID;
            scratch->Exists = true;
            Field* rowFields = read->IdentityRow->Fetch();
            scratch->JobID = rowFields[0].Get<uint16>();
            scratch->BaseLevel = rowFields[1].Get<uint8>();
            scratch->JobLevel = rowFields[2].Get<uint8>();
            scratch->SkillPoints = rowFields[3].Get<uint16>();
            do
            {
                Field* skillFields = read->SkillRows->Fetch();
                if (skillFields[1].IsNull() == false && skillFields[2].Get<uint16>() > 0)
                    scratch->SkillLevelsByID[skillFields[1].Get<uint16>()] = skillFields[2].Get<uint16>();
            } while (read->SkillRows->NextRow());
            do
            {
                Field* variableFields = read->VariableRows->Fetch();
                if (variableFields[1].IsNull() == true)
                    continue;
                std::string const name = ToLowerText(variableFields[1].Get<std::string>());
                if (IsTreeVariableName(name) == true)
                    scratch->Variables.Set(name, 0, ROWOWScriptValue::FromNumber(variableFields[2].Get<int64>()));
            } while (read->VariableRows->NextRow());
            SendScratchTree(player, *scratch, read->ClassKey);
            LOG_DEBUG("module.ROWOW", "ROWOWMod .ro skills {}: {} ({}) was sent identity {}'s read-only tree (read, job {}, {} skills)", read->ClassKey, player->GetName(),
                player->GetGUID().GetCounter(), read->IdentityID, scratch->JobID, scratch->SkillLevelsByID.size());
        } // (The scratch goes here: nothing of it was kept)
        EndSkillViewRequest(player, shared);
    }

    // The three reads, queued at once on the characters queue; each callback (the session's) stores its result, the last one finishes.  MUST-2: every
    // column backticked (`index` is a reserved word); granted_skill_ by LEFT(name, 14) = ..., no LIKE, so sql_mode's backslash rule does not
    // matter (fix batch, REVIEW N-3).  The skills' and variables' reads are anchored on the identity's
    // row (LEFT JOIN from it), so a missing result there means a failed read (S-4).  Never account variables, stats, gear, zeny or positions
    void IssueSkillViewRead(Player* player, std::shared_ptr<ROWOWSkillViewShared> const& shared, uint32 classKey, uint16 classID, ObjectGuid::LowType identityID)
    {
        WorldSession* session = player->GetSession();
        ObjectGuid const guid = player->GetGUID();
        std::shared_ptr<ROWOWSkillViewRead> read = std::make_shared<ROWOWSkillViewRead>();
        read->Seq = shared->ReadSeq;
        read->ClassKey = classKey;
        read->ClassID = classID;
        read->IdentityID = identityID;
        auto onResult = [session, guid, shared, read](QueryResult& slot, QueryResult result)
        {
            slot = std::move(result);
            if (++read->DoneCount == 3)
                FinishSkillViewRead(session, guid, shared, read);
        };
        session->GetQueryProcessor().AddCallback(CharacterDatabase.AsyncQuery(fmt::format(
            "SELECT `job`, `base_level`, `job_level`, `skill_points` FROM `mod_rowow_identity` WHERE `guid` = {}", identityID)).WithCallback(
            [onResult, read](QueryResult result) { onResult(read->IdentityRow, std::move(result)); }));
        session->GetQueryProcessor().AddCallback(CharacterDatabase.AsyncQuery(fmt::format(
            "SELECT i.`guid`, s.`skill_id`, s.`level` FROM `mod_rowow_identity` i LEFT JOIN `mod_rowow_identity_skill` s ON s.`guid` = i.`guid` AND s.`level` > 0 "
            "WHERE i.`guid` = {}", identityID)).WithCallback(
            [onResult, read](QueryResult result) { onResult(read->SkillRows, std::move(result)); }));
        session->GetQueryProcessor().AddCallback(CharacterDatabase.AsyncQuery(fmt::format(
            "SELECT i.`guid`, v.`name`, v.`value` FROM `mod_rowow_identity` i LEFT JOIN `mod_rowow_identity_variable` v ON v.`guid` = i.`guid` AND v.`index` = 0 AND "
            "(LOWER(v.`name`) IN ('jobchange_level', 'clone_skill', 'clone_skill_lv') OR LOWER(LEFT(v.`name`, 14)) = 'granted_skill_') WHERE i.`guid` = {}", identityID)).WithCallback(
            [onResult, read](QueryResult result) { onResult(read->VariableRows, std::move(result)); }));
    }

    // A request: answered at once (H 2-5, or the identity in use's tree), or a read started (or queued behind the one in flight).  The world thread (the
    // command) or a callback (the next queued request): memory only, the state already made
    void StartSkillViewRequest(Player* player, uint32 classKey)
    {
        if (ROWOW->IsEnabled == false || IsLoginAcceptedInMemory(player) == false)
        {
            // Fix batch (REVIEW N-4): 5 only for the module off or a refused login; a refusal not decided yet is "busy" (the client asks again)
            ROWOWLoginRefusal const* refusal = player->CustomData.Get<ROWOWLoginRefusal>("ROWOWLoginRefusal");
            bool const isUndecided = ROWOW->IsEnabled == true && (refusal == nullptr || refusal->IsChecked == false);
            SendSkillViewHeader(player, classKey, isUndecided == true ? ROWOW_SKILL_VIEW_BUSY : ROWOW_SKILL_VIEW_OFF);
            return;
        }
        ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        ROWOWClassLinks const* links = ROWOW->GetClassLinksInMemory(player);
        ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
        ROWOWSkillViewState* state = player->CustomData.Get<ROWOWSkillViewState>("ROWOWSkillViewState");
        if (identity == nullptr || identity->IsLoaded == false || identity->AreRowsLoaded == false || links == nullptr || summaries == nullptr ||
            summaries->IsLoaded == false || state == nullptr)
        {
            SendSkillViewHeader(player, classKey, ROWOW_SKILL_VIEW_BUSY);
            return;
        }
        // Step 1 (design check S-2): a seated Midgard class's key, compared as the record's key (no cast: 99999 is no class), to its class id
        uint16 classID = 0;
        for (MWActiveClass const* slot : { &player->GetPrimaryClass(), &player->GetSecondaryClass() })
            if (classKey != 0 && slot->IsSet() && slot->cls.world == MW_WORLD_MIDGARD && slot->key == classKey)
                classID = slot->cls.id;
        ObjectGuid::LowType const linkID = classID != 0 ? ROWOW->GetClassLinkInMemory(player, classID) : 0;
        if (linkID == 0)
        {
            SendSkillViewHeader(player, classKey, ROWOW_SKILL_VIEW_NOT_SEATED);
            return;
        }
        // Step 2: the identity in use, from memory.  (35-R1b BUILD deviation D1: no "busy" while an identity select or form entry waits: the values in
        // memory are that identity's own either way, and the answer is never stuck behind a long form entry wait, design check S-6 b)
        if (linkID == identity->IdentityID)
        {
            if (identity->Exists == false)
            {
                SendSkillViewHeader(player, classKey, ROWOW_SKILL_VIEW_NOT_MADE);
                return;
            }
            std::unique_ptr<ROWOWIdentity> scratch = std::make_unique<ROWOWIdentity>();
            scratch->CharacterGUID = player->GetGUID().GetCounter();
            scratch->IdentityID = identity->IdentityID;
            scratch->ClassID = classID;
            scratch->Exists = true;
            scratch->JobID = identity->JobID;
            scratch->BaseLevel = identity->BaseLevel;
            scratch->JobLevel = identity->JobLevel;
            scratch->SkillPoints = identity->SkillPoints;
            scratch->SkillLevelsByID = identity->SkillLevelsByID;
            scratch->Variables = identity->Variables;
            SendScratchTree(player, *scratch, classKey);
            return;
        }
        // MW-DEV chunk 31-B23 (B23-PLAN 8.4, C6; design check N3): step 2b, the body's lent part (detached or not, as D1), from memory: no read, so a part
        // loaded or just changed is never answered from a stale row.  Its tree at the body's base level (Q3).  A part not made: H 2
        if (identity->Lent != nullptr && linkID == identity->Lent->IdentityID)
        {
            ROWOWIdentity const& lent = *identity->Lent;
            if (lent.Exists == false)
            {
                SendSkillViewHeader(player, classKey, ROWOW_SKILL_VIEW_NOT_MADE);
                return;
            }
            std::unique_ptr<ROWOWIdentity> scratch = std::make_unique<ROWOWIdentity>();
            scratch->CharacterGUID = player->GetGUID().GetCounter();
            scratch->IdentityID = lent.IdentityID;
            scratch->ClassID = classID;
            scratch->Exists = true;
            scratch->JobID = lent.JobID;
            scratch->BaseLevel = identity->BaseLevel;
            scratch->JobLevel = lent.JobLevel;
            scratch->SkillPoints = lent.SkillPoints;
            scratch->SkillLevelsByID = lent.SkillLevelsByID;
            scratch->Variables = lent.Variables;
            SendScratchTree(player, *scratch, classKey);
            return;
        }
        // Step 3: another identity, made (its summary) or not
        if (summaries->ByID.find(linkID) == summaries->ByID.end())
        {
            SendSkillViewHeader(player, classKey, ROWOW_SKILL_VIEW_NOT_MADE);
            return;
        }
        std::shared_ptr<ROWOWSkillViewShared> const shared = state->Shared;
        uint32 const now = getMSTime();
        if (shared->IsReading == true && getMSTimeDiff(shared->ReadStartMS, now) < ROWOW_SKILL_VIEW_READ_STALE_MS)
        {
            shared->QueuedKey = classKey; // Answered after the one in flight
            return;
        }
        if (shared->IsReading == true)
            LOG_DEBUG("module.ROWOW", "ROWOWMod .ro skills {}: {} ({})'s request {} was in flight for {} ms; a new one goes", classKey, player->GetName(),
                player->GetGUID().GetCounter(), shared->ReadSeq, getMSTimeDiff(shared->ReadStartMS, now));
        shared->IsReading = true;
        shared->ReadSeq++;
        shared->ReadStartMS = now;
        shared->QueuedKey = 0;
        shared->WaitingID = 0;
        auto pendingIter = shared->PendingPutAwayCommits.find(linkID);
        if (pendingIter != shared->PendingPutAwayCommits.end() && pendingIter->second > 0)
        {
            // Its put away's save is still queued: the read goes from that commit's AfterComplete (NoteROPutAwayCommitDone)
            shared->WaitingKey = classKey;
            shared->WaitingClassID = classID;
            shared->WaitingID = linkID;
            LOG_DEBUG("module.ROWOW", "ROWOWMod .ro skills {}: {} ({})'s read of identity {} waits for its put away's commit", classKey, player->GetName(),
                player->GetGUID().GetCounter(), linkID);
            return;
        }
        IssueSkillViewRead(player, shared, classKey, classID, linkID);
    }
}

bool ROWOWMod::IsSkillTreeVariableName(std::string const& lowerName)
{
    // MW-DEV chunk 35-R1b's set (moved here by MW-DEV chunk 31-B23, unchanged): jobchange_level, the Plagiarism pair and granted_skill_<id>
    return lowerName == "jobchange_level" || lowerName == ToLowerText(ROWOW_SKILL_VAR_PLAGIARISM) || lowerName == ToLowerText(ROWOW_SKILL_VAR_PLAGIARISM_LV) ||
        lowerName.rfind("granted_skill_", 0) == 0;
}

void ROWOWMod::RequestROSkillView(Player* player, uint32 classKey)
{
    // The command's, the world thread: the state is made here (design check N-4), so a callback on a map thread never adds to CustomData
    if (player == nullptr || player->GetSession() == nullptr)
        return;
    if (IsEnabled == false)
    {
        SendSkillViewHeader(player, classKey, ROWOW_SKILL_VIEW_OFF); // Module off: nothing of the module's state is made or read
        return;
    }
    player->CustomData.GetDefault<ROWOWSkillViewState>("ROWOWSkillViewState");
    StartSkillViewRequest(player, classKey);
}

void ROWOWMod::SendROSkillViewCapability(Player* player)
{
    // .ro sync's: this server answers .ro skills <classKey> (the addon asks only after this line; a server without it gets the old notices)
    if (IsEnabled == true && player != nullptr)
        SendViewAddonMessage(player, fmt::format("{}\tC\t1", ROWOW_SKILL_VIEW_PREFIX));
}

std::shared_ptr<ROWOWSkillViewShared> ROWOWMod::GetROSkillViewShared(Player* player)
{
    // SwapIdentityInUse's, the world thread with the maps idle (it may make the state: N-4)
    return player->CustomData.GetDefault<ROWOWSkillViewState>("ROWOWSkillViewState")->Shared;
}

void ROWOWMod::NoteROPutAwayCommitDone(WorldSession* session, ObjectGuid guid, std::shared_ptr<ROWOWSkillViewShared> const& shared, ObjectGuid::LowType putAwayID,
    bool isCommitted, char const* why)
{
    // The put away's AfterComplete (the session's callbacks: the world thread, or the player's map thread).  The count first, on the object the swap
    // counted on, whatever became of the player (never below 0, never another state's)
    auto pendingIter = shared->PendingPutAwayCommits.find(putAwayID);
    if (pendingIter != shared->PendingPutAwayCommits.end())
    {
        if (pendingIter->second > 1)
            pendingIter->second--;
        else
            shared->PendingPutAwayCommits.erase(pendingIter);
    }
    if (isCommitted == false)
        LOG_ERROR("module.ROWOW", "ROWOWMod::{}: the save of identity {} put away by character {} did not commit (the database logged why)", // (MW-DEV chunk 31-B23,
            why != nullptr ? why : "SwapIdentityInUse", putAwayID, guid.GetCounter()); // design check N5: the counted commit's caller, SwapIdentityInUse for the swap)
    if (shared->IsReading == false || shared->WaitingID != putAwayID || shared->PendingPutAwayCommits.count(putAwayID) != 0)
        return;
    // A view read of that identity waited for this commit: issued now, if the player can still be answered
    uint32 const classKey = shared->WaitingKey;
    uint16 const classID = shared->WaitingClassID;
    shared->WaitingKey = 0;
    shared->WaitingClassID = 0;
    shared->WaitingID = 0;
    Player* player = GetSkillViewPlayer(session, guid, shared);
    if (player == nullptr)
    {
        shared->IsReading = false; // (S-6 a) Nothing sent; the client asks again
        shared->QueuedKey = 0;
        return;
    }
    LOG_DEBUG("module.ROWOW", "ROWOWMod .ro skills {}: the put away commit of identity {} is done; {} ({})'s view read of it is issued", classKey, putAwayID,
        player->GetName(), guid.GetCounter());
    IssueSkillViewRead(player, shared, classKey, classID, putAwayID);
}

class ROWOW_ProgressionPlayerScript : public PlayerScript
{
public:
    ROWOW_ProgressionPlayerScript() : PlayerScript("ROWOW_ProgressionPlayerScript", { PLAYERHOOK_ON_PROGRESSION_SUMMARY,
        PLAYERHOOK_ON_BUILD_CLASS_BOOK, PLAYERHOOK_ON_UPDATE }) { }

    void OnPlayerProgressionSummary(Player* player, MWProgressionSummary& summary) override
    {
        ROWOW->FillROProgressionSummary(player, summary);
    }

    // MW-DEV 68b (PLAN-68b Rev 1c): the class book's Ragnarok part (memory only), and its resend at the update after a mark (ROWOW_ClassHandler.cpp)
    void OnPlayerBuildClassBook(Player* player, MWClassBook& book) override
    {
        ROWOW->FillClassBook(player, book);
    }

    void OnPlayerUpdate(Player* player, uint32 /*p_time*/) override
    {
        ROWOW->UpdateClassBook(player);
    }
};

void AddROWOWProgressionScripts()
{
    new ROWOW_ProgressionPlayerScript();
}
