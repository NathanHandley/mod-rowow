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
//  Lane RO answers): mod-rowow's half of cross-world experience.  Midgard's ordinary-kill baseline (base and job), served to the core through the
//  Midgard handler's BuildExperienceBaseline, and the credit of a Ragnarok Secondary's share (the handler's CreditClassExperience).  The report
//  (PCGainExp) is in ROWOW_Status.cpp and the veto (OnPlayerCanEarnClassShare) in ROWOW_IdentityScripts.cpp

#include "Chat.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWExperience.h"
#include "Player.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "ROWOW.h"

// O-289 (T627): the median over a window of +-2 levels, and above the last level whose window holds at least 10 ordinary monsters a tail at a
// constant number of kills per level (the normal base bar's growth).  Constants, not config (37E6-PLAN 2.10)
#define ROWOW_BASELINE_WINDOW                   2
#define ROWOW_BASELINE_MIN_WINDOW               10
#define ROWOW_BASELINE_TOP_ROW                  99      // MaxBaseLevel: L_b and L_credit never pass it (the core's row 100 reads 99)
#define ROWOW_BASELINE_BAR_JOB                  ROWOW_JOB_ACOLYTE // A first job: the normal base table to 99 (the tail's bar)

namespace
{
    double MedianOf(std::vector<double>& values)
    {
        if (values.empty() == true)
            return 0.0;
        std::sort(values.begin(), values.end());
        size_t const middle = values.size() / 2;
        return (values.size() % 2) == 1 ? values[middle] : (values[middle - 1] + values[middle]) / 2.0;
    }

    struct ROWOWOrdinaryMob
    {
        uint32 Level = 0;
        double BaseExp = 0.0;
        double JobExp = 0.0;
    };
}

void ROWOWMod::BuildMidgardBaseline(char const* why)
{
    // 37E6-PLAN 2.2 (D1935 "ordinary", as read in the world DB): Class NULL (no Boss, Guardian or Battlefield), no Mvp mode, not a gatherable plant (no
    // Ignore* mode set true, Ai not 06; a missing Ai is 06, as LoadBattleData and rAthena read it), BaseExp > 0, and spawned: a mod_rowow_db_mob_spawn
    // line with Amount > 0 and IsBoss 0 (no summon-only or event copy).  Exp at the battle config's base_exp_rate and job_exp_rate, as MobDead pays it.
    // 37E6-REVIEW S1 (FIX1): with Ai defaulting to 06 the eight spawned NULL-Ai monsters (eggs, Pupa, Marine Sphere, Whisper) drop out: 397, not 405
    auto baseline = std::make_shared<ROWOWMidgardBaseline>();
    ROWOWDataTable const* mobTable = GetDataTable(ROWOW_DATA_TABLE_MOB);
    ROWOWDataTable const* spawnTable = GetDataTable("mod_rowow_db_mob_spawn");
    if (IsEnabled == true && mobTable != nullptr && spawnTable != nullptr)
    {
        std::unordered_set<uint32> spawnedMobIDs;
        int32 const spawnMobColumn = spawnTable->GetColumnIndex("MobId");
        int32 const spawnAmountColumn = spawnTable->GetColumnIndex("Amount");
        int32 const spawnBossColumn = spawnTable->GetColumnIndex("IsBoss");
        for (size_t rowIndex = 0; rowIndex < spawnTable->Rows.size(); rowIndex++)
            if (spawnTable->GetInt(rowIndex, spawnAmountColumn, 0) > 0 && spawnTable->GetInt(rowIndex, spawnBossColumn, 0) == 0)
                spawnedMobIDs.insert(uint32(std::max<int64>(0, spawnTable->GetInt(rowIndex, spawnMobColumn, 0))));

        int32 const idColumn = mobTable->GetColumnIndex("Id"); // FIX1: the converter's column is Id (an exact-match lookup: "ID" read every mob as 0, so none was spawned)
        int32 const levelColumn = mobTable->GetColumnIndex("Level");
        int32 const baseColumn = mobTable->GetColumnIndex("BaseExp");
        int32 const jobColumn = mobTable->GetColumnIndex("JobExp");
        int32 const classColumn = mobTable->GetColumnIndex("Class");
        int32 const modesColumn = mobTable->GetColumnIndex("Modes");
        int32 const aiColumn = mobTable->GetColumnIndex("Ai");
        std::vector<ROWOWOrdinaryMob> ordinary;
        for (size_t rowIndex = 0; rowIndex < mobTable->Rows.size(); rowIndex++)
        {
            if (spawnedMobIDs.count(uint32(std::max<int64>(0, mobTable->GetInt(rowIndex, idColumn, 0)))) == 0)
                continue;
            std::string const mobClass = classColumn >= 0 ? mobTable->GetCell(rowIndex, classColumn) : std::string();
            if (mobClass.empty() == false && mobClass != "NULL" && mobClass != "Normal")
                continue;
            // 37E6-REVIEW S2: the Modes list parsed as LoadBattleData parses it; only a mode set true excludes (IgnoreMelee=false does not)
            bool isExcludedMode = false;
            for (auto const& modeField : ROWOWDataTable::ParseMap(modesColumn >= 0 ? mobTable->GetCell(rowIndex, modesColumn) : std::string()))
                if (modeField.second == "true" && (modeField.first == "Mvp" || modeField.first.rfind("Ignore", 0) == 0))
                    isExcludedMode = true;
            if (isExcludedMode == true)
                continue;
            if (mobTable->GetInt(rowIndex, aiColumn, 6) == 6) // 37E6-REVIEW S1: none is 06 (Battle.cpp's MonsterTypeModes lookup)
                continue;
            int64 const level = mobTable->GetInt(rowIndex, levelColumn, 0);
            int64 const baseExp = mobTable->GetInt(rowIndex, baseColumn, 0);
            if (level < 1 || baseExp <= 0)
                continue;
            ROWOWOrdinaryMob mob;
            mob.Level = uint32(level);
            mob.BaseExp = double(baseExp) * BattleConfig.BaseExpRate / 100.0;
            mob.JobExp = double(std::max<int64>(0, mobTable->GetInt(rowIndex, jobColumn, 0))) * BattleConfig.JobExpRate / 100.0;
            ordinary.push_back(mob);
        }
        baseline->OrdinaryCount = uint32(ordinary.size());

        // The window median at each level, and the top: the last level whose window holds ROWOW_BASELINE_MIN_WINDOW monsters
        for (uint32 level = 1; level <= ROWOW_BASELINE_TOP_ROW; level++)
        {
            std::vector<double> bases;
            std::vector<double> jobs;
            for (ROWOWOrdinaryMob const& mob : ordinary)
            {
                if (mob.Level + ROWOW_BASELINE_WINDOW < level || mob.Level > level + ROWOW_BASELINE_WINDOW)
                    continue;
                bases.push_back(mob.BaseExp);
                jobs.push_back(mob.JobExp);
            }
            if (bases.size() >= ROWOW_BASELINE_MIN_WINDOW)
                baseline->TopLevel = level;
            baseline->Base[level] = MedianOf(bases);
            baseline->Job[level] = MedianOf(jobs);
        }

        // Non-decreasing up to the top first (a running max; a level with no value stays 0: the core fills holes and applies override rows), so the
        // tail below grows from the maxed top row (37E6-REVIEW NIT 1)
        double baseMax = 0.0;
        double jobMax = 0.0;
        for (uint32 level = 1; level <= baseline->TopLevel; level++)
        {
            if (baseline->Base[level] > 0.0)
                baseline->Base[level] = baseMax = std::max(baseMax, baseline->Base[level]);
            if (baseline->Job[level] > 0.0)
                baseline->Job[level] = jobMax = std::max(jobMax, baseline->Job[level]);
        }

        // Above the top: a constant number of kills per level, B(L) = B(top) x bar(L) / bar(top) on the normal base table (bar(99) is the max
        // level's sentinel, so 99 takes 98's bar).  The job row keeps the top's job-to-base ratio
        uint32 const top = baseline->TopLevel;
        auto barAt = [this](uint32 level) -> double
        {
            return double(PCNextBaseExp(uint16(ROWOW_BASELINE_BAR_JOB), std::min<uint32>(level, ROWOW_BASELINE_TOP_ROW - 1)));
        };
        double const topBar = top != 0 ? barAt(top) : 0.0;
        if (top != 0 && topBar > 0.0)
            for (uint32 level = top + 1; level <= ROWOW_BASELINE_TOP_ROW; level++)
            {
                double const factor = barAt(level) / topBar;
                baseline->Base[level] = baseline->Base[top] * factor;
                baseline->Job[level] = baseline->Job[top] * factor;
            }

        // Then the rest non-decreasing too (the tail grows with the bar, so this only guards a hole or a top of 0)
        for (uint32 level = baseline->TopLevel + 1; level <= ROWOW_BASELINE_TOP_ROW; level++)
        {
            if (baseline->Base[level] > 0.0)
                baseline->Base[level] = baseMax = std::max(baseMax, baseline->Base[level]);
            if (baseline->Job[level] > 0.0)
                baseline->Job[level] = jobMax = std::max(jobMax, baseline->Job[level]);
        }
    }

    {
        std::lock_guard<std::mutex> guard(MidgardBaselineLock);
        MidgardBaseline = baseline;
    }
    // 37E6-REVIEW S3: an empty baseline loses every Midgard share (each body's KE is 0), so it is an ERROR, not a quiet INFO
    if (IsEnabled == true && (mobTable == nullptr || spawnTable == nullptr || baseline->OrdinaryCount == 0 || baseline->TopLevel == 0))
        LOG_ERROR("module.ROWOW", "Midgard experience baseline ({}): EMPTY ({}{}{} ordinary monsters, top {}): every Ragnarok body's share of a kill is 0 "
            "until it is rebuilt (check the converter's mod_rowow_db_mob and mod_rowow_db_mob_spawn tables and their columns)", why,
            mobTable == nullptr ? "no mod_rowow_db_mob table, " : "", spawnTable == nullptr ? "no mod_rowow_db_mob_spawn table, " : "",
            baseline->OrdinaryCount, baseline->TopLevel);
    // One line (the core logs its own rows, holes and overrides after this)
    LOG_INFO("module.ROWOW", "Midgard experience baseline ({}): {} ordinary monsters, window +-{}, top {} (window of {}+), rows 1-{}: 30 = {:.0f}/{:.0f}, "
        "45 = {:.0f}/{:.0f}, 60 = {:.0f}/{:.0f}, 99 = {:.0f}/{:.0f} (base/job)", why, baseline->OrdinaryCount, ROWOW_BASELINE_WINDOW, baseline->TopLevel,
        ROWOW_BASELINE_MIN_WINDOW, ROWOW_BASELINE_TOP_ROW, baseline->Base[30], baseline->Job[30], baseline->Base[45], baseline->Job[45], baseline->Base[60],
        baseline->Job[60], baseline->Base[99], baseline->Job[99]);
    // No module lock is held here (MWExperience.h's lock contract): the core's writer calls GetMidgardBaseline, which takes MidgardBaselineLock
    sMWExperience->RebuildWorld(MW_WORLD_MIDGARD, "mod-rowow");
}

double ROWOWMod::GetMidgardBaseline(uint8 level, bool job) const
{
    std::shared_ptr<ROWOWMidgardBaseline const> baseline;
    {
        std::lock_guard<std::mutex> guard(MidgardBaselineLock);
        baseline = MidgardBaseline;
    }
    if (baseline == nullptr || level == 0)
        return 0.0;
    uint32 const row = std::min<uint32>(level, ROWOW_BASELINE_TOP_ROW);
    return job == true ? baseline->Job[row] : baseline->Base[row];
}

void ROWOWMod::CapClassShare(uint16 jobID, uint32 baseLevel, uint32 jobLevel, uint64& baseExp, uint64& jobExp) const
{
    // D1944, X9: no base at the max base level (the job goes on to its own max); no job at the max job level.  XQ12, LC-3: at most
    // MW.Experience.MaxLevelsPerAward of the class's own bar per award (0: no cap).  The core already rounded each and kept the at-least-1 rule (D1947)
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
    // 37E6-PLAN 2.3 (Lane Core PLAN 3.6/3.9 A4): the Secondary only; memory only, apart from the E6 rule's async write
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
