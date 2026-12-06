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

#include "MWClasses.h"
#include "MWWorlds.h"
#include "Player.h"

#include "ROWOW.h"

// MW-DEV stage 10 (MWDevNotes research 15 sections 4.5 and 8.1): what the core's class system knows of Ragnarok Online.  Chunk 10.2: the RO form's
// game form handler.  The core holds the form's seam: EnterROForm asks Player::BeginGameForm (which takes the character's own values, and refuses a
// form while another world's is on, during a transfer, or off a Ragnarok map) and LeaveROForm tells Player::EndGameForm; the core asks this handler
// to leave the form on its own map before a transfer to another world's map (Player::TeleportTo), and to enter it again when such a transfer did not
// happen.  The class handler (chunk 10.3) joins it here.  Threads: the calls come on the player's own thread (its map thread, or the world thread
// while it is in no map or the maps are not updating); IsROMap reads startup data

namespace
{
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
}

void ROWOWMod::RegisterGameFormHandler()
{
    sMWClassMgr->RegisterGameFormHandler(MW_WORLD_MIDGARD, &GameFormHandler);
}
