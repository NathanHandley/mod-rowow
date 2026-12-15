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
//
//  MW-DEV4 chunk 37-E6 (MWDevNotes research 37 Revision 1; scratch\lane\37E6-PLAN.md, 37E6-FIT.md; Lane Core scratch\lane\e37\PLAN.md 3.9 and its
//  Lane RO answers): mod-rowow's half of the Secondary experience feed: the credit of a Ragnarok Secondary's share (the handler's
//  CreditClassExperience).  The report (PCGainExp) is in ROWOW_Status.cpp and the veto (OnPlayerCanEarnClassShare) in ROWOW_IdentityScripts.cpp.
//  Lane RO feed50 (Lane Core fa8387a73, Nathan 2026-12-15): the share is a flat MW.Experience.SecondaryShare (50) percent of the Primary's base and
//  job gain, same game only (so only a Ragnarok Primary's award feeds a Ragnarok Secondary); 37-E6's Midgard ordinary-kill baseline
//  (BuildMidgardBaseline, GetMidgardBaseline, the handler's BuildExperienceBaseline) is gone with the core's cross-world conversion

#include "Chat.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWExperience.h"
#include "Player.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "ROWOW.h"

void ROWOWMod::CapClassShare(uint16 jobID, uint32 baseLevel, uint32 jobLevel, uint64& baseExp, uint64& jobExp) const
{
    // D1944, X9: no base at the max base level (the job goes on to its own max); no job at the max job level (feed50 rule 4: a Secondary at its max
    // takes nothing of that part).  XQ12, LC-3: at most MW.Experience.MaxLevelsPerAward of the class's own bar per award (0: no cap; the core leaves an
    // owned class's cap to its module).  The core already took the flat 50% of each, rounded each and kept the at-least-1 rule (D1947)
    float const perAward = sMWExperience->GetMaxLevelsPerAward();
    if (PCIsMaxBaseLevel(jobID, baseLevel) == true)
        baseExp = 0;
    else if (perAward > 0.0f && baseExp != 0)
        if (uint64 const bar = PCNextBaseExp(jobID, baseLevel); bar != 0)
            baseExp = std::min<uint64>(baseExp, std::max<uint64>(1, uint64(double(perAward) * double(bar))));
    if (PCIsMaxJobLevel(jobID, jobLevel) == true)
        jobExp = 0;
    else if (perAward > 0.0f && jobExp != 0)
        if (uint64 const bar = PCNextJobExp(jobID, jobLevel); bar != 0)
            jobExp = std::min<uint64>(jobExp, std::max<uint64>(1, uint64(double(perAward) * double(bar))));
}

void ROWOWMod::SendClassShareLine(Player* player, uint16 jobID, uint64 baseExp, uint64 jobExp)
{
    // D1951 (37E6-PLAN 2.8, I-6): one combat experience line per credit, where WoW's own goes.  Not WoW's "You gain %d experience." pattern, so a
    // combat-log parser never counts it as the body's
    if (baseExp == 0 && jobExp == 0)
        return;
    std::string const jobName = GetJobDisplayName(jobID);
    std::string text;
    if (baseExp != 0 && jobExp != 0)
        text = fmt::format("Your {} gains {} base and {} job experience.", jobName, baseExp, jobExp);
    else if (baseExp != 0)
        text = fmt::format("Your {} gains {} base experience.", jobName, baseExp);
    else
        text = fmt::format("Your {} gains {} job experience.", jobName, jobExp);
    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_COMBAT_XP_GAIN, LANG_UNIVERSAL, nullptr, nullptr, text);
    player->SendDirectMessage(&data);
}

void ROWOWMod::GainIdentityExpOutOfForm(Player* player, ROWOWIdentity& identity, uint64& baseExp, uint64& jobExp)
{
    // 37E6-PLAN 2.4: GainLentExp's halves on the identity in use while it is not the form.  The max level's caps, as PCGainExp's
    if (PCIsMaxBaseLevel(identity) == true)
        baseExp = identity.BaseExp >= ROWOW_MAX_LEVEL_BASE_EXP ? 0 : std::min<uint64>(baseExp, ROWOW_MAX_LEVEL_BASE_EXP - identity.BaseExp);
    if (PCIsMaxJobLevel(identity) == true)
        jobExp = identity.JobExp >= ROWOW_MAX_LEVEL_JOB_EXP ? 0 : std::min<uint64>(jobExp, ROWOW_MAX_LEVEL_JOB_EXP - identity.JobExp);
    // Never PLAYER_XP: out of the form that is the character's own bar.  The level-up tails are quiet out of the form (ROWOW_Status.cpp)
    if (baseExp != 0)
    {
        identity.BaseExp = uint32(std::min<uint64>(uint64(identity.BaseExp) + baseExp, std::numeric_limits<uint32>::max()));
        if (PCCheckBaseLevelUp(player, identity) == false)
            ReportClassProgress(player, identity); // Its base exp is its Ragnarok class record's (the Secondary's)
    }
    if (jobExp != 0)
    {
        identity.JobExp = uint32(std::min<uint64>(uint64(identity.JobExp) + jobExp, std::numeric_limits<uint32>::max()));
        PCCheckJobLevelUp(player, identity);
    }
    if (baseExp != 0 || jobExp != 0)
    {
        SendROStatusToClient(player); // R7a's out-of-form gate decides (I-4)
        MarkROProgression(player);
    }
}

uint64 ROWOWMod::CreditClassExperience(Player* player, uint8 slot, uint16 classID, uint64 baseExp, uint64 jobExp, uint8 source)
{
    // 37E6-PLAN 2.3 (Lane Core PLAN 3.6/3.9 A4): the Secondary only; memory only, apart from the E6 rule's async write.  feed50: baseExp and jobExp
    // are already the flat SecondaryShare percent (50) of the Ragnarok Primary's base and job award (no conversion); only the caps below apply.
    // A job-only credit returns 0 (the base taken): the core only logs it
    if (IsEnabled == false || player == nullptr || slot != MW_CLASS_SLOT_SECONDARY || (baseExp == 0 && jobExp == 0))
        return 0;
    ObjectGuid::LowType const identityID = GetClassLinkInMemory(player, classID);
    if (identityID == 0)
    {
        LOG_DEBUG("module.ROWOW", "{} ({}): the Ragnarok Secondary {}'s share ({} base, {} job, source {}) is dropped: no identity is linked to it in memory",
            player->GetName(), player->GetGUID().GetCounter(), classID, baseExp, jobExp, uint32(source));
        return 0;
    }

    ROWOWIdentity* body = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
    if (body != nullptr && body->IdentityID == identityID)
    {
        // Descope (DIRECTION 2026-12-15): dormant. A Ragnarok Secondary under another game's Primary (37-E6 cross-game) is refused by C1, and the core feed is same game only; kept, not reverted
        // The identity in use (a Primary of another game: R3 makes the Secondary's link the one in use).  GainLentExp's gates: the login checked and
        // accepted and the identity read; otherwise HELD (its next save writes its memory, so SQL here would be a second writer)
        ROWOWLoginRefusal const* refusal = player->CustomData.Get<ROWOWLoginRefusal>("ROWOWLoginRefusal");
        bool const isLoginAccepted = refusal != nullptr && refusal->IsChecked == true && refusal->IsRefused == false;
        if (isLoginAccepted == false || body->IsLoaded == false || body->AreRowsLoaded == false)
        {
            LOG_DEBUG("module.ROWOW", "{} ({}): the Ragnarok Secondary {}'s share for identity {} in use is held (the login or the identity is not ready): "
                "nothing written", player->GetName(), player->GetGUID().GetCounter(), classID, identityID);
            return 0;
        }
        if (body->IsInForm == true)
        {
            // The Secondary is never the body in the form (the form is the Primary's)
            LOG_ERROR("module.ROWOW", "{} ({}): the Ragnarok Secondary {}'s share names identity {}, the body in the form: nothing credited",
                player->GetName(), player->GetGUID().GetCounter(), classID, identityID);
            return 0;
        }
        CapClassShare(body->JobID, body->BaseLevel, body->JobLevel, baseExp, jobExp);
        uint16 const jobID = body->JobID; // Before a job level-up's tail
        GainIdentityExpOutOfForm(player, *body, baseExp, jobExp);
        SendClassShareLine(player, jobID, baseExp, jobExp);
        return baseExp;
    }

    // The body's lent part (a Ragnarok Primary's Ragnarok Secondary, D2011): capped from its own bars, then GainLentExp (which applies the max caps again)
    ROWOWIdentity const* lent = body != nullptr && body->Lent != nullptr && body->Lent->IdentityID == identityID ? body->Lent.get() : nullptr;
    uint16 jobID = ROWOW_JOB_NOVICE;
    if (lent != nullptr)
    {
        CapClassShare(lent->JobID, lent->BaseLevel, lent->JobLevel, baseExp, jobExp);
        jobID = lent->JobID;
        if (baseExp == 0 && jobExp == 0)
            return 0;
    }
    switch (GainLentExp(player, identityID, baseExp, jobExp))
    {
        case ROWOW_LENT_EXP_CREDITED:
            SendClassShareLine(player, jobID, baseExp, jobExp);
            return baseExp;
        case ROWOW_LENT_EXP_HELD:
            // A detached part, one not made, or a login not accepted yet: dropped on purpose (SHARED: a loaded detached part is not credited)
            LOG_DEBUG("module.ROWOW", "{} ({}): the Ragnarok Secondary {}'s share for identity {} is held (detached, not made or the login not accepted): "
                "nothing written", player->GetName(), player->GetGUID().GetCounter(), classID, identityID);
            return 0;
        case ROWOW_LENT_EXP_NOT_LOADED:
        default:
            break;
    }

    // Not in memory: B23's E6 rule (ROWOW.h, ROWOWLentExpResult).  Capped from the identity's in-memory summary (read as is: never loaded here, no DB
    // read on the map thread); no summary, no write.  The summary is not bumped (I-2): it catches up at the next load or put away
    ROWOWIdentitySummaries const* summaries = player->CustomData.Get<ROWOWIdentitySummaries>("ROWOWIdentitySummaries");
    ROWOWIdentitySummary const* summary = nullptr;
    if (summaries != nullptr && summaries->IsLoaded == true)
        if (auto summaryIter = summaries->ByID.find(identityID); summaryIter != summaries->ByID.end())
            summary = &summaryIter->second;
    if (summary == nullptr)
    {
        LOG_DEBUG("module.ROWOW", "{} ({}): the Ragnarok Secondary {}'s share for identity {} (not in memory) is dropped: no summary to cap it from",
            player->GetName(), player->GetGUID().GetCounter(), classID, identityID);
        return 0;
    }
    ROWOWIdentityFacts const& facts = summary->Facts;
    CapClassShare(facts.JobID, facts.BaseLevel, facts.JobLevel, baseExp, jobExp);
    if (baseExp == 0 && jobExp == 0)
        return 0;
    // Relative, never read first, never an absolute value; the async queue only (it lands after any lent or swap commit queued for that identity and
    // before its next read: every load point flushes, WorkerThreads = 1).  No level-up and no report: the next load corrects the record (B23-F)
    CharacterDatabase.Execute("UPDATE `mod_rowow_identity` SET `base_exp` = LEAST(`base_exp` + {}, 4294967295), `job_exp` = LEAST(`job_exp` + {}, 4294967295) "
        "WHERE `guid` = {}", baseExp, jobExp, identityID);
    LOG_DEBUG("module.ROWOW", "{} ({}): the Ragnarok Secondary {}'s share for identity {} (not in memory): +{} base, +{} job by the E6 rule",
        player->GetName(), player->GetGUID().GetCounter(), classID, identityID, baseExp, jobExp);
    SendClassShareLine(player, facts.JobID, baseExp, jobExp);
    return baseExp;
}
