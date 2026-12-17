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
#include "AuctionHouseMgr.h"
#include "Item.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellScript.h"
#include "SpellScriptLoader.h"

#include "ROWOW.h"

using namespace std;

// RO items' hooks: using an RO item runs its script (ROWOW_Items.cpp), worn items can't be sold or traded, and the worn items are kept
// true to the bags.  All of it runs in the player's own thread (its session's packets, its map's update)

namespace
{
    // How often the form's worn items are checked against the bags
    constexpr uint32 EQUIPMENT_CHECK_INTERVAL_IN_MS = 500;
}

class ROWOW_ItemPlayerScript : public PlayerScript
{
public:
    ROWOW_ItemPlayerScript() : PlayerScript("ROWOW_ItemPlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_CAN_SELL_ITEM, PLAYERHOOK_CAN_SET_TRADE_ITEM, PLAYERHOOK_CAN_SEND_MAIL,
        PLAYERHOOK_CAN_PLACE_AUCTION_BID }) {}

    void OnPlayerUpdate(Player* player, uint32 p_time) override
    {
        if (ROWOW->IsEnabled == false)
            return;
        // An identity loaded before the core's world equipment was: its set goes in use here, on the player's own update, never from another
        // player's thread that looked it up (ActivateIdentityEquipment)
        ROWOWIdentity* loadedIdentity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        if (loadedIdentity != nullptr && loadedIdentity->IsWorldEquipmentActivationPending == true && player->IsWorldEquipmentLoaded() == true)
        {
            ROWOW->ActivateIdentityEquipment(player, *loadedIdentity);
            if (ROWOW->IsInROForm(player) == true)
                ROWOW->RefreshROForm(player); // With what it wears now
            else
                ROWOW->SendROStatusToClient(player); // MW-DEV chunk R7a (R7a-PLAN A2): the out-of-form status with the set now worn
        }
        if (ROWOW->IsInROForm(player) == false)
            return;
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        identity->EquipmentCheckTimer += p_time;
        if (identity->EquipmentCheckTimer < EQUIPMENT_CHECK_INTERVAL_IN_MS)
            return;
        identity->EquipmentCheckTimer = 0;
        ROWOW->UpdateIdentityEquipment(player, *identity);
    }

    bool OnPlayerCanSellItem(Player* player, Item* item, Creature* /*creature*/) override
    {
        // RO items are sold for zeny in the RO world only, never while worn, and not at all with NoSell (pc_can_sell_item)
        if (ROWOW->IsEnabled == false || item == nullptr || ROWOW->IsSoldForZeny(item->GetEntry()) == false)
            return true;
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        if (identity->IsInForm == false)
        {
            ChatHandler(player->GetSession()).SendSysMessage("Ragnarok Online items can only be sold in the Ragnarok Online world.");
            return false;
        }
        return ROWOW->GetIdentityEquipPosition(*identity, item->GetGUID().GetCounter()) == 0 && ROWOW->ItemDBIsRestricted(item, &ROWOWItem::IsNoSell) == false;
    }

    bool OnPlayerCanSetTradeItem(Player* player, Item* tradedItem, uint8 /*tradeSlot*/) override
    {
        // trade_tradeadditem's itemdb_cantrade, and a worn item comes off first.  MW-DEV4 round 33 (IsRagnarokWorldItem, Integrator ruling: Pet Carriers are RO items): a Pet
        // Carrier too (IsRagnarokWorldItem; it has no RO item row, so the RO item tests below let it through)
        if (ROWOW->IsEnabled == false || tradedItem == nullptr || ROWOW->IsRagnarokWorldItem(tradedItem->GetEntry()) == false)
            return true;
        // MW-DEV chunk G4 (Nathan's descope, 2026-12-15, D3): RO items stay in Midgard, so one is traded only there (both traders are in reach, so on
        // one map)
        if (ROWOW->IsInMidgard(player) == false)
        {
            ChatHandler(player->GetSession()).SendSysMessage("Ragnarok Online items can be traded only in Midgard.");
            return false;
        }
        if (ROWOW->ItemDBIsRestricted(tradedItem, &ROWOWItem::IsNoTrade) == true)
        {
            ChatHandler(player->GetSession()).SendSysMessage("This item cannot be traded."); // msg_txt 260
            return false;
        }
        if (ROWOW->GetIdentityEquipPosition(*ROWOW->GetIdentity(player), tradedItem->GetGUID().GetCounter()) == 0)
            return true;
        ChatHandler(player->GetSession()).SendSysMessage("Take it off before trading it.");
        return false;
    }

    bool OnPlayerCanPlaceAuctionBid(Player* player, AuctionEntry* auction) override
    {
        // MW-DEV chunk G4 (Nathan's descope, 2026-12-15, D3): RO items stay in Midgard, so a bid or a buyout on one is placed only there (the won item
        // comes by mail, which HandleMailTake gates too).  Putting one up for auction has no hook (G4.md: for Lane Core); it reaches its buyer by mail.
        // The core answers ERR_AUCTION_RESTRICTED_ACCOUNT with this line beside it
        // MW-DEV4 round 33 (IsRagnarokWorldItem, Integrator ruling: Pet Carriers are RO items): a Pet Carrier too (IsRagnarokWorldItem)
        if (ROWOW->IsEnabled == false || auction == nullptr || ROWOW->IsRagnarokWorldItem(auction->item_template) == false || ROWOW->IsInMidgard(player) == true)
            return true;
        ChatHandler(player->GetSession()).SendSysMessage("Ragnarok Online items can be bought at auction only in Midgard.");
        return false;
    }

    bool OnPlayerCanSendMail(Player* player, ObjectGuid /*receiverGuid*/, ObjectGuid /*mailbox*/, std::string& /*subject*/, std::string& /*body*/, uint32 /*money*/, uint32 COD, Item* item) override
    {
        // RO mail (Nathan 2026-11-13, in the form; the stock postage in zeny since research 19 D663): no cash on delivery from the form, as its
        // payment would cross between zeny and the payer's money.  MW-DEV chunk W4 (research 19 D584, RM6 removed; spec section 6 row 5): an item of any
        // world is mailed in any world, in the form or out of it (the bags hold every world's items)
        if (ROWOW->IsEnabled == true && ROWOW->IsInROForm(player) == true && COD != 0)
        {
            ChatHandler(player->GetSession()).SendSysMessage("Cash on delivery can't be asked in zeny.");
            return false;
        }
        if (ROWOW->IsEnabled == true && item != nullptr && ROWOW->IsInROForm(player) == true && ROWOW->GetIdentityEquipPosition(*ROWOW->GetIdentity(player), item->GetGUID().GetCounter()) != 0)
        {
            ChatHandler(player->GetSession()).SendSysMessage("Take it off before mailing it.");
            return false;
        }
        // MW-DEV chunk G4 (Nathan's descope, 2026-12-15, D3): RO items stay in Midgard, so one is mailed only from there (by the map, IsInMidgard).  A
        // return to the sender (HandleMailReturnToSender asks this hook for each of the mail's items, which are the mail's, not the bags') is let
        // through: the item never comes out of the mail, and its taker meets HandleMailTake's gate
        // MW-DEV4 round 33 (IsRagnarokWorldItem, Integrator ruling: Pet Carriers are RO items): a Pet Carrier too (IsRagnarokWorldItem)
        if (ROWOW->IsEnabled == true && item != nullptr && ROWOW->IsRagnarokWorldItem(item->GetEntry()) == true && ROWOW->IsInMidgard(player) == false &&
            player->GetMItem(item->GetGUID().GetCounter()) != item)
        {
            ChatHandler(player->GetSession()).SendSysMessage("Ragnarok Online items can be mailed only from Midgard.");
            return false;
        }
        // mail_setitem's itemdb_canmail
        if (ROWOW->IsEnabled == false || item == nullptr || ROWOW->ItemDBIsRestricted(item, &ROWOWItem::IsNoMail) == false)
            return true;
        ChatHandler(player->GetSession()).SendSysMessage("This item cannot be mailed.");
        return false;
    }
};

// The spell every usable RO item casts: it checks the item can be used (pc_isUseitem), and once cast uses it (pc_useitem).  The spell
// still holds the item while its effects run, so the item is used at the player's next update
class ROWOW_UseItemSpellScript : public SpellScript
{
    PrepareSpellScript(ROWOW_UseItemSpellScript);

    SpellCastResult CheckUse()
    {
        Player* player = GetCaster() != nullptr ? GetCaster()->ToPlayer() : nullptr;
        Item* item = GetCastItem();
        if (player == nullptr || item == nullptr || ROWOW->IsEnabled == false)
            return SPELL_FAILED_DONT_REPORT;
        if (ROWOW->IsInROForm(player) == false)
        {
            ChatHandler(player->GetSession()).SendSysMessage("Ragnarok Online items can only be used in the Ragnarok Online world.");
            return SPELL_FAILED_DONT_REPORT;
        }
        if (ROWOW->PCIsUseItem(player, item, true) == false)
            return SPELL_FAILED_DONT_REPORT;
        return SPELL_CAST_OK;
    }

    void HandleUse(SpellEffIndex /*effIndex*/)
    {
        Player* player = GetCaster() != nullptr ? GetCaster()->ToPlayer() : nullptr;
        Item* item = GetCastItem();
        if (player == nullptr || item == nullptr)
            return;
        ObjectGuid itemGUID = item->GetGUID();
        player->m_Events.AddEventAtOffset([player, itemGUID]()
        {
            ROWOW->PCUseItem(player, itemGUID);
        }, 0ms);
    }

    void Register() override
    {
        OnCheckCast += SpellCheckCastFn(ROWOW_UseItemSpellScript::CheckUse);
        OnEffectHit += SpellEffectFn(ROWOW_UseItemSpellScript::HandleUse, EFFECT_0, SPELL_EFFECT_SCRIPT_EFFECT);
    }
};

void AddROWOWItemScripts()
{
    new ROWOW_ItemPlayerScript();
    RegisterSpellScript(ROWOW_UseItemSpellScript);
}
