//  Author: Nathan Handley (nathanhandley@protonmail.com)
//  Copyright (c) 2026 Nathan Handley + Automation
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

#include "Player.h"

#include "ROWOW.h"

// The one place mod-rowow reads (and calls) mod-cityofheroes (the identities' City of Heroes side, Nathan 2026-11-16).  As with mod-everquest
// (ROWOW_WorldIdentityEverQuest.cpp) the two modules are built into the same library, so this file includes mod-cityofheroes' header when it is in
// the source tree, and without it Primal Earth and the City of Heroes identity simply don't exist: mod-rowow still builds and runs alone, and tells
// the client the three worlds and identities it always did.  Every call here is on the player's own thread (the identity is its CustomData).
// MW-DEV chunk 18.32 (research 18 R4.6, D747; 1832-PLAN section 5, C1): the CoH form's body (the hero, or the race body for the Warcraft identity in
// Primal Earth) is mod-cityofheroes' call, which its half of 18.32 adds with the macro COH_IDENTITY_FORM_BODY_API in CityOfHeroes.h.  mod-rowow
// never defines that macro: while mod-cityofheroes doesn't, the call is off (HasCityOfHeroesFormBodyCall false, SetCityOfHeroesFormBody nothing)
// and lock O keeps Warcraft from Primal Earth, so either half builds and merges first
#if __has_include("CityOfHeroes.h")
#include "CityOfHeroes.h"
#define ROWOW_HAS_MOD_CITYOFHEROES 1
#else
#define ROWOW_HAS_MOD_CITYOFHEROES 0
#endif

bool ROWOWMod::HasCityOfHeroes() const
{
#if ROWOW_HAS_MOD_CITYOFHEROES
    return CityOfHeroes->IsEnabled == true;
#else
    return false;
#endif
}

bool ROWOWMod::HasCityOfHeroesHero(Player* player) const
{
#if ROWOW_HAS_MOD_CITYOFHEROES
    return player != nullptr && CityOfHeroes->IsEnabled == true && CoHIdentityHasLook(player) == true;
#else
    (void)player;
    return false;
#endif
}

void ROWOWMod::SetCityOfHeroesIdentityLook(Player* player, bool isWanted) const
{
#if ROWOW_HAS_MOD_CITYOFHEROES
    if (player != nullptr && CityOfHeroes->IsEnabled == true)
        CoHIdentitySetLookWanted(player, isWanted);
#else
    (void)player;
    (void)isWanted;
#endif
}

bool ROWOWMod::HasCityOfHeroesFormBodyCall() const
{
#if ROWOW_HAS_MOD_CITYOFHEROES && defined(COH_IDENTITY_FORM_BODY_API)
    return CityOfHeroes->IsEnabled == true;
#else
    return false;
#endif
}

void ROWOWMod::SetCityOfHeroesFormBody(Player* player, bool isHeroShown) const
{
    // MW-DEV chunk 18.32 (1832-PLAN G1): false gives the CoH form the character's race body (display, native display, scale 1.0; its reach stays the
    // hero's: 1832-DESIGN-CHECK S7), true the hero.  mod-cityofheroes keeps the wanted value for the form's own look changes; once a second, idempotent
#if ROWOW_HAS_MOD_CITYOFHEROES && defined(COH_IDENTITY_FORM_BODY_API)
    if (player != nullptr && CityOfHeroes->IsEnabled == true)
        CoHIdentitySetFormBody(player, isHeroShown);
#else
    (void)player;
    (void)isHeroShown;
#endif
}
