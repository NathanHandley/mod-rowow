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

#include "DatabaseEnv.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWProgression.h"
#include "Player.h"
#include "ScriptMgr.h"

#include "ROWOW.h"

#include <limits>

void ROWOWMod::MarkROProgression(Player* player) const
{
    if (player == nullptr || IsEnabled == false)
        return;
    player->MarkProgressionSummaryDirty();
}

bool ROWOWMod::CanSpendROSkillsNow(Player* player, ROWOWIdentity const& identity) const
{
    // The one predicate (35R1b-PLAN 2.1): the identity made (never the empty one), the active Ragnarok class's, no identity select or form entry
    // waiting (the identity in use may change at the next session update), and in the form.  O-140 (confirmed "editable anywhere", B23-PLAN Rev 2):
    // B23 drops the IsInForm term when its out-of-form spend lands.  Memory only (the links by CustomData.Get)
    if (IsEnabled == false || player == nullptr || identity.Exists == false || identity.IdentityID == 0 || identity.ClassID == 0 ||
        identity.ClassID != GetActiveROClassID(player))
        return false;
    ROWOWClassLinks const* links = GetClassLinksInMemory(player);
    if (links == nullptr || links->IsIdentitySelectPending == true || links->IsFormEntryPending == true)
        return false;
    return identity.IsInForm == true;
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

        // The source: the identity in use (memory), else the link's summary, else none
        bool const isInUse = linkID != 0 && linkID == identity->IdentityID && identity->Exists == true;
        ROWOWIdentitySummary const* source = nullptr;
        if (isInUse == false && linkID != 0)
        {
            auto summaryIter = summaries->ByID.find(linkID);
            if (summaryIter != summaries->ByID.end() && linkID != identity->IdentityID)
                source = &summaryIter->second;
        }

        MWProgressionSystem& system = row.GetOrAddSystem(MW_PROGRESSION_KIND_RAGNAROK_SKILLS);
        system.count = 0;
        system.flags = MW_PROGRESSION_FLAG_READ_ONLY;
        if (isInUse == false && source == nullptr)
            continue; // No link, or an identity not made: count 0, read-only, the job fields 0, the core's xp and xpForNext

        uint16 const jobID = isInUse == true ? identity->JobID : source->Facts.JobID;
        uint32 const baseLevel = isInUse == true ? identity->BaseLevel : source->Facts.BaseLevel;
        uint32 const baseExp = isInUse == true ? identity->BaseExp : source->Facts.BaseExp;
        uint32 const jobLevel = isInUse == true ? identity->JobLevel : source->Facts.JobLevel;
        uint32 const jobExp = isInUse == true ? identity->JobExp : source->JobExp;
        uint32 const skillPoints = isInUse == true ? identity->SkillPoints : source->SkillPoints;

        system.count = uint16(std::min<uint32>(skillPoints, 0xFFFF));
        if (isInUse == true && CanSpendROSkillsNow(player, *identity) == true)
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

class ROWOW_ProgressionPlayerScript : public PlayerScript
{
public:
    ROWOW_ProgressionPlayerScript() : PlayerScript("ROWOW_ProgressionPlayerScript", { PLAYERHOOK_ON_PROGRESSION_SUMMARY }) { }

    void OnPlayerProgressionSummary(Player* player, MWProgressionSummary& summary) override
    {
        ROWOW->FillROProgressionSummary(player, summary);
    }
};

void AddROWOWProgressionScripts()
{
    new ROWOW_ProgressionPlayerScript();
}
