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

#include "StringFormat.h"

#include "ROWOW.h"

void AddROWOWWorldScripts();
void AddROWOWCreatureScripts();
void AddROWOWPlayerScripts();
void AddROWOWSkillSpellScripts();
void AddROWOWIdentityScripts();
void AddROWOWBattleScripts();
void AddROWOWItemScripts();
void AddROWOWNpcScripts();
void AddROWOWStorageScripts();
void AddROWOWWaitingRoomScripts();
void AddROWOWFloorItemScripts();
void AddROWOWPartyScripts();
void AddROWOWPetScripts();
void AddROWOWFollowerScripts();
void AddROWOWWorldIdentityScripts();
void AddROWOWReturnTetherScripts();
void AddROWOWFamilyScripts();
void AddROWOWContentScripts();
void AddROWOWDisabledMapScripts();
void AddROWOWClassScripts(); // MW-DEV stage 10 chunk 10.3 (ROWOW_ClassHandler.cpp)
void AddROWOWCarriedSetCutScripts(); // MW-DEV chunk W3b phase B (S12: the .pdump refusal, ROWOW_CarriedSetCut.cpp)
void AddROWOWProgressionScripts(); // MW-DEV chunk 35-R1b (ROWOW_Progression.cpp: the Progression summary's Ragnarok rows, .ro skills <classKey>)

void Addmod_rowowScripts()
{
    ROWOWMod::RegisterCharacterStatements(); // CORE-MODSTMT: before the databases open
    ROWOWMod::RegisterMetaLinkHooks(); // MW-DEV T1314: the Link keystones' Ragnarok part
    AddROWOWWorldScripts();
    AddROWOWCreatureScripts();
    AddROWOWPlayerScripts();
    AddROWOWSkillSpellScripts();
    AddROWOWIdentityScripts();
    AddROWOWBattleScripts();
    AddROWOWItemScripts();
    AddROWOWNpcScripts();
    AddROWOWStorageScripts();
    AddROWOWWaitingRoomScripts();
    AddROWOWFloorItemScripts();
    AddROWOWPartyScripts();
    AddROWOWPetScripts();
    AddROWOWFollowerScripts();
    AddROWOWWorldIdentityScripts();
    AddROWOWReturnTetherScripts();
    AddROWOWFamilyScripts();
    AddROWOWContentScripts();
    AddROWOWDisabledMapScripts();
    AddROWOWClassScripts();
    AddROWOWCarriedSetCutScripts();
    AddROWOWProgressionScripts();
}
