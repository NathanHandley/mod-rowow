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
#include "CommandScript.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "GossipDef.h"
#include "Item.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWExperience.h"
#include "MWMetaMgr.h"
#include "MWMetaPetKeys.h"
#include "MWModuleGuardians.h"
#include "MWWorldStart.h"
#include "MWWorldTeleport.h"
#include "MWWorlds.h"
#include "Mail.h"
#include "MailScript.h"
#include "Map.h"
#include "MapWorlds.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerDump.h"
#include "RBAC.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SpellScript.h"
#include "SpellScriptLoader.h"
#include "StringConvert.h"
#include "Tokenize.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "MWCharacterService.h"
#include "MWCurrencies.h"

#include "ROWOW.h"

using namespace std;
using namespace Acore::ChatCommands;

// The RO identity's hooks: the RO world is form-only (arriving on an RO map turns the character into its identity, and leaving turns
// it back), and in the form the character's own spells, items, experience and money stay out of play.  All of it runs in the
// player's own thread

namespace
{
    // MW-DEV stage 10 chunk 10.2 (research 15 R9): how long after a form ended an empty action button from the client is taken as its answer to
    // that form's bar
    constexpr uint32 ROWOW_FORM_END_ACTION_GUARD_IN_MS = 3000;

    void SendNotInROFormMessage(Player* player)
    {
        ChatHandler(player->GetSession()).SendSysMessage("You can't do that as your Ragnarok Online self.");
    }

    // MW-DEV RO-W7REL (PLAN-W7REL): the form's item use refusal, W7's release exactly (Player::CheckItemWorldUse): the item's first on-use spell
    // fails with SPELL_FAILED_CUSTOM_ERROR (never DONT_REPORT: it leaves the client's global cooldown, T515/T519), EQUIP_ERR_NONE frees the item's
    // grey lock, then the line.  Always false (the core does not cast)
    bool RefuseROFormItemUse(Player* player, Item* item, uint8 castCount)
    {
        if (ItemTemplate const* proto = item->GetTemplate())
        {
            for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
            {
                if (proto->Spells[i].SpellId <= 0 || proto->Spells[i].SpellTrigger != ITEM_SPELLTRIGGER_ON_USE)
                    continue;
                if (SpellInfo const* useSpell = sSpellMgr->GetSpellInfo(proto->Spells[i].SpellId))
                    Spell::SendCastResult(player, useSpell, castCount, SPELL_FAILED_CUSTOM_ERROR);
                break;
            }
        }
        player->SendEquipError(EQUIP_ERR_NONE, item, nullptr);
        SendNotInROFormMessage(player);
        return false;
    }

    // MW-DEV chunk G4 (Nathan's descope, 2026-12-15, D3): the line for the refusal, or nullptr.  An RO item is put up for auction only in Midgard
    // (IsInMidgard; in the form every auction is refused already), then auction_register's NoAuction
    char const* GetAuctionSaleRefusal(Player* player, WorldPacket const& packet)
    {
        // CMSG_AUCTION_SELL_ITEM: the auctioneer, the item count, then each item's GUID and count.  A short packet throws as the handler's
        // own read would, and the session update drops it
        WorldPacket packetCopy(packet);
        ObjectGuid auctioneerGUID;
        uint32 itemCount = 0;
        packetCopy >> auctioneerGUID >> itemCount;
        for (uint32 itemIndex = 0; itemIndex < itemCount; itemIndex++)
        {
            ObjectGuid itemGUID;
            uint32 count = 0;
            packetCopy >> itemGUID >> count;
            Item* item = player->GetItemByGuid(itemGUID);
            // MW-DEV4 round 33 (IsRagnarokWorldItem, Integrator ruling: Pet Carriers are RO items): a Pet Carrier too (IsRagnarokWorldItem)
            if (item != nullptr && ROWOW->IsRagnarokWorldItem(item->GetEntry()) == true && ROWOW->IsInMidgard(player) == false)
                return "Ragnarok Online items can be put up for auction only in Midgard.";
            if (item != nullptr && ROWOW->ItemDBIsRestricted(item, &ROWOWItem::IsNoAuction) == true)
                return "This item cannot be auctioned.";
        }
        return nullptr;
    }

    // RO mail (Nathan 2026-11-13: zeny or items attached; the stock postage, paid in zeny in the form, since research 19 D663): a mail sent in the
    // form carries MAIL_CHECK_MASK_MW_ZENY (ROWOW_IdentityMailScript), so its money is zeny; any other mail's money is gold, the character's own.
    // MW-DEV chunk W4 (research 19 D584, D585 as amended by the Integrator, RO-QUEUE row 5 I-1..I-4; W4-PLAN section 3 with Revision 1,
    // W4-DESIGN-CHECK M1, S1, S3b, N3, N4; Lane Core's LC-1..LC-3): a mail's money lands in the right purse, and an item of any world comes out in any
    // world.  The refusals send the module's line and the silent mail result (TODO T253: no "Internal mail database error.")
    void SendMailTakeRefusal(Player* player, uint32 mailID, MailResponseType action, char const* text)
    {
        ChatHandler(player->GetSession()).SendNotification(text);
        player->SendMailResult(mailID, action, MailResponseResult(ROWOW_MAIL_RESULT_SILENT));
    }

    std::string GetCopperText(uint32 copper)
    {
        // "1g 23s 45c", the parts that are not 0
        std::string text;
        uint32 const gold = copper / 10000;
        uint32 const silver = (copper / 100) % 100;
        uint32 const rest = copper % 100;
        if (gold != 0)
            text += Acore::StringFormat("{}g", gold);
        if (silver != 0)
            text += Acore::StringFormat("{}{}s", text.empty() == true ? "" : " ", silver);
        if (rest != 0 || text.empty() == true)
            text += Acore::StringFormat("{}{}c", text.empty() == true ? "" : " ", rest);
        return text;
    }

    // CMSG_MAIL_TAKE_MONEY across the purses: a gold mail in the form goes to the character's own money (Player::ModifyGameFormOwnMoney, saved by
    // SaveGoldToDB), a zeny mail out of any form to the character's zeny row (ROWOWMod::CreditMailZeny).  The stock handler knows only the money field,
    // so the module takes these itself and the packet is swallowed (true).  False: not this module's (the stock handler answers, exactly as before).
    // Mail opcodes are PROCESS_THREADUNSAFE: the world thread, with the maps idle, so nothing else of this player runs between the checks and the commit.
    // Money safety (W4-PLAN 3.2): every refusal is decided before anything changes; ONE transaction holds the row lock first, the purse's absolute value
    // and the mail's money 0; the in-memory mail is changed only after the transaction is built (LC-1); every later save writes both again (the mail is
    // MAIL_STATE_CHANGED; SaveGoldToDB writes the own money, SaveIdentity the zeny), so a failed commit is healed with both sides together
    bool HandleMailTakeMoney(Player* player, WorldSession* session, WorldPacket const& packet)
    {
        WorldPacket packetCopy(packet);
        ObjectGuid mailboxGUID;
        uint32 mailID = 0;
        packetCopy >> mailboxGUID >> mailID; // A short packet throws, as the handler's own read would
        Mail* mail = player->GetMail(mailID); // The player's own mails only
        // The stock handler's own answers (no mail, deleted, not delivered yet), and money 0 (a repeated take too: ModifyMoney(0) moves nothing)
        if (mail == nullptr || mail->money == 0 || mail->state == MAIL_STATE_DELETED || mail->deliver_time > GameTime::GetGameTime().count())
            return false;
        bool const isZeny = (mail->checked & MAIL_CHECK_MASK_MW_ZENY) != 0;
        bool const isInForm = ROWOW->IsInROForm(player);
        // The stock handler's guard, repeated: no mailbox in reach, nothing is answered (a forged take moves nothing; the stock handler is silent too)
        if (session->CanOpenMailBox(mailboxGUID) == false)
            return true;
        uint8 const formWorld = player->GetGameFormWorld();
        // The module's form flag and the core's form world agree, or no purse is guessed (R5).  Fix batch (W4-REVIEW S4): for every take with money, the
        // same side too, before the stock handler is let run (its ModifyMoney pays into the money field the flag names)
        if (isInForm != (formWorld == MW_WORLD_MIDGARD))
        {
            LOG_ERROR("module.ROWOW", "HandleMailTakeMoney: player {} ({}) mail {}: the Ragnarok form flag is {} but the core's form world is {}; nothing taken",
                player->GetName(), player->GetGUID().GetCounter(), mailID, isInForm == true ? "on" : "off", uint32(formWorld));
            SendMailTakeRefusal(player, mailID, MAIL_MONEY_TAKEN, "Try again in a moment.");
            return true;
        }
        // MW-DEV chunk G4 (Nathan's descope, 2026-12-15, D3): zeny is received only in Midgard (by the map, IsInMidgard), so a zeny mail waits in the box
        // out of it.  In Midgard the purses are as W4 left them (in the form the money field, out of it the zeny row)
        if (isZeny == true && ROWOW->IsInMidgard(player) == false)
        {
            SendMailTakeRefusal(player, mailID, MAIL_MONEY_TAKEN, "Zeny can be taken from the mail only in Midgard.");
            return true;
        }
        if (isZeny == isInForm)
            return false; // The purse in the money field: the stock handler
        // Zeny in another world's form (W4-DESIGN-CHECK S1): that form's money field is not the zeny, and its module may not be the one to answer (the
        // hook's order is the modules' names).  Refused here, never left to the stock handler, which would pay the zeny into that form's money
        if (isInForm == false && formWorld != MW_CLASS_WORLD_NONE)
        {
            SendMailTakeRefusal(player, mailID, MAIL_MONEY_TAKEN, "That zeny can't be taken in this form.");
            return true;
        }
        // A character refused at login is kicked before it is in the world (N4): a guard.  Refused, not left to the stock handler (zeny into gold)
        if (ROWOW->IsLoginRefused(player) == true)
        {
            LOG_ERROR("module.ROWOW", "HandleMailTakeMoney: player {} ({}) mail {}: the character was refused at login; nothing taken", player->GetName(),
                player->GetGUID().GetCounter(), mailID);
            SendMailTakeRefusal(player, mailID, MAIL_MONEY_TAKEN, "Try again in a moment.");
            return true;
        }

        uint32 const amount = mail->money;
        uint64 purseBefore = 0;
        uint64 purseAfter = 0;
        ROWOWIdentity* identity = nullptr;
        uint32 zeny = 0;
        if (isInForm == true)
        {
            // Gold in the form: the character's own money.  The cap first (the writer answers only with a bool), then the writer (the trial cap); never
            // ModifyMoney, which is the zeny here
            purseBefore = player->GetCharacterOwnMoney();
            if (purseBefore + amount >= uint64(MAX_MONEY_AMOUNT) || player->ModifyGameFormOwnMoney(int32(amount)) == false)
            {
                SendMailTakeRefusal(player, mailID, MAIL_MONEY_TAKEN, "That's more money than you can hold.");
                return true;
            }
            purseAfter = player->GetCharacterOwnMoney();
        }
        else
        {
            // Zeny out of any form: the character's zeny row (D585 as amended, I-1), whatever identity is in use (the empty identity too).  Nothing changes
            // on a refusal (M1: not shared yet with an identity made; the cap)
            identity = ROWOW->GetIdentity(player);
            purseBefore = ROWOW->GetOutOfFormZeny(player, *identity); // (fix batch S1: the base the credit works from)
            if (char const* refusal = ROWOW->GetZenyAfterChange(player, *identity, int64(amount), zeny))
            {
                SendMailTakeRefusal(player, mailID, MAIL_MONEY_TAKEN, refusal);
                return true;
            }
            purseAfter = zeny;
        }

        // One transaction: the row lock first (LC-2, as every W2/W3b transaction), the purse, the mail's row with money 0 (what _SaveMail writes for a
        // changed mail; LC-1)
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        player->AppendCarriedRowLock(trans);
        if (isInForm == true)
            player->SaveGoldToDB(trans); // characters.money = the own money (_ApplyGameFormOwnValues); the module's SaveIdentity writes the zeny = the money field
        else
            ROWOW->CreditMailZeny(player, *identity, zeny, trans);
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MAIL);
        stmt->SetData(0, uint8(mail->HasItems() == true ? 1 : 0));
        stmt->SetData(1, uint32(mail->expire_time));
        stmt->SetData(2, uint32(mail->deliver_time));
        stmt->SetData(3, uint32(0));
        stmt->SetData(4, mail->COD);
        stmt->SetData(5, uint8(mail->checked));
        stmt->SetData(6, mail->messageID);
        trans->Append(stmt);
        // The in-memory mail as the stock handler leaves it, once the transaction holds its row
        mail->money = 0;
        mail->state = MAIL_STATE_CHANGED;
        player->m_mailsUpdated = true;
        player->SendMailResult(mailID, MAIL_MONEY_TAKEN, MAIL_OK); // The client clears the mail's money
        CharacterDatabase.CommitTransaction(trans); // Not waited for, as the stock handler's
        // TODO (research 21 3.3, item 21.1): once MarkCurrenciesChanged is on this branch, call it after a zeny credit here (CreditMailZeny)

        // The money frame shows the other purse, so one line says where it went (I-4), and one log line per reroute (S3b)
        if (isInForm == true)
            ChatHandler(session).PSendSysMessage("{} went to your own money.", GetCopperText(amount));
        else
            ChatHandler(session).PSendSysMessage("{} zeny went to your Ragnarok Online purse.", amount);
        LOG_INFO("module.ROWOW", "HandleMailTakeMoney: player {} ({}) took mail {}'s {} {} into {}: {} -> {}", player->GetName(), player->GetGUID().GetCounter(),
            mailID, amount, isZeny == true ? "zeny" : "copper", isInForm == true ? "the character's own money" : "the character's zeny row", purseBefore, purseAfter);
        if (session->HasPermission(rbac::RBAC_PERM_LOG_GM_TRADE))
            LOG_GM(session->GetAccountId(), "GM {} (Account: {}) took mail money: {} from mailbox", player->GetName(), session->GetAccountId(), amount);
        return true;
    }

    // CMSG_MAIL_TAKE_MONEY and CMSG_MAIL_TAKE_ITEM.  True when this module answered it (the packet is swallowed)
    bool HandleMailTake(Player* player, WorldSession* session, WorldPacket const& packet)
    {
        if (packet.GetOpcode() == CMSG_MAIL_TAKE_MONEY)
            return HandleMailTakeMoney(player, session, packet);
        if (packet.GetOpcode() != CMSG_MAIL_TAKE_ITEM)
            return false;
        WorldPacket packetCopy(packet);
        ObjectGuid mailboxGUID;
        uint32 mailID = 0;
        uint32 itemGUIDLow = 0;
        packetCopy >> mailboxGUID >> mailID >> itemGUIDLow;
        // Fix batch (W4-REVIEW N5): no mailbox in reach, the stock handler's silence, not the RM3 line
        if (session->CanOpenMailBox(mailboxGUID) == false)
            return false;
        Mail* mail = player->GetMail(mailID);
        if (mail == nullptr)
            return false; // The handler answers it
        uint32 itemTemplateID = 0;
        for (MailItemInfo const& mailItem : mail->items)
            if (mailItem.item_guid == itemGUIDLow)
                itemTemplateID = mailItem.item_template;
        if (itemTemplateID == 0)
            return false; // The handler answers it
        // MW-DEV chunk G4 (Nathan's descope, 2026-12-15, D3): RM1 back, by the map (IsInMidgard), not the form.  An RO item comes out of the mail only in
        // Midgard; out of it the mail keeps it (10.5's closed-class mail and the core's "Kept in Midgard" overflow mail wait in the box too)
        // MW-DEV4 round 33 (IsRagnarokWorldItem, Integrator ruling: Pet Carriers are RO items): a Pet Carrier too (IsRagnarokWorldItem)
        if (ROWOW->IsRagnarokWorldItem(itemTemplateID) == true && ROWOW->IsInMidgard(player) == false)
        {
            SendMailTakeRefusal(player, mailID, MAIL_ITEM_TAKEN, "Ragnarok Online items can be taken from the mail only in Midgard.");
            return true;
        }
        // (research 19 D584, RM1, RM2 removed): an item of any world comes out in any world, where any stored item goes (the selected inventory, else the
        // overflow).  Only RM3 stays: a cash-on-delivery mail's items not in the form (its zeny would pay the sender's money)
        if (ROWOW->IsInROForm(player) == false || mail->COD == 0)
            return false;
        SendMailTakeRefusal(player, mailID, MAIL_ITEM_TAKEN, "Cash on delivery can't be paid in zeny.");
        return true;
    }

    // An item move's two places, read from its packet as the handler reads them.  False for a packet that moves no item, or one whose item is gone.  A
    // short packet throws, as the handler's own read would
    struct ROWOWItemMove
    {
        uint8 SourceBag = 0;
        uint8 SourceSlot = 0;
        uint8 DestinationBag = NULL_BAG;
        uint8 DestinationSlot = NULL_SLOT; // None for a destroy, an equip slot found by the core, a bank place, or anywhere in a bag
    };

    bool ReadItemMove(Player* player, WorldPacket const& packet, ROWOWItemMove& move)
    {
        // (Fix batch N4: every packet of every player passes here twice, so the opcode is tested before the packet is copied)
        switch (packet.GetOpcode())
        {
            case CMSG_SWAP_INV_ITEM: case CMSG_SWAP_ITEM: case CMSG_SPLIT_ITEM: case CMSG_AUTOSTORE_BAG_ITEM: case CMSG_AUTOEQUIP_ITEM:
            case CMSG_AUTOEQUIP_ITEM_SLOT: case CMSG_DESTROYITEM: case CMSG_AUTOBANK_ITEM: case CMSG_AUTOSTORE_BANK_ITEM:
                break;
            default:
                return false;
        }
        WorldPacket packetCopy(packet);
        switch (packet.GetOpcode())
        {
            case CMSG_SWAP_INV_ITEM:
                move.SourceBag = INVENTORY_SLOT_BAG_0;
                move.DestinationBag = INVENTORY_SLOT_BAG_0;
                packetCopy >> move.DestinationSlot >> move.SourceSlot;
                return true;
            case CMSG_SWAP_ITEM:
                packetCopy >> move.DestinationBag >> move.DestinationSlot >> move.SourceBag >> move.SourceSlot;
                return true;
            case CMSG_SPLIT_ITEM:
                packetCopy >> move.SourceBag >> move.SourceSlot >> move.DestinationBag >> move.DestinationSlot;
                return true;
            case CMSG_AUTOSTORE_BAG_ITEM:
                packetCopy >> move.SourceBag >> move.SourceSlot >> move.DestinationBag;
                return true;
            case CMSG_AUTOEQUIP_ITEM:
                packetCopy >> move.SourceBag >> move.SourceSlot;
                return true;
            case CMSG_AUTOEQUIP_ITEM_SLOT:
            {
                ObjectGuid itemGUID;
                packetCopy >> itemGUID >> move.DestinationSlot;
                Item* item = player->GetItemByGuid(itemGUID);
                if (item == nullptr)
                    return false;
                move.SourceBag = item->GetBagSlot();
                move.SourceSlot = item->GetSlot();
                move.DestinationBag = INVENTORY_SLOT_BAG_0;
                return true;
            }
            case CMSG_DESTROYITEM:
            case CMSG_AUTOBANK_ITEM: // (Into the bank tab its byte names: somewhere the core finds)
            case CMSG_AUTOSTORE_BANK_ITEM:
                packetCopy >> move.SourceBag >> move.SourceSlot;
                return true;
            default:
                return false;
        }
    }

    // Any character, in the form or out of it: the Ragnarok bank tab's Adventurer's Bags stay in its bag slots (Nathan 2026-11-09).  No move, swap,
    // destroy or sale takes one out or puts anything in its place (IsStorageBagMoveRefused).  The account bank already turns away a bound bag, and a
    // trade, the mail and the auction house a soulbound one.  True when it's refused, which the client is told so it lets go of the item.  The bank
    // window doesn't send these (BankFrame.lua), so only a stale or forged packet is answered here
    bool IsStorageBagMoveRefused(Player* player, WorldPacket const& packet)
    {
        if (packet.GetOpcode() == CMSG_SELL_ITEM)
        {
            WorldPacket packetCopy(packet);
            ObjectGuid vendorGUID;
            ObjectGuid itemGUID;
            packetCopy >> vendorGUID >> itemGUID;
            if (ROWOW->StorageIsFixedBag(player, player->GetItemByGuid(itemGUID)) == false)
                return false;
            player->SendSellError(SELL_ERR_CANT_SELL_ITEM, nullptr, itemGUID, 0);
            return true;
        }
        ROWOWItemMove move;
        if (ReadItemMove(player, packet, move) == false ||
            ROWOW->IsStorageBagMoveRefused(player, move.SourceBag, move.SourceSlot, move.DestinationBag, move.DestinationSlot) == false)
            return false;
        ChatHandler(player->GetSession()).SendNotification("The Adventurer's Bags stay in the Ragnarok tab's bag slots.");
        // MW-DEV chunk T430 (W4 Q2): the silent code, as EQUIP_ERR_NONE (59) shows "cannot be disenchanted" on this client; the notification is the line
        player->SendEquipError(InventoryResult(ROWOW_EQUIP_ERR_SILENT), player->GetItemByPos(move.SourceBag, move.SourceSlot), nullptr);
        return true;
    }

    // MW-DEV4 chunk O-337 fix 1, the two-hander ruling (Integrator T1200, option (b); review S1): a two-hander's active place is both hands, so an
    // Off Hand holding another class's active item (or an item of no class, choice 0) counts as occupied, as an occupied Main Hand does: the
    // two-hander stays stored in the RO class's place 15 with the core's line, no choice changes and nothing moves.  An empty Off Hand, or one
    // holding the RO class's own item (group 16 the RO class's choice: by the invariant the stock item is the chosen class's), lets it be made
    // active, and SetEquipmentChoice's AutoUnequipOffhandIfNeed then takes that item off (SHARED.md point 4).  Option (a), the core's rule 2
    // parity (any Off Hand item taken off on activation): set this to true, the one line to change
    constexpr bool IsAnotherClassOffHandTakenByTwoHander = false;

    // True when an RO two-hander (ARMS) may not be made group 15's active item because of what is worn in Off Hand (the ruling above)
    bool IsOffHandOccupiedForTwoHander(Player* player, uint8 classSlot)
    {
        if (player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND) == nullptr || IsAnotherClassOffHandTakenByTwoHander == true)
            return false;
        return player->GetEquipmentChoice(EQUIPMENT_SLOT_OFFHAND) != uint8(classSlot + 1);
    }

    // MW-DEV4 chunk O-337 (Nathan, 2026-12-12: an RO item is never in a stock slot of another class; one place per class per group, a choice per
    // group): after the hand router's PCEquipItem placed item.  PCEquipItem wears it in the stock slot when the RO class is the group's choice,
    // else stores it in the RO class's container place (WearClassEquipmentItem).  A stored one: with the stock slot empty (and, for a two-hander,
    // the Off Hand free by the ruling above) the RO class becomes the group's choice and the item is worn there (SetEquipmentChoice: the core's own
    // rule 2 tail, PlayerClassEquipment.cpp PlaceUnnamedEquipItem, "an empty stock slot is always filled"); otherwise it stays stored with the
    // core's line for that case, and the choice is unchanged.  What can refuse the change here: disarm, unique-equipped, the RO hook, a covering
    // handler, a two-hander's Off Hand item with no place, or SetEquipmentChoice's own gate (a class switch, dead, not in the world); a hook
    // refusal sends its own line before the core's, as in the core's tail.  A stun, a cast or the weapon timer never get here: PCEquipItem's
    // WearClassEquipmentItem refuses them first (the core's _CanPutClassItemIn), so the item is not stored and "You can't put this item on." is
    // sent.  A one-hand or two-hand RO weapon is group 15's (GetROEquipGroupOfLocations).  Not done here, unlike the core's rule 2: an item of no
    // class (choice 0) in stock 15 is not replaced; the new one is stored (review N2).  Nothing is saved here: the item and choice rows go out at
    // the next save; SetEquipmentChoice sends SMSG_MW_EQUIPMENT itself
    void FinishRoutedHandWeapon(Player* player, Item* item, int32 requestedPosition)
    {
        // Review N3: read before UpdateWornIndexFromClass, which runs RO equip scripts in the form
        ObjectGuid::LowType const itemGuid = item->GetGUID().GetCounter();
        uint32 const itemEntry = item->GetEntry();
        uint8 const group = ROWOWMod::GetROEquipGroupOfLocations(uint32(requestedPosition));
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        uint8 const classSlot = identity != nullptr ? ROWOWMod::GetWornClassSlot(player, *identity) : uint8(MAX_MW_CLASS_SLOTS);
        std::string outcome;
        if (group >= EQUIPMENT_SLOT_END || classSlot >= MAX_MW_CLASS_SLOTS)
            outcome = Acore::StringFormat("placed in group {} (no stock group, or the RO class is not seated now)", uint32(group));
        else if (player->GetItemByPos(INVENTORY_SLOT_BAG_0, group) == item)
            outcome = Acore::StringFormat("worn in stock slot {} as the RO class's (its choice there)", uint32(group));
        else if (player->GetClassContainerItem(classSlot, group) != item)
            outcome = Acore::StringFormat("placed, but in neither stock slot {} nor the RO class's place {}", uint32(group), uint32(group));
        else
        {
            uint8 const oldChoice = player->GetEquipmentChoice(group);
            bool const isStockOccupied = player->GetItemByPos(INVENTORY_SLOT_BAG_0, group) != nullptr;
            bool const isOffHandOccupied = isStockOccupied == false && requestedPosition == ROWOW_EQUIP_POSITION_ARMS &&
                IsOffHandOccupiedForTwoHander(player, classSlot);
            InventoryResult choiceResult = EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
            if (isStockOccupied == false && isOffHandOccupied == false)
            {
                // The same judgement as PCEquipItem's own wear (its forced scope: the NPC run and PCCantAct were judged for this packet already)
                std::string reason;
                {
                    ROWOWForcedEquipScope forcedScope(player);
                    choiceResult = player->SetEquipmentChoice(group, uint8(classSlot + 1), &reason);
                }
                player->ClearClassRefusalText(); // as the core's rule 2 tail: the result is not sent, so no kept text outlives it
                if (choiceResult == EQUIP_ERR_OK)
                {
                    if (player->GetItemByPos(INVENTORY_SLOT_BAG_0, group) != item)
                    {
                        // Review N4 (not expected: SetEquipmentChoice equips the chosen class's container item): the choice has changed, so no
                        // "not the active one" line
                        LOG_ERROR("module.ROWOW", "{} ({}): hand router: item {} (entry {}): group {} made the RO class's choice (was choice {}), but the "
                            "item is not in stock slot {}, position {}", player->GetName(), player->GetGUID().GetCounter(), itemGuid, itemEntry,
                            uint32(group), uint32(oldChoice), uint32(group), requestedPosition);
                        return;
                    }
                    ROWOW->UpdateWornIndexFromClass(player, *identity);
                    LOG_INFO("module.ROWOW", "{} ({}): hand router: item {} (entry {}) worn in stock slot {} as the RO class's: stored in its place, then made "
                        "the group's choice (was choice {}; the stock slot was empty), position {}", player->GetName(), player->GetGUID().GetCounter(),
                        itemGuid, itemEntry, uint32(group), uint32(oldChoice), requestedPosition);
                    return;
                }
                LOG_DEBUG("module.ROWOW", "{} ({}): hand router: the choice of group {} for class slot {} was refused ({}: {})", player->GetName(),
                    player->GetGUID().GetCounter(), uint32(group), uint32(classSlot), uint32(choiceResult), reason);
            }
            // A copy of the core's line, PlayerClassEquipment.cpp:2812 (core 9f8ec7e36, Player::PlaceUnnamedEquipItem's rule 2 tail; also :3530): the
            // core's group name table (EquipGroupNames) is its own, so the name is a literal; the group is always 15 here, "main hand" (review S2:
            // caseso337.sh W9q compares this line with the core's own, from /equipslot 16)
            ItemTemplate const* proto = item->GetTemplate();
            ChatHandler(player->GetSession()).PSendSysMessage("{} is now in your {}'s {} slot, which is not the active one.", proto->Name1,
                sMWClassMgr->GetClassName(player->GetClassSet().slots[classSlot].cls), "main hand");
            std::string why;
            if (isStockOccupied == true)
                why = "the stock slot holds another item";
            else if (isOffHandOccupied == true)
                why = Acore::StringFormat("a two-hander, and the off hand holds another class's item (choice {} there)",
                    uint32(player->GetEquipmentChoice(EQUIPMENT_SLOT_OFFHAND)));
            else
                why = Acore::StringFormat("the choice change was refused: InventoryResult {}", uint32(choiceResult));
            outcome = Acore::StringFormat("stored in the RO class's place {}, not worn (choice {}; {}; the core's line sent)", uint32(group), uint32(oldChoice),
                why);
        }
        // The proof that the router ran (caseso337.sh W9, W9c, W9d, W9e, W9g, W9k read the 'hand router: item' prefix)
        LOG_INFO("module.ROWOW", "{} ({}): hand router: item {} (entry {}) {}, position {}", player->GetName(), player->GetGUID().GetCounter(),
            itemGuid, itemEntry, outcome, requestedPosition);
    }

    // MW-DEV4 chunk R8b-6 (design check M1, S6): the hand router.  With the filter's quiet refusal gone (IsCarriedItemMoveRefused, R8b-6 D1), a
    // right-click, /equip and /equipslot of RO gear go to the core's own auto-equip (PlaceUnnamedEquipItem, then CanEquipItem with the RO hook), the
    // same judge as a drag.  Two cases keep RO's own hand choice (pc_equipitem: PCEquipItem, the class's group through WearClassEquipmentItem), in the
    // form and out of it (the seated Ragnarok class's identity, IsROGearWearable):
    // - a two-hander (Locations ARMS) auto-equipped with no slot named (a right-click, a drop on Off Hand) or to Off Hand or Main Hand by slot: Main
    //   Hand, the Off Hand item to the bags (R8b-3 fix 2 + fix 3, plan P3; that branch was in the form only, and is this one now: S6, one path);
    // - a right-hand-only weapon (a dagger, 1h sword or 1h axe of a job without HAND_L, PCEquipPoint) auto-equipped with no slot named, unless the
    //   core wears it in the stock Main Hand (below): the core takes a free Off Hand first (FindEquipSlot
    //   offers it under Dual Wield or a seated Assassin line), or the RO class's Off Hand place when the RO class is not group 15's choice, where the
    //   hook refuses it, so it goes to the RO class's group 15 here (the stock slot or its container place), a worn one to the bags (RO's swap, as
    //   .ro wear did: M1, fix 1).  A job with HAND_L (an Assassin, or Lefthand Mastery) is left to the core, which fills the free Off Hand.
    // From a bag place only.  The NPC run's test first (the forced scope skips it in the hook).  Refusals send their own lines, then the silent code
    // (the item unlocked on the client).  What a placed item's place means: FinishRoutedHandWeapon (MW-DEV4 chunk O-337).  True when this answered
    // the packet
    bool RouteAutoEquippedHandWeapon(Player* player, Item* item, ROWOWItem const& roItem, uint8 destinationSlot)
    {
        if (ROWOWMod::IsWornIndexFromClass() == false || Player::IsInventoryPos(item->GetBagSlot(), item->GetSlot()) == false ||
            ROWOW->IsROGearWearable(player) == false)
            return false;
        int32 requestedPosition = 0;
        if ((roItem.Locations & ROWOW_EQUIP_POSITION_ARMS) == ROWOW_EQUIP_POSITION_ARMS)
        {
            // Fix 1 (review N4): Main Hand named too (/equipslot 16), so the Off Hand item goes to the bags here as well, not by the stock swap
            if (destinationSlot != EQUIPMENT_SLOT_OFFHAND && destinationSlot != EQUIPMENT_SLOT_MAINHAND && destinationSlot != NULL_SLOT)
                return false;
            requestedPosition = ROWOW_EQUIP_POSITION_ARMS;
        }
        else if (roItem.IsWeapon == true && roItem.Locations == ROWOW_EQUIP_POSITION_HAND_R && destinationSlot == NULL_SLOT)
        {
            ROWOWIdentity const& identity = *ROWOW->GetIdentity(player);
            if ((ROWOW->PCEquipPoint(player, identity, roItem) & ROWOW_EQUIP_POSITION_HAND_L) != 0)
                return false;
            // Fix 1 (review M1): the RO class's own Main Hand place and the choices, read where they are, not by the worn index (which counts only
            // the groups whose choice is the RO class, and is rebuilt only at the next player update).  Left to the core only where its
            // PlaceUnnamedEquipItem wears it in the stock Main Hand for the RO class: the stock Main Hand empty, and either the RO class is group
            // 15's choice (rule 1, W1), or it holds no container item at 15 and rule 1 can't take 16 (group 16 not its choice, or Off Hand not
            // offered for the item: FindEquipSlot; else rule 1 takes 16, where the hook refuses it), so rule 2 takes the free 15 and makes the RO
            // class its choice (W1u, an unprimed group 15; fix 1c: a Swordman with a guard worn, 16 chosen, 15 not).  Otherwise here, in the
            // form and out of it: an occupied place is a swap, and a place of a class that is not the choice is its container place
            // (WearClassEquipmentItem).  This narrows the review's "otherwise always route", which would put a first knife into the container
            // place, unworn, where the core wears it
            uint8 const classSlot = ROWOWMod::GetWornClassSlot(player, identity);
            if (classSlot >= MAX_MW_CLASS_SLOTS)
                return false;
            if (player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND) == nullptr &&
                (player->GetEquipmentChoice(EQUIPMENT_SLOT_MAINHAND) == classSlot + 1 ||
                    (player->GetClassContainerItem(classSlot, EQUIPMENT_SLOT_MAINHAND) == nullptr &&
                        (player->GetEquipmentChoice(EQUIPMENT_SLOT_OFFHAND) != classSlot + 1 ||
                            player->FindEquipSlot(item->GetTemplate(), EQUIPMENT_SLOT_OFFHAND, true) != EQUIPMENT_SLOT_OFFHAND))))
                return false;
            requestedPosition = ROWOW_EQUIP_POSITION_HAND_R;
        }
        else
            return false;
        if (ROWOW->IsItemUseBlockedByNpc(player) == true)
        {
            ChatHandler(player->GetSession()).SendSysMessage("You can't put this item on.");
            player->SendEquipError(InventoryResult(ROWOW_EQUIP_ERR_SILENT), item, nullptr);
            return true;
        }
        InventoryResult result = EQUIP_ERR_OK;
        if (ROWOW->PCEquipItem(player, item, requestedPosition, &result) == true)
        {
            FinishRoutedHandWeapon(player, item, requestedPosition);
            return true;
        }
        LOG_INFO("module.ROWOW", "{} ({}): hand router: a hand weapon (entry {}, position {}) auto-equipped by the client was not worn (InventoryResult {})", player->GetName(),
            player->GetGUID().GetCounter(), item->GetEntry(), requestedPosition, uint32(result));
        if (result != InventoryResult(ROWOW_EQUIP_ERR_SILENT))
            ChatHandler(player->GetSession()).SendSysMessage("You can't put this item on.");
        player->SendEquipError(InventoryResult(ROWOW_EQUIP_ERR_SILENT), item, nullptr); // the item unlocked on the client
        return true;
    }

    // MW-DEV chunk W3b (research 19 option B): an item move of any character, in the form or out of it (the carried sets are gone, and with them the
    // Ragnarok page's own bags and its move rules).  WoW's own equip of RO equipment goes to the core (MW-DEV4 chunk R8b-6: RB4's quiet refusal is
    // gone), and an Adventurer's Bag at a bag place of a selected Midgard class inventory only changes places with another bag place (RB3
    // re-expressed, D586: IsStartBagMoveRefused).  True when it's refused, which the client is told so it lets go of the item
    bool IsCarriedItemMoveRefused(Player* player, WorldPacket const& packet)
    {
        // Fix batch S4 (older than W3b: the sale was never a move here): an empty Adventurer's Bag at a bag place of a selected Midgard class inventory is
        // not sold either (the core refuses only a bag with something in it; a sold one would leave its place and come back from the buyback loose)
        if (packet.GetOpcode() == CMSG_SELL_ITEM)
        {
            WorldPacket packetCopy(packet);
            ObjectGuid vendorGUID;
            ObjectGuid itemGUID;
            packetCopy >> vendorGUID >> itemGUID;
            Item* item = player->GetItemByGuid(itemGUID);
            if (item == nullptr || ROWOW->StartBagItemTemplateID == 0 || item->GetEntry() != ROWOW->StartBagItemTemplateID ||
                item->GetBagSlot() != INVENTORY_SLOT_BAG_0 || item->GetSlot() < INVENTORY_SLOT_BAG_START || item->GetSlot() >= INVENTORY_SLOT_BAG_END ||
                ROWOW->IsMidgardClassInventorySelected(player) == false)
                return false;
            ChatHandler(player->GetSession()).SendNotification("The Adventurer's Bags can't be taken off.");
            player->SendSellError(SELL_ERR_CANT_SELL_ITEM, nullptr, itemGUID, 0);
            return true;
        }
        ROWOWItemMove move;
        if (ReadItemMove(player, packet, move) == false)
            return false;
        // A drag on the RO equipment slots (world equipment's container) goes to the core, which hands it to ROWOWWorldEquipmentHandler; any other
        // packet naming one the core refuses itself
        if ((packet.GetOpcode() == CMSG_SWAP_ITEM || packet.GetOpcode() == CMSG_AUTOSTORE_BAG_ITEM) &&
            (Player::IsWorldContainerAddress(move.SourceBag) == true || (move.DestinationBag != NULL_BAG && Player::IsWorldContainerAddress(move.DestinationBag) == true)))
            return false;
        // WoW's own equip of RO equipment (a right-click, a macro's /equip or /equipslot, a NULL_SLOT drop).  MW-DEV4 chunk R8b-6 (R8b-PLAN 2, D1):
        // let through to the core (RB4's quiet refusal and RO_Identity's .ro wear after it are gone): HandleAutoEquipItemOpcode places it by the
        // class rules (PlaceUnnamedEquipItem) and CanEquipItem asks the RO hook, whose refusals send their lines and the silent code; _SLOT goes by
        // SwapIntoStockSlotByClassRules.  Out of the form that wears it in a seated Ragnarok class's group, as a drag does (P11; O-324's default)
        if (packet.GetOpcode() == CMSG_AUTOEQUIP_ITEM || packet.GetOpcode() == CMSG_AUTOEQUIP_ITEM_SLOT)
        {
            Item* item = player->GetItemByPos(move.SourceBag, move.SourceSlot);
            ROWOWItem const* roItem = ROWOW->GetROItem(item);
            if (roItem != nullptr && roItem->Locations != 0)
            {
                // MW-DEV chunk T430 follow-up (Integrator, T456 Q1; T461; O-275 answered by Nathan, T480): out of the form with no Ragnarok class
                // to wear it (IsROGearWearable: design check S7, O-324's default), the one line, and the silent code (59 shows "cannot be
                // disenchanted" on this client)
                if (ROWOW->IsInROForm(player) == false && ROWOW->IsROGearWearable(player) == false)
                {
                    ChatHandler(player->GetSession()).SendNotification("Wear it as your Ragnarok Online identity.");
                    player->SendEquipError(InventoryResult(ROWOW_EQUIP_ERR_SILENT), item, nullptr);
                    return true;
                }
                // Design check M1, S6: a two-hander, and a right-hand-only weapon with Main Hand worn, take RO's hand choice
                if (RouteAutoEquippedHandWeapon(player, item, *roItem, move.DestinationSlot) == true)
                    return true;
            }
        }
        if (ROWOW->IsStartBagMoveRefused(player, move.SourceBag, move.SourceSlot, move.DestinationBag, move.DestinationSlot) == false)
            return false;
        ChatHandler(player->GetSession()).SendNotification("The Adventurer's Bags can't be taken off.");
        // MW-DEV chunk T430 (W4 Q2): the silent code, as EQUIP_ERR_NONE (59) shows "cannot be disenchanted" on this client; the notification is the line
        player->SendEquipError(InventoryResult(ROWOW_EQUIP_ERR_SILENT), player->GetItemByPos(move.SourceBag, move.SourceSlot), nullptr);
        return true;
    }
}

class ROWOW_IdentityPlayerScript : public PlayerScript
{
    // The character service's name in this module's lines.  T1362: setting up Midgard alone is checked and written as a Full reset's Midgard part
    static char const* GetServiceName(uint8 type)
    {
        switch (type)
        {
            case MW_CHARACTER_SERVICE_RACE_CHANGE:  return "Race change";
            case MW_CHARACTER_SERVICE_SET_UP_WORLD: return "world set up";
            default:                                return "Full reset";
        }
    }

public:
    ROWOW_IdentityPlayerScript() : PlayerScript("ROWOW_IdentityPlayerScript") {}

    // MW-DEV chunk 18.6 (18.6-PLAN 2.1; the core's 18.4a): a creation with the core create block, after the core's checks, before Player::Create.  The
    // world thread.  The module's own sections (section 2, world 1's entries) checked; false refuses the creation, the core logs the reason once
    bool CanCreateCharacterWithSections(WorldSession* /*session*/, CharacterCreateInfo const& info, std::string& reason) override
    {
        return ROWOW->CheckCreateSections(info.GetMWCreate(), info.GetName(), reason);
    }

    // MW-DEV chunk 18.6 (18.6-PLAN 2.2): right after the new character's SaveToDB, before the creation's transaction commits (only with the block):
    // the module's three rows of a character created with a Ragnarok class, in that transaction
    void OnPlayerCreateSave(Player* newChar, CharacterDatabaseTransaction trans) override
    {
        ROWOW->AppendCreateRows(newChar, trans);
    }

    // MW-DEV 18.27b (PLAN-1827b 3; Lane Core APPROVED): Ragnarok's part of the character service (ROWOW_Identity.cpp).  The world thread; the
    // character is offline.  A Full reset's Midgard part is checked as a creation's, its head written in the reset's transaction, and on a Midgard
    // gender change the gendered jobs remapped (32-K5); section 17 of the state answer
    bool CanMWCharacterService(uint32 /*accountId*/, ObjectGuid guid, uint8 type, CharacterCreateInfo const& info, std::string& reason) override
    {
        return ROWOW->CheckCharacterServiceSections(guid, info.GetMWCreate(), GetServiceName(type), reason);
    }

    void OnMWCharacterService(ObjectGuid guid, uint8 type, CharacterCreateInfo const& info, CharacterDatabaseTransaction trans) override
    {
        ROWOW->AppendCharacterServiceRows(guid, info.GetMWCreate(), GetServiceName(type), trans);
    }

    void OnMWCharacterServiceWithState(ObjectGuid guid, uint8 /*type*/, CharacterCreateInfo const& info, MWCharacterServiceStateHolder const& holder,
        CharacterDatabaseTransaction trans) override
    {
        ROWOW->AppendCharacterServiceJobRemap(guid, info.GetMWCreate(), holder, trans);
        ROWOW->AppendCharacterServiceLook(guid, info.GetMWCreate(), holder, trans); // MW-DEV4 T1316: the character list's Midgard look
    }

    void OnMWCharacterServiceStateQuery(MWCharacterServiceStateHolder& holder, ObjectGuid guid) override
    {
        ROWOW->AddCharacterServiceStateQuery(holder, guid);
    }

    void OnMWCharacterServiceState(MWCharacterServiceStateHolder const& holder, ObjectGuid guid, std::vector<MWStateSection>& sections) override
    {
        ROWOW->AppendCharacterServiceState(holder, guid, sections);
    }

    void OnMWCharacterServiceOldClasses(MWCharacterServiceStateHolder const& holder, ObjectGuid /*guid*/, std::vector<MWOldWorldClasses>& oldClasses) override
    {
        ROWOW->AppendCharacterServiceOldClasses(holder, oldClasses);
    }

    void OnPlayerSendInitialPacketsBeforeAddToMap(Player* player, WorldPacket& /*data*/) override
    {
        // Arriving on a map (by the world travel spell, any other teleport, or logging in), just after the client was sent the
        // character's spells and action bars and before it's sent the character itself: arriving in the RO world turns the character
        // into its identity, and arriving anywhere else turns it back.  The rest follows in OnPlayerMapChanged, once it's in the world
        if (ROWOW->IsEnabled == false || player == nullptr)
            return;
        // MW-DEV chunk W3b (plan 5.3, review S4; fix batch S0): FIRST, before the identity is loaded (IsLoginRefused decides from the database before any
        // identity row is read) and before any form, look or start item: a character with an identity the carried-set cut could not mark in state 2 (its
        // own bags are only in that identity's old put away rows, which nothing reads any more) or in an unknown state is kicked from here.  A Game Master
        // repairs the data (.ro carried list names the skip) and the next start cuts it.  Its rows stay exactly as they were (SaveIdentity writes none)
        if (ROWOW->IsLoginRefused(player) == true)
        {
            ROWOW->KickRefusedLogin(player);
            return;
        }
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        bool isROMap = ROWOW->IsROMap(player->GetMapId());
        // MW-DEV chunk R3 (R3-PLAN C5 a; research 15e D541): into Midgard out of the form, the Primary's identity comes into use first (from the empty
        // identity: nothing saved, no item moved), so the form below plays it.  After W3b's refusal above, before EnterROForm.  Otherwise EnterROForm
        // refuses and the session update swaps (C5 b)
        if (isROMap == true && identity->IsInForm == false)
            identity = ROWOW->UseMidgardPrimaryIdentityAtArrival(player);
        if (isROMap == true && identity->IsInForm == true)
            ROWOW->SendROFormClientSpellsAndActions(player, *identity); // From one RO map to another: the form's again
        else if (isROMap == true)
        {
            // MW-DEV chunk 31-B23 (B23-PLAN 5.1 L1, C4; design check S2): the lent part before the form's spells and buttons, only when the form is being
            // entered here (the core's login load is silent: GetWantedLentID reads IsClassLent).  An arrival already in the form leaves a waiting change
            // to the session update, which regrants and sends (L3).  A World Travel arrival read it inside the swap above (L2); this then has nothing to do
            ROWOW->UpdateLentIdentity(player, *identity, "the arrival", ROWOW_LENT_LOAD_ARRIVAL);
            ROWOW->EnterROForm(player);
        }
        else if (identity->IsInForm == true)
            ROWOW->LeaveROForm(player);
        ROWOW->SendWorldTravelSpellsToClient(player); // The client was just sent every spell, the travel spells too
        // The look of the character's identity for the world it arrives in, before any client is sent the character: a look isn't saved, so a
        // login loads the character in its own body, and another world may show another identity.  Put on only after the arrival, the character
        // was seen in its own body first and its model was loaded twice (it was gone for a moment while the second loaded; Nathan 2026-11-10)
        ROWOW->RefreshWorldIdentityLook(player, true);
    }

    void OnPlayerMapChanged(Player* player) override
    {
        if (ROWOW->IsEnabled == false || player == nullptr || ROWOW->IsLoginRefused(player) == true) // (W3b fix batch S0)
            return;
        ROWOW->CompleteROFormChange(player);
        if (ROWOW->IsInROForm(player) == true)
            ROWOW->GetIdentity(player)->IsArrivalFloorCheckPending = true;
        ROWOW->GetIdentity(player)->MapKey = ROWOW->GetUnitMapKey(player); // This map change's done: UpdateMapKey only takes those the core doesn't see
    }

    void OnPlayerBeforeSendChatMessage(Player* player, uint32& /*type*/, uint32& /*lang*/, std::string& msg) override
    {
        // A Super Novice's Guardian Angel prayer is said in chat
        if (ROWOW->IsEnabled == false || player == nullptr || ROWOW->IsInROForm(player) == false)
            return;
        ROWOW->PCSuperNoviceCall(player, msg);
    }

    void OnPlayerUpdate(Player* player, uint32 p_time) override
    {
        // MW-DEV chunk W3b (fix batch S0): a character refused at login does nothing more in the updates before its kick's logout
        if (ROWOW->IsLoginRefused(player) == true)
            return;
        ROWOWIdentity* stowingIdentity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        // MW-DEV stage 10 chunk 10.11's fix batch (N4): the pet and followers put away for a far teleport that was refused after the hook come back, once
        // no teleport is under way or waiting (a delayed one keeps its far flag until its re-entry at the end of an update, which clears it when
        // refused) and the character is still on that map
        if (stowingIdentity != nullptr && stowingIdentity->AreCompanionsAwayForTeleport == true && player->IsBeingTeleported() == false)
        {
            stowingIdentity->AreCompanionsAwayForTeleport = false;
            if (player->GetMapId() == stowingIdentity->CompanionsAwayMapID && player->GetInstanceId() == stowingIdentity->CompanionsAwayInstanceID &&
                ROWOW->IsEnabled == true && ROWOW->IsInROForm(player) == true)
            {
                ROWOW->PetArrive(player);
                ROWOW->FollowerArrive(player);
                LOG_INFO("module.ROWOW", "OnPlayerUpdate: {} on map {}: the teleport did not happen; its pet and followers came back ({})", player->GetName(), player->GetMapId(),
                    ROWOW->GetCompanionsText(player));
            }
        }

        ROWOW->UpdateNaturalRegen(player, p_time);
        ROWOW->UpdateDruidForm(player, p_time);
        ROWOW->UpdateDruidShiftCost(player); // In every world: the aura comes off out of the form
        ROWOW->UpdateRestingRestoration(player, p_time);
        ROWOW->UpdateSkillSPCosts(player, p_time);
        ROWOW->UpdateStatusChanges(player);
        ROWOW->UpdateWorldIdentity(player, p_time); // In every world: the look of the character's identity for it
        ROWOW->UpdateJobField(player); // In every world: the RO job other clients' tooltips name (0 out of the form)
        ROWOW->UpdateMidgardAchievementCheck(player); // In every world: a Midgard achievement held back (GM mode, the login's loading)
        if (ROWOW->IsEnabled == false || ROWOW->IsInROForm(player) == false)
            return;
        // The character's pet stays put away in the form, whatever summoned it again (the core on arrival or at login).  With class pets on, the core
        // keeps the put-away numbers for the whole form (chunk 24-P6), so only a pet that is out asks for it
        if (ROWOW->HasCharacterPetOut(player) == true || (Player::IsClassPetsEnabled() == false && player->GetTemporaryUnsummonedPetNumber() != 0))
            ROWOW->StowCharacterPet(player, *ROWOW->GetIdentity(player));
        ROWOW->UpdateFreeCastAttack(player);
        ROWOW->CheckNoSaveArrival(player);
        ROWOW->UpdateMapKey(player);
        ROWOW->CheckArrivalFloor(player);
        ROWOW->UpdateTeleportEntryLook(player);
        ROWOW->UpdateLoginDeath(player, p_time);
        ROWOW->UpdateSkillUnitMove(player);
        ROWOW->UpdateSkillCastMove(player);
        ROWOW->UpdateInvincibleTimer(player);
        ROWOW->UpdateAutoBonuses(player);
        ROWOW->UpdateSpiritBalls(player);
        ROWOW->UpdateSkillSit(player);
        ROWOW->UpdateUnitRun(player);
        ROWOW->UpdateParty(player, p_time);
        ROWOW->UpdatePet(player, p_time);
        ROWOW->UpdateFollowers(player, p_time);

        // A vendor or buyer stays sitting by its shop: standing up closes it
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        if (identity->IsVending == true && (player->IsSitState() == false || player->isMoving() == true))
            ROWOW->VendingCloseVending(player);
        if (identity->BuyingStore != nullptr && (player->IsSitState() == false || player->isMoving() == true))
            ROWOW->BuyingStoreClose(player);
    }

    void OnPlayerLogout(Player* player) override
    {
        if (ROWOW->IsEnabled == true)
            ROWOW->ClearFormEntryPending(player, "logout"); // MW-DEV chunk R3 (R3-DESIGN-CHECK S5): memory only
        ROWOW->SetKeptLookSubject(player, false); // MW-DEV4 T1284: memory only (its guid is never a subject past the logout)
        // MW-DEV chunk W3b phase B (delta 1, PHASEB-PLAN 6): a start store still waiting at the logout (in the form or not: a .ro create off the RO world
        // too) has its unworn items mailed, no bag (the next login's refill gives them).  A mail, not W2.3 (never asked from a logout hook)
        // (T532, reviewed in RO-GCD-refusal's proof, GCD-PROOF F-1: no guard for a logout without the save.  Both ways an identity is made, .ro create and
        // the first arrival, save it right after its start items, so the next login never makes it again and this mail is its store's only delivery: skipping
        // it would lose the unworn items.  A double give needs GM .mwdebug nosavelogout marked BEFORE the identity is made (its save then writes nothing))
        if (ROWOW->IsEnabled == true && ROWOW->IsLoginRefused(player) == false)
            if (ROWOWIdentity* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity"); identity != nullptr && identity->IsStartStorePending == true)
                ROWOW->MailStartStoreItems(player, *identity, "the character logged out first");
        // unit_remove_map's skill_clear_unitgroup and vending_closevending (no autotrade), its pet going with it, and party_send_logout
        if (ROWOW->IsEnabled == false || ROWOW->IsInROForm(player) == false)
            return;
        ROWOW->WriteLookSnapshot(player, "logout"); // MW-DEV4 chunk 18.16: the logout's save wrote it already, unless that save wrote nothing
        ROWOW->VendingCloseVending(player);
        ROWOW->BuyingStoreClose(player);
        ROWOW->SkillClearUnitGroup(player);
        ROWOW->SkillClearTimerSkill(player);
        ROWOW->PetLeaveMap(player);
        ROWOW->FollowerLeaveMap(player, false);
        ROWOW->PartyRemoveMember(player);
    }

    // MW-DEV4 RO-QUEUE 21a (21a-PLAN 4; E:\MW\SHARED.md section 11 "Module guardians"): a press on the stock pet bar or frame for a module guardian of world 1
    // (the homunculus, summon properties 6991) is mod-rowow's, always answered (ROWOWMod::HomPetCommand); another world's is its module's.  This script has
    // no hook list, so PLAYERHOOK_ON_BEFORE_PET_COMMAND is on with the rest
    bool OnPlayerBeforePetCommand(Player* player, Unit* pet, uint8 flag, uint32 actionOrSpell, ObjectGuid target, Position const* /*dest*/) override
    {
        if (player == nullptr || pet == nullptr || MWModuleGuardians::GetWorld(pet) != MW_WORLD_MIDGARD)
            return false;
        return ROWOW->HomPetCommand(player, pet, flag, actionOrSpell, target);
    }

    bool OnPlayerCanRegenerate(Player* player) override
    {
        // The form has RO's natural regen instead (UpdateNaturalRegen)
        return ROWOW->IsInROForm(player) == false;
    }

    // MW-DEV4 30-M5 (Lane RO; 30M5-PLAN 3.1): the Meta bonus vector changed.  The core worked out its own numbers first (UpdateAllStats, the speeds, the
    // controlled units' max health), so in the form RO's status goes again with the new vector (ROWOWMod::OnROMetaBonusChanged).  This script has no
    // hook list, so PLAYERHOOK_ON_META_BONUS_CHANGED is on with the rest
    void OnPlayerMetaBonusChanged(Player* player) override
    {
        if (ROWOW->IsEnabled == true)
            ROWOW->OnROMetaBonusChanged(player);
    }

    bool OnPlayerCanUseClassAbilities(Player* player) override
    {
        // The form is an RO job, not the character's class: mod-everquest's class auras stay off it (they came back every 2 s)
        return ROWOW->IsInROForm(player) == false;
    }

    bool OnPlayerCanAutoRelease(Player* player) override
    {
        // An RO death has no spirit: it lies dead until "Return to save point", past the release timer and through a logout (pc_dead)
        return ROWOW->IsInROForm(player) == false;
    }

    // (MW-DEV chunk W3b: the logout, combat and death no longer put the Ragnarok page's bags away: the carried sets are gone)
    void OnPlayerJustDied(Player* player) override
    {
        // RO's restart window has no countdown: with the release timer shown, the client's death window would close by itself
        if (ROWOW->IsEnabled == false || ROWOW->IsInROForm(player) == false)
            return;
        player->ApplyModFlag(PLAYER_FIELD_BYTES, PLAYER_FIELD_BYTE_RELEASE_TIMER, false);
    }

    void OnPlayerLogin(Player* player) override
    {
        if (ROWOW->IsEnabled == false)
            return;

        // MW-DEV chunk W3b (plan 5.3, review S4; fix batch S0): a character refused at login (IsLoginRefused, decided at its first identity load, before
        // the arrival) was kicked at its arrival; nothing more is done for it here (no placement, link, adoption, start item or login event)
        if (ROWOW->IsLoginRefused(player) == true)
        {
            ROWOW->KickRefusedLogin(player); // (Kicked already: a no-op)
            return;
        }

        // Every character has the world travel spell (new ones start with it) and Order, which is in the spell book in the RO world only.  Added without
        // learnSpell's learn packet: the client puts a spell it's told was learned on an empty action bar button (up to level 10), and Order is never the
        // character's own button (the form's bars are its identity's).  The client is told quietly after, by SendWorldTravelSpellsToClient.  World Return is
        // no one's any more (T1317): a character that knew it loses it here, from its buttons too
        bool isTravelSpellOnButtons = false;
        bool isTravelSpellNew = false; // Added on this login (a new character): the client's initial spell list lacked it
        for (uint32 spellID : { uint32(ROWOW_SPELL_WORLD_TRAVEL), uint32(ROWOW_SPELL_WORLD_RETURN), uint32(ROWOW_SPELL_FOLLOWER_ORDER) })
        {
            if (spellID != ROWOW_SPELL_WORLD_RETURN && player->HasSpell(spellID) == false && sSpellMgr->GetSpellInfo(spellID) != nullptr &&
                sScriptMgr->OnPlayerCanLearnSpell(player, spellID) == true)
                if (player->addSpell(spellID, SPEC_MASK_ALL, true) == true)
                {
                    sScriptMgr->OnPlayerLearnSpell(player, spellID);
                    if (spellID == ROWOW_SPELL_WORLD_TRAVEL)
                        isTravelSpellNew = true;
                }
            // One the client placed before (characters made before this) comes off the character's own buttons; the travel spell stays where the
            // player put it (R4: it is cast from the book or a button in every world)
            if (spellID == ROWOW_SPELL_WORLD_TRAVEL)
                continue;
            for (uint8 button = 0; button < MAX_ACTION_BUTTONS; ++button)
            {
                ActionButton const* actionButton = player->GetActionButton(button);
                if (actionButton != nullptr && actionButton->GetType() == ACTION_BUTTON_SPELL && actionButton->GetAction() == spellID)
                {
                    player->removeActionButton(button);
                    isTravelSpellOnButtons = true;
                }
            }
        }
        bool isWorldReturnGone = player->HasSpell(ROWOW_SPELL_WORLD_RETURN);
        if (isWorldReturnGone == true)
            player->removeSpell(ROWOW_SPELL_WORLD_RETURN, SPEC_MASK_ALL, false, false);
        if (isTravelSpellOnButtons == true && ROWOW->IsInROForm(player) == false)
            player->SendActionButtons(1); // (In the form the client has the identity's buttons)
        ROWOW->SendWorldTravelSpellsToClient(player, isTravelSpellNew, isWorldReturnGone);

        // The Midgard achievements of a character whose identities (any of them, MW-DEV R2) are already past their levels
        ROWOW->CheckMidgardAchievements(player);

        // MW-DEV chunk R1 (research 15e sections 3 and 4; in the 10.3 fill's place): the placement links the character's waiting identities to classes by
        // depth and list order (held; ROWOW_ClassHandler.cpp RunIdentityPlacement), before the border's arrival repair (the player's first
        // update); and the identity in use is looked at again by the next update.  MW-DEV chunk W3b phase B (G17, G10, PHASEB-PLAN 5.2 and 6): every
        // linked class is an adoption trigger (the session update adopts what is not adopted yet, one attempt per world tick, and reads the adopted
        // ones' markers for the refill), and the refill of the adopted classes' empty bag places follows
        ROWOW->RunIdentityPlacement(player);
        ROWOWClassLinks* links = ROWOW->GetClassLinks(player);
        links->IsIdentitySelectPending = true;
        ROWOW->MarkROProgression(player); // MW-DEV chunk 35-R1b (M10)
        for (auto const& linkPair : links->LinksByClassID)
            links->RequestAdoption(linkPair.first);
        links->IsRefillPending = true;
        // MW-DEV4 chunk R8b-5 (D763): the worn-gear migration looks at the linked identities' old world-1 sets once the player is settled
        links->IsWornMigrationPending = true;
        links->IsWornMigrationBagLineSent = false;

        // The pet loads after the character is placed on the map, so it's put away again here
        if (ROWOW->IsInROForm(player) == true)
        {
            player->ApplyClassPetPlaceRule(); // Chunk 24-P6: every class's pet (class pets off: the one pet, as before)
            ROWOW->GetIdentity(player)->IsNoSaveLoginPending = ROWOW->HasMapFlag(player, "nosave");
        }
    }

    // MW-DEV4 chunk 18.16 (E:\MW\SHARED.md section 11; the core's look seam, MW-DEV 18.15a): the framed character list's world 1 look, the Midgard look
    // snapshot of each listed character with a valid v1 row (ROWOW_LookSnapshot.cpp).  Phase 1 (OnPlayerCharEnumLooksQuery) is not used: a module has no
    // prepared statement for its own table, so the rows are read here (AddLookSnapshotsToEnum's FALLBACK note).  World thread
    void OnPlayerCharEnumLooks(MWEnumQueryHolder const& /*holder*/, std::vector<ObjectGuid> const& guids, MWEnumLooks& looks) override
    {
        ROWOW->AddLookSnapshotsToEnum(guids, looks);
    }

    void OnPlayerDeleteFromDB(CharacterDatabaseTransaction trans, uint32 guid) override
    {
        // The character's RO rows go with it, or a character given its GUID would inherit them.  A pet's row is its egg's, which may outlive the character
        // (in account storage, with another character, in a mail or the guild bank): it goes only with no such egg.  Fame's lists had the character's name
        if (ROWOW->IsEnabled == false)
            return;
        // A pet's OwnerGUID is the identity that last hatched it (any of the character's identities), before the identities' rows go.  MW-DEV chunk R2
        // (R2-PLAN B2): the identities are GetCharacterIdentityIDs' (the GUID, the save slot rows, the links, the placement rows: the set the subqueries
        // here read before; no cut markers), read as the transaction is built, as DeleteCharacterIdentityRows does
        std::string ownerIDs;
        for (ObjectGuid::LowType identityID : ROWOW->GetCharacterIdentityIDs(guid, false))
            ownerIDs += Acore::StringFormat("{}{}", ownerIDs.empty() == true ? "" : ",", identityID);
        trans->Append("DELETE `pet` FROM `mod_rowow_pet` `pet` WHERE `pet`.`OwnerGUID` IN ({}) AND "
            "NOT EXISTS (SELECT 1 FROM `item_instance` `egg` WHERE (`egg`.`owner_guid` <> {} OR `egg`.`guid` IN (SELECT `item` FROM `account_bank_item`)) AND "
            "SUBSTRING_INDEX(SUBSTRING_INDEX(`egg`.`enchantments`, ' ', {}), ' ', -1) COLLATE utf8mb4_bin = CAST(`pet`.`PetID` + {} AS CHAR) COLLATE utf8mb4_bin)",
            ownerIDs, guid, uint32(ROWOW_ITEM_PET_ENCHANTMENT_SLOT) * 3 + 1, ROWOW_ITEM_PET_ENCHANTMENT_START);
        ROWOW->DeleteCharacterIdentityRows(guid, trans);
        ROWOW->DeleteLookSnapshot(guid); // MW-DEV4 chunk 18.16: its own statement, outside trans (a missing table never fails the delete)
        ROWOW->LoadFameLists(guid);
    }

    // MergedWorlds (MW-DEV4 O-295 item 3; Nathan "Fix 1 now, queue 2 and 3", ruling T757: .pdump carries everything): a .pdump load's new ids for
    // mod-rowow's own id spaces (the core's GUID_TYPE_MODULE_ID columns; asked once per kind and old id).  "rowow_identity": slot 1's identity is the
    // character guid, so the dumped character's guid becomes the loaded one's (the core's contract: its character-keyed rows take that guid); any other
    // identity takes the next ID of the counter every slot, class link and creation takes (++LastIdentityID, atomic; in a standby rollover window it
    // already starts ROWOW_ROLLOVER_ID_BLOCK above the old release's, LoadLastIdentityID).  "rowow_pet": the next pet ID, as a tamed egg's
    // (++LastPetID, atomic).  An ID given to a load that then stops is only skipped, as a creation's that does not commit.  With the module off the
    // pet counter was never read (LoadPetNextID returns first; LoadPetData's read before ROWOW (b)), so no ID is given and the core stops the load.  The thread of the load command.
    // O-295 T817 (core af7b9e692, Rev 3; Integrator T817: traded-egg adoption): an identity outside the dump's own set (inDumpSet false) is a foreign
    // owner: a traded egg's pet still names the seller's identity that last hatched it.  It is adopted to slot 1 (newCharGuid), so the pet's
    // OwnerGUID never names another character's identity here; every foreign identity maps to that one ID
    bool OnPlayerDumpAllocateModuleId(std::string const& kind, std::string const& /*table*/, std::string const& /*column*/, uint32 oldId, uint32 oldCharGuid,
        uint32 newCharGuid, bool inDumpSet, uint32& newId) override
    {
        if (kind == "rowow_identity")
        {
            if (ROWOW->IsEnabled == false)
                return false;
            newId = oldId == oldCharGuid || inDumpSet == false ? newCharGuid : ++ROWOW->LastIdentityID;
            return true;
        }
        if (kind == "rowow_pet")
        {
            if (ROWOW->IsEnabled == false)
                return false;
            newId = ++ROWOW->LastPetID;
            return true;
        }
        return false; // Not ours
    }

    // MergedWorlds (MW-DEV4 O-295 item 3; Nathan "Fix 1 now, queue 2 and 3", T757): a .pdump load's rows are in trans; an egg names its pet in an
    // enchantment (ROWOW_ITEM_PET_ENCHANTMENT_SLOT, ROWOW_ITEM_PET_ENCHANTMENT_START + PetID, GetEggPetID), which the core can't read.
    // The egg takes its pet's new PetID (the "rowow_pet" map); an egg whose pet was not in the dump is cleared (0, an empty egg) so it can never name
    // another character's pet here.  The hook gives the id maps, not the rows, so the new text is computed by SQL in trans, after the rows' INSERTs:
    // in item_instance (the dump's items, by their new guids: bags, bank, mail) and in mod_rowow_identity_cart (the loaded identities' carts).
    // Both tables' enchantments are space-separated decimal tokens: item_instance has 3 per slot (id duration charges, Item::SaveToDB, a trailing
    // space), so the id is token slot*3+1; the cart has 1 per slot (SaveIdentityCart, no trailing space), so it's token slot+1.  One
    // UPDATE per table and batch with one CASE (a new PetID can equal another old one in the same dump, so one UPDATE per pet would rewrite twice).
    // Only tokens past START are touched (10 digits, compared as text: no CAST, so a strict sql_mode has nothing to warn about)
    void OnPlayerDumpLoaded(uint32 newCharGuid, PlayerDumpIdMaps const& maps, CharacterDatabaseTransaction trans) override
    {
        if (ROWOW->IsEnabled == false)
            return;
        std::string petCases;
        uint32 petCount = 0;
        std::string identityIDs = std::to_string(newCharGuid);
        for (auto const& [key, newID] : maps.ModuleIds)
        {
            if (key.first == "rowow_pet")
            {
                petCases += Acore::StringFormat(" WHEN '{}' THEN '{}'", ROWOW_ITEM_PET_ENCHANTMENT_START + key.second, ROWOW_ITEM_PET_ENCHANTMENT_START + newID);
                ++petCount;
            }
            else if (key.first == "rowow_identity" && newID != newCharGuid)
                identityIDs += Acore::StringFormat(",{}", newID);
        }
        static_assert(ROWOW_ITEM_PET_ENCHANTMENT_START >= 1000000000u, "An egg's token is compared as 10 digits of text");
        auto appendEggUpdate = [&](char const* table, uint32 tokenNumber, std::string const& guids)
        {
            std::string const token = Acore::StringFormat("SUBSTRING_INDEX(SUBSTRING_INDEX(`enchantments`, ' ', {}), ' ', -1)", tokenNumber);
            std::string const newToken = petCases.empty() == true ? std::string("'0'") : Acore::StringFormat("CASE {}{} ELSE '0' END", token, petCases);
            trans->Append(Acore::StringFormat("UPDATE `{}` SET `enchantments` = CONCAT(SUBSTRING_INDEX(`enchantments`, ' ', {}), ' ', {}, "
                "SUBSTRING(`enchantments`, CHAR_LENGTH(SUBSTRING_INDEX(`enchantments`, ' ', {})) + 1)) WHERE `guid` IN ({}) AND "
                "CHAR_LENGTH(`enchantments`) - CHAR_LENGTH(REPLACE(`enchantments`, ' ', '')) >= {} AND CHAR_LENGTH({}) = 10 AND {} > '{}'",
                table, tokenNumber - 1, newToken, tokenNumber, guids, tokenNumber - 1, token, token, ROWOW_ITEM_PET_ENCHANTMENT_START));
        };
        uint32 const itemTokenNumber = uint32(ROWOW_ITEM_PET_ENCHANTMENT_SLOT) * 3 + 1;
        std::string itemGuids;
        uint32 batchCount = 0;
        for (auto const& itemPair : maps.Items)
        {
            itemGuids += Acore::StringFormat("{}{}", itemGuids.empty() == true ? "" : ",", itemPair.second);
            if (++batchCount == 1000)
            {
                appendEggUpdate("item_instance", itemTokenNumber, itemGuids);
                itemGuids.clear();
                batchCount = 0;
            }
        }
        if (itemGuids.empty() == false)
            appendEggUpdate("item_instance", itemTokenNumber, itemGuids);
        appendEggUpdate("mod_rowow_identity_cart", uint32(ROWOW_ITEM_PET_ENCHANTMENT_SLOT) + 1, identityIDs); // A base table (ROWOW_Cart.cpp reads it unguarded)
        // MW-DEV4 chunk R8b-5 (Lane Core's answer, O-295): the old worn sets' set_keys (identity ids) take the new ids
        ROWOW->AppendWornMigrationDumpRemap(newCharGuid, maps, trans);
        LOG_INFO("module.ROWOW", "ROWOW .pdump load of character {} (was {}): the eggs of {} pets take their new pet IDs, in {} items and the carts of "
            "identities {}; an egg whose pet is not in the dump is emptied", newCharGuid, maps.OldCharGuid, petCount, maps.Items.size(), identityIDs);
    }

    // MergedWorlds (MW-DEV4 O-295 T817; Nathan "Fix 1 now, queue 2 and 3"; Integrator T817: traded-egg adoption; core af7b9e692, Rev 3): a .pdump
    // write's "rowow_pet" ids, which no core source finds: mod_rowow_pet is keyed by PetID, and a pet's OwnerGUID is the identity that last hatched it
    // (a traded egg's pet still names the seller's).  So the pets are the character's eggs' (GetEggPetID's rule on the stored text: the enchantment
    // past ROWOW_ITEM_PET_ENCHANTMENT_START): its item_instance rows (owner_guid; 3 tokens per slot, Item::SaveToDB) and its identities' carts
    // (1 token per slot, SaveIdentityCart), plus the hatched pet that's out (IsIncubate 0, owned by one of its identities: hatching destroys the
    // egg, ROWOW_Pet.cpp PetSelectEgg).  "rowow_identity" is complete here (ModuleIdKinds order).  The thread of the write command: synchronous reads.
    // Not gated on IsEnabled: the dump carries the rows either way (the load refuses with the module off)
    void OnPlayerDumpCollectModuleIds(std::string const& kind, uint32 charGuid, PlayerDumpIdSets const& collected, std::set<uint32>& ids) override
    {
        if (kind != "rowow_pet")
            return;
        // The egg's PetID in an enchantments text, 0 for none: tokenIndex is 0-based (item_instance slot*3, the cart slot)
        auto addEggPetID = [&ids](std::string const& enchantments, size_t tokenIndex)
        {
            std::vector<std::string_view> tokens = Acore::Tokenize(enchantments, ' ', false);
            if (tokenIndex >= tokens.size())
                return;
            Optional<uint32> enchantment = Acore::StringTo<uint32>(tokens[tokenIndex]);
            if (enchantment.has_value() == true && *enchantment > ROWOW_ITEM_PET_ENCHANTMENT_START)
                ids.insert(*enchantment - ROWOW_ITEM_PET_ENCHANTMENT_START);
        };
        if (QueryResult result = CharacterDatabase.Query("SELECT `enchantments` FROM `item_instance` WHERE `owner_guid` = {}", charGuid))
        {
            do
                addEggPetID(result->Fetch()[0].Get<std::string>(), size_t(ROWOW_ITEM_PET_ENCHANTMENT_SLOT) * 3);
            while (result->NextRow());
        }
        // The identities' rows, in IN lists of at most 1000 uint32 values
        std::set<uint32> const& identityIDs = collected.GetModuleIds("rowow_identity");
        std::vector<std::string> identityLists;
        uint32 listCount = 0;
        for (uint32 identityID : identityIDs)
        {
            if (listCount++ % 1000 == 0)
                identityLists.emplace_back();
            identityLists.back() += Acore::StringFormat("{}{}", identityLists.back().empty() == true ? "" : ",", identityID);
        }
        for (std::string const& identityList : identityLists)
        {
            if (QueryResult result = CharacterDatabase.Query("SELECT `enchantments` FROM `mod_rowow_identity_cart` WHERE `guid` IN ({})", identityList))
            {
                do
                    addEggPetID(result->Fetch()[0].Get<std::string>(), size_t(ROWOW_ITEM_PET_ENCHANTMENT_SLOT));
                while (result->NextRow());
            }
            if (QueryResult result = CharacterDatabase.Query("SELECT `PetID` FROM `mod_rowow_pet` WHERE `IsIncubate` = 0 AND `OwnerGUID` IN ({})", identityList))
            {
                do
                    if (uint32 petID = result->Fetch()[0].Get<uint32>())
                        ids.insert(petID);
                while (result->NextRow());
            }
        }
        LOG_INFO("module.ROWOW", "ROWOW .pdump write of character {}: {} pets (its eggs' in its items and the carts of {} identities, and its hatched pets)",
            charGuid, ids.size(), identityIDs.size());
    }

    bool OnPlayerCanInitTrade(Player* player, Player* target) override
    {
        // clif_parse_TradeRequest's pc_cant_act and trade_traderequest: neither side busy with a shop, a room or an NPC, whose script could use up what
        // the trade offers.  World thread, with the maps idle
        if (ROWOW->IsEnabled == false || ROWOW->IsInROForm(player) == false)
            return true;
        auto isBusy = [](Player* trader)
        {
            return ROWOW->PCCantAct(trader) == true || ROWOW->GetIdentity(trader)->NpcRun != nullptr;
        };
        if (isBusy(player) == false && isBusy(target) == false)
            return true;
        ChatHandler(player->GetSession()).SendNotification("You can't trade right now.");
        return false;
    }

    void OnPlayerSellItemMoney(Player* player, uint32& money) override
    {
        // Overcharge raises what an RO shop pays for an item (pc_modifysellvalue)
        if (ROWOW->IsEnabled == true && ROWOW->IsInROForm(player) == true)
            money = uint32(ROWOW->PCModifySellValue(player, int32(money)));
    }

    bool OnPlayerCanBuybackItem(Player* player, Item* item) override
    {
        // An item comes back for the money it sold for, which never crosses between zeny and the character's money: an RO item (only an RO shop buys
        // one, and only in the form) only in the form, for zeny, and the character's own things only out of it (Nathan 2026-11-13: RO buyback, which
        // RO itself has none of).  What the form sold is dropped when it ends (LeaveROForm), so another identity's zeny can't buy it back either
        if (ROWOW->IsEnabled == false)
            return true;
        return ROWOW->IsSoldForZeny(item->GetEntry()) == ROWOW->IsInROForm(player);
    }

    bool OnPlayerBeforeTeleport(Player* player, uint32 mapid, float x, float y, float z, float orientation, uint32 /*options*/, Unit* /*target*/) override
    {
        // Remember where the character came into the RO world from, and where the identity left it, for the world travel spell
        if (ROWOW->IsEnabled == false || player == nullptr)
            return true;
        // No way into the RO world for a client without Ragnarok Online's content (ROWOW_Content.cpp), whatever sends it there: the world travel
        // spell, a GM's teleport, a summon, a portal.  Before anything below is done for the trip
        if (ROWOW->IsROMap(mapid) == true && ROWOW->HasRagnarokContent(player) == false)
        {
            ROWOW->SendRagnarokContentMissingMessage(player);
            return false;
        }
        if (player->IsInWorld() == false)
            return true;
        if (ROWOW->IsROMap(mapid) == true && ROWOW->IsInROForm(player) == false)
            ROWOW->EndEverQuestMentorshipForROWorld(player); // No mentorship in the RO world, ended before the arrival keeps the character's level
        if (ROWOW->IsInROForm(player) == true)
        {
            // A warp off the map takes the player's ground skills and its shop with it (clear_skills_on_warp); a warp on the map ends in the
            // same invincibility as an arrival (clif_parse_LoadEndAck), from the spot it lands on
            ROWOW->VendingCloseVending(player);
            ROWOW->BuyingStoreClose(player);
            if (ROWOW->GetIdentity(player)->ChatRoomID != 0)
                ROWOW->ChatLeaveChat(player, false); // unit_remove_map's, on the same map too
            if (mapid != player->GetMapId())
            {
                // MW-DEV4 chunk 18.16: off the RO world, the last Midgard look while the form and its RO gear are still on (before the map changes)
                if (ROWOW->IsROMap(mapid) == false)
                    ROWOW->WriteLookSnapshot(player, "leaving Midgard");
                ROWOW->SkillClearUnitGroup(player);
                ROWOW->SkillClearTimerSkill(player);
                std::string const companionsBefore = ROWOW->GetCompanionsText(player); // MW-DEV stage 10 chunk 10.11's fix batch, for the log below
                ROWOW->PetLeaveMap(player);
                ROWOW->FollowerLeaveMap(player, true);
                // MW-DEV stage 10 chunk 10.11's fix batch (N4): this hook runs before the core's own refusals and again at a delayed teleport's
                // re-entry; a teleport refused after it brings them back (OnPlayerUpdate below)
                ROWOWIdentity* awayIdentity = ROWOW->GetIdentity(player);
                awayIdentity->AreCompanionsAwayForTeleport = true;
                awayIdentity->CompanionsAwayMapID = player->GetMapId();
                awayIdentity->CompanionsAwayInstanceID = player->GetInstanceId();
                LOG_INFO("module.ROWOW", "OnPlayerBeforeTeleport: {} on map {} to map {}: its pet and followers put away (before: {}; now: {})", player->GetName(),
                    player->GetMapId(), mapid, companionsBefore, ROWOW->GetCompanionsText(player));
            }
            else
            {
                ROWOW->FollowerMasterWarp(player, x, y, z, orientation);
                ROWOW->PCSetInvincibleTimer(player);
                ROWOWIdentity* identity = ROWOW->GetIdentity(player);
                identity->InvinciblePositionX = x;
                identity->InvinciblePositionY = y;

                // Into another part of a stitched map: an arrival on another RO map, whose floor is checked once it lands (UpdateMapKey ends the
                // rest of what the map change ends)
                ROWOWPosition destination;
                destination.MapID = mapid;
                destination.X = x;
                destination.Y = y;
                if (ROWOW->GetPositionMapKey(destination) != ROWOW->GetUnitMapKey(player))
                    identity->IsArrivalFloorCheckPending = true;
            }
        }
        bool isOnROMap = ROWOW->IsROMap(player->GetMapId());
        if (isOnROMap == ROWOW->IsROMap(mapid))
            return true;
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        ROWOWPosition& position = isOnROMap == true ? identity->LastPosition : identity->ReturnPosition;
        position.IsSet = true;
        position.MapID = player->GetMapId();
        position.X = player->GetPositionX();
        position.Y = player->GetPositionY();
        position.Z = player->GetPositionZ();
        position.O = player->GetOrientation();
        return true;
    }

    // MW-DEV4 round 33 (18.19r, OnPlayerLoginIdentityLeft; PLAN s1815 Rev 1 S7, Q-R2): a login by world identity crossed into or out of Midgard with no
    // teleport (the player isn't in the world, so OnPlayerBeforeTeleport never saw it).  savedSpot is S*, the core's corrected saved spot (a
    // battleground's entry point, a flight's last node, else the saved position): it takes the place of the departure spot OnPlayerBeforeTeleport
    // reads off the player.  The world thread inside Player::LoadFromDB, after OnPlayerLoadFromDB; the class set is still the saved world's, so the
    // identity in use is the one the load puts in use for it.  GetIdentity is the login's own load (its rows are read here when no hook read them
    // before, as OnPlayerLogin's would); the positions are set in memory only, written by the identity's next save or put away:
    // - Into Midgard: the identity in use (out of Midgard the empty one, ID 0) gets S* as its return position, as a departure into the RO world does;
    //   the Midgard identity that comes into use then takes it over (SwapIdentityInUse's tripReturnPosition, from UseMidgardPrimaryIdentityAtArrival or
    //   the session update's UseClassIdentity after the core's seat; AppendPendingTripReturnPosition when the swap waits), so the way back out goes to
    //   S*, not the bind point.  S* inside a dungeon or raid is its go-back trigger, as the core folds its own return to S* (PlayerLoginIdentity.cpp,
    //   18.19 review S3) and mod-cityofheroes its hero's (FoldInstancedSpot): the way back out never opens an instance.  With no valid go-back trigger the
    //   return position is kept
    // - Out of Midgard: a made identity in use gets S* as its last position (the travel spell's way back in), as a departure off the RO world or a
    //   login put out of it without the content (ROWOW_ContentPlayerScript::OnPlayerLogin) does.  The form saved on comes off at the arrival
    //   (OnPlayerMapChanged at the login's AddPlayerToMap, before the core's seat: CompleteROFormChange's WasInFormAtLoad), as for any login off an RO
    //   map; its pet, shop, chat room and skills left with the logout already
    // Nothing for a login that touches no Midgard, or one refused (IsLoginRefused: nothing of its identity is put in use or saved)
    void OnPlayerLoginIdentityLeft(Player* player, uint8 savedWorld, WorldLocation const& savedSpot, uint8 newWorld) override
    {
        if (ROWOW->IsEnabled == false || player == nullptr || (savedWorld == MW_WORLD_MIDGARD) == (newWorld == MW_WORLD_MIDGARD))
            return;
        if (ROWOW->IsLoginRefused(player) == true)
            return;
        bool const isEntering = newWorld == MW_WORLD_MIDGARD;
        char const* const direction = isEntering == true ? "enters" : "leaves";
        char const* const kind = isEntering == true ? "return" : "last";
        // S* is on an RO map exactly when the saved world is Midgard; one that isn't (no RO map left, a map moved) is kept out of the identity
        if (ROWOW->IsROMap(savedSpot.GetMapId()) == isEntering)
        {
            LOG_INFO("module.ROWOW", "ROWOW login identity: {} ({}) {} Midgard by login (saved world {}, world {}): S* map {} is {}an RO map; its {} position is kept",
                player->GetName(), player->GetGUID().GetCounter(), direction, uint32(savedWorld), uint32(newWorld), savedSpot.GetMapId(),
                isEntering == true ? "" : "not ", kind);
            return;
        }
        WorldLocation spot(savedSpot);
        std::string foldNote;
        if (MapEntry const* savedSpotEntry = sMapStore.LookupEntry(savedSpot.GetMapId()); isEntering == true && savedSpotEntry != nullptr &&
            savedSpotEntry->Instanceable() == true)
        {
            // The go-back trigger's map on S*'s plane, as the core's own fold
            AreaTriggerTeleport const* goBack = sObjectMgr->GetGoBackTrigger(savedSpot.GetMapId());
            if (goBack != nullptr)
                spot.WorldRelocate(MapWorlds::GetMapOfPlane(goBack->target_mapId, MapWorlds::GetPlaneOfMap(savedSpot.GetMapId())), goBack->target_X,
                    goBack->target_Y, goBack->target_Z, goBack->target_Orientation);
            if (goBack == nullptr || MWWorldStart::IsValidStart(MapWorlds::GetWorldOfMap(spot.GetMapId()), spot) == false)
            {
                LOG_INFO("module.ROWOW", "ROWOW login identity: {} ({}) enters Midgard by login (saved world {}, world 1): S* is on instanced map {} with no valid "
                    "go-back trigger; its return position is kept", player->GetName(), player->GetGUID().GetCounter(), uint32(savedWorld), savedSpot.GetMapId());
                return;
            }
            foldNote = Acore::StringFormat(" (instanced map {}: its go-back trigger)", savedSpot.GetMapId());
        }
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        if (isEntering == false && identity->Exists == false)
        {
            LOG_INFO("module.ROWOW", "ROWOW login identity: {} ({}) leaves Midgard by login (to world {}): identity {} in use is not made; no last position",
                player->GetName(), player->GetGUID().GetCounter(), uint32(newWorld), identity->IdentityID);
            return;
        }
        ROWOWPosition& position = isEntering == true ? identity->ReturnPosition : identity->LastPosition;
        position.IsSet = true;
        position.MapID = spot.GetMapId();
        position.X = spot.GetPositionX();
        position.Y = spot.GetPositionY();
        position.Z = spot.GetPositionZ();
        position.O = spot.GetOrientation();
        LOG_INFO("module.ROWOW", "ROWOW login identity: {} ({}) {} Midgard by login (saved world {}, world {}): identity {}'s {} position is S*{} map {} {:.1f} {:.1f} {:.1f}",
            player->GetName(), player->GetGUID().GetCounter(), direction, uint32(savedWorld), uint32(newWorld), identity->IdentityID, kind, foldNote,
            position.MapID, position.X, position.Y, position.Z);
    }

    void OnPlayerSaveCharacterValues(Player* player, CharacterDatabaseTransaction trans, PlayerSaveValues& values) override
    {
        // The character row keeps the character's own values (the core writes them while the form is on: MW-DEV stage 10 chunk 10.2), and the
        // identity's go to its row in the same transaction
        ROWOWIdentity* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        if (identity == nullptr)
            return;
        ROWOW->SaveIdentity(player, trans, values.IsInventorySaved);
        ROWOW->AppendPendingTripReturnPosition(player, trans); // MW-DEV chunk R3's fix batch (R3-REVIEW S1 b): a deferred Midgard entry's way back
        ROWOW->AppendLentIdentityRows(player, trans); // MW-DEV chunk 31-B23 (B23-PLAN 4.2): the lent part's narrow rows, in the same transaction
        ROWOW->WriteLookSnapshot(player, "the save"); // MW-DEV4 chunk 18.16: the Midgard look, its own statement (not trans), in a Midgard session only
    }

    bool OnPlayerCanLoseDurability(Player* player) override
    {
        // The form doesn't wear the character's items
        return ROWOW->IsInROForm(player) == false;
    }

    bool OnPlayerCanTakeFallDamage(Player* player) override
    {
        // RO has no falling: the form lands unhurt (an arrival on an indoor map drops it from the converted map's box onto the floor)
        return ROWOW->IsInROForm(player) == false;
    }

    bool OnPlayerCanUpdateSkill(Player* player, uint32 /*skillId*/) override
    {
        // The form's fighting and crafting raise none of the character's skills (weapon and defense skills included)
        return ROWOW->IsInROForm(player) == false;
    }

    void OnPlayerGiveXP(Player* player, uint32& amount, Unit* /*victim*/, uint8 /*xpSource*/) override
    {
        // The form earns RO experience, never the character's
        if (ROWOW->IsInROForm(player) == true)
            amount = 0;
    }

    bool OnPlayerCanEarnClassShare(Player* player, uint8 /*slot*/, MWXPAward const& award) override
    {
        // MW-DEV4 chunk 37-E6 (Lane Core PLAN Rev 1 A5/M2, T920 Q3, spec X4; 37E6-PLAN 2.7): in the form the body earns only through PCGainExp, whose
        // report is a module source.  Every stock source the core still reports in the form (RewardQuest's money branch, exploration at the max or
        // the park, mod-everquest's zeroing site) gives no share, for the Secondary and the Bonus alike, so nothing is paid twice.  Out of the form
        // an owned Primary's stock awards share as the core rules
        return ROWOW->IsInROForm(player) == false || IsModuleXPSource(award.source) == true;
    }

    void OnPlayerAfterUpdateMaxHealth(Player* player, float& value) override
    {
        ROWOWIdentity* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        if (identity != nullptr && identity->IsInForm == true)
            value = float(identity->Status.MaxHP);
    }

    void OnPlayerAfterUpdateMaxPower(Player* player, Powers& power, float& value) override
    {
        // The form's SP maximum (its own power index, which the form's power mask makes active: the core asks for it only then).  The mana is
        // the character's own, which has no maximum in the form (18.24c, D622: no achievement keeps it live there)
        ROWOWIdentity* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        if (identity != nullptr && identity->IsInForm == true && power == POWER_RO_SP)
            value = float(identity->Status.MaxSP);
    }

    void OnPlayerResurrect(Player* player, float /*restore_percent*/, bool& /*applySickness*/) override
    {
        // RO keeps the SP through death (WoW's death empties the power shown, the SP in the form; the identity kept it, SyncIdentitySP), so any
        // resurrection in the form stands up with it.  RO's own (PCSetRestartValue, StatusRevive) then set theirs from it
        ROWOWIdentity* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        if (ROWOW->IsEnabled == false || identity == nullptr || identity->IsInForm == false)
            return;
        player->SetPower(POWER_RO_SP, std::min(identity->SP, player->GetMaxPower(POWER_RO_SP)));
    }

    void OnPlayerClassSetChanged(Player* player) override
    {
        // A class switch sent the client the whole spell book again (the core's live profile reload): Order is shown only
        // in the RO world, so it's quietly taken off it again as after the login's (MWDevNotes TODO T28); the travel spell stays (R4)
        if (ROWOW->IsEnabled == false || player->IsInWorld() == false)
            return;
        ROWOW->SendWorldTravelSpellsToClient(player);
    }

    bool OnPlayerCanEquipItem(Player* player, uint8 /*slot*/, uint16& dest, Item* pItem, bool /*swap*/, bool not_loading) override
    {
        // (A load puts back what is there, whatever these say)
        if (not_loading == false || pItem == nullptr)
            return true;
        // MW-DEV chunk W3b (D586, T252 b): an Adventurer's Bag goes on a stock bag place (the only place a bag is equipped) only while a Ragnarok class's
        // inventory is selected, in the form or out of it (a bag exchange, a drag, a right click, a store a module asks).  One already in Shared's bag places
        // (before the cut) stays and may come off into the bags; it may not change places with another of Shared's bag places either (the core asks this
        // for the destination: fix batch N3).  MW-DEV chunk W3b phase B (W2.6, W2a notes 6 and 7): the class inventory's held bag places are the core's
        // carried moves, which ask the class handler's MayCarriedBagPlaceHold (the core asks it for a stock bag place in CanEquipItem too); this stays as
        // the belt.  The core's selection exchange, a class inventory's load and a W2.3 store into bag place n never reach CanEquipItem (Lane Core item
        // 6; P-D2 and P-R1b confirm it)
        if (ROWOW->IsEnabled == true && ROWOW->StartBagItemTemplateID != 0 && pItem->GetEntry() == ROWOW->StartBagItemTemplateID &&
            ROWOW->IsMidgardClassInventorySelected(player) == false)
        {
            ROWOW->SendAdventurersBagRefusal(player);
            return false;
        }
        // MW-DEV4 chunk R8b-2 (R8b-PLAN 3.1): an RO item put in a Ragnarok class's group (a stock slot or a class container) is judged by RO's equip
        // rules, in the form or out of it, before the form's refusal below.  WoW and EQ items never take this branch, and no item does while
        // GetROClassEquipmentGroupMask() is 0.  MW-DEV4 R8b rebase (R8a-1 W3): the core asks after FindEquipSlot, so dest is the resolved address
        // ((INVENTORY_SLOT_BAG_0 << 8) | slot, or ((87 + class slot) << 8) | group), a right-click and an auto-equip's too
        if (ROWOW->IsEnabled == true && ROWOW->IsROClassEquipItem(dest, pItem) == true)
            return ROWOW->CanEquipROItemFromCore(player, dest, pItem);
        // The character's equipment slots aren't the form's (only bags can still go on)
        if (ROWOW->IsInROForm(player) == false)
            return true;
        if (pItem->GetTemplate()->InventoryType == INVTYPE_BAG)
            return true;
        SendNotInROFormMessage(player);
        return false;
    }

    bool OnPlayerCanHoldOffHandWeapon(Player* player, ItemTemplate const* proto) override
    {
        // MW-DEV4 R8b (R8a-4 W5): an RO weapon may go in the off hand without Dual Wield when a Midgard class of the set is of a dual wield line
        // (pc_equippoint_sub's Assassin, as PCEquipPoint tests it), judged by the line's end job, either gender's.  The core asks this during
        // LoadFromDB (_LoadInventory), before any identity exists: the class set, the registry, the job table and the proto only.  The job table
        // has no dual wield ASPD (BaseASPDByWeaponType stops at ROWOW_WEAPON_TYPE_MAX), so the item job name decides.  Which RO weapon may go there
        // is RO's own equip rule's (CanEquipROItemFromCore, PCEquipPoint).  Nothing while GetROClassEquipmentGroupMask() is 0
        if (ROWOW->IsEnabled == false || ROWOWMod::GetROClassEquipmentGroupMask() == 0 || player == nullptr || proto == nullptr ||
            proto->World != MW_WORLD_MIDGARD || player->GetClassSet().loaded == false)
            return false;
        auto isDualWieldJob = [](uint16 jobID)
        {
            ROWOWJob const* job = jobID != 0 ? ROWOW->GetJob(jobID) : nullptr;
            return job != nullptr && job->ItemJobIndex >= 0 && strcmp(ROWOWItemJobNames[job->ItemJobIndex], "Assassin") == 0;
        };
        for (MWActiveClass const& slot : player->GetClassSet().slots)
        {
            if (slot.IsSet() == false || slot.cls.world != MW_WORLD_MIDGARD)
                continue;
            std::vector<MWClassStage> const& stages = sMWClassMgr->GetClassStages(slot.cls);
            if (stages.empty() == true)
            {
                if (isDualWieldJob(slot.cls.id) == true)
                    return true;
                continue;
            }
            MWClassStage const* end = &stages.front();
            for (MWClassStage const& stage : stages)
                if (stage.Step > end->Step)
                    end = &stage;
            if (isDualWieldJob(end->StageId) == true || isDualWieldJob(end->StageIdFemale) == true)
                return true;
        }
        return false;
    }

    bool OnPlayerCanHoldOffHandWithMainHand(Player* /*player*/, ItemTemplate const* mainHandProto) override
    {
        // MW-DEV4 S8 (Lane RO; Lane Core review): RO's one-hand rods and spears are converted as Staff and Polearm at Main Hand (GetROWeaponSubclass:
        // the nearest stock weapon, which the illusion's sprite type and the tooltip follow), and the core's stock rule keeps the off hand empty behind
        // any Staff or Polearm.  RO lets them be held with a shield or guard, so an RO item (World Midgard) that isn't two-handed (InventoryType not
        // INVTYPE_2HWEAPON) may.  The item alone decides: the core asks this from CanEquipItem during LoadFromDB (_LoadInventory), before any identity
        // or form state, and the rod is one-handed whoever holds it.  RO two-handers (INVTYPE_2HWEAPON) still take the off hand off (IsTwoHandUsed).
        // Not gated on GetROClassEquipmentGroupMask(): that mask is RO's equip rules per class group; this is the item's own shape
        return ROWOW->IsEnabled == true && mainHandProto != nullptr && mainHandProto->World == MW_WORLD_MIDGARD &&
            mainHandProto->InventoryType != INVTYPE_2HWEAPON;
    }

    bool OnPlayerCanUnequipItem(Player* player, uint16 pos, bool /*swap*/) override
    {
        // MW-DEV4 chunk R8b-2 (R8b-PLAN 3.1): an RO item in a Ragnarok class's stock slot comes off only when the player may (the NPC run, PCCantAct in
        // the form), unless the module forces it (ROWOWForcedEquipScope).  MW-DEV4 R8b rebase (R8a-3 W4): the core also asks for an item in effect in a
        // class container (pos ((87 + class slot) << 8) | group), and never for its own forced moves.  Every other position and item passes; all of them
        // while the mask is 0
        if (ROWOW->IsEnabled == false || player == nullptr)
            return true;
        return ROWOW->CanUnequipROItemFromCore(player, pos);
    }

    void OnPlayerGetReputationPriceDiscount(Player const* player, Creature const* /*creature*/, float& discount) override
    {
        // Discount lowers an RO shop's prices (pc_modifybuyvalue), on the price list the client is sent and on the sale
        if (ROWOW->IsEnabled == true && ROWOW->IsInROForm(player) == true)
            discount = discount * float(ROWOW->PCModifyBuyValue(player, 10000)) / 10000.0f;
    }



    // MW-DEV 77 (PLAN-77): Midgard's row of the currency list 0x558, the character's zeny (ROWOWMod::AppendMidgardCurrency).  The player's map thread
    void OnPlayerCollectWorldCurrencies(Player* player, std::vector<MWCurrencyEntry>& entries) override
    {
        ROWOW->AppendMidgardCurrency(player, entries);
    }

    bool OnPlayerCanCastItemUseSpell(Player* player, Item* item, SpellCastTargets const& /*targets*/, uint8 cast_count, uint32 /*glyphIndex*/) override
    {
        // Only RO items work in the form, and the carriers of RO companion pets (18.24c, D622: no achievement opens the character's own)
        if (item == nullptr || ROWOW->IsInROForm(player) == false || ROWOW->IsROItemTemplate(item->GetEntry()) == true || ROWOW->IsROCompanionPetCarrier(item->GetTemplate()) == true)
            return true;
        // MW-DEV RO-W7REL: the refusal releases the item and the cast, as the core's W7 refusal.  W7 refuses every non-Midgard item first, so today
        // only a Midgard item that is neither an RO template nor a carrier gets here (none on round 40); a future item usable anywhere
        // (MWWorlds::IsItemUsableAnywhere) is this refusal's other path
        return RefuseROFormItemUse(player, item, cast_count);
    }

    bool OnPlayerBeforeCriteriaProgress(Player* player, AchievementCriteriaEntry const* criteria) override
    {
        // The form's level is the identity's Base level, not the character's: it must not count for the character's "Level 10" to "Level 80"
        // achievements (mod-everquest re-checks the level criteria at every login and class change, and a login in the form at Base level 90 gave a
        // level 1 character all of them).  The character's own level is checked again out of the form.  Postage paid in the form is zeny (research
        // 19 D663), not the gold the character's "gold spent on postage" counts
        if (ROWOW->IsEnabled == false || criteria == nullptr ||
            (criteria->requiredType != ACHIEVEMENT_CRITERIA_TYPE_REACH_LEVEL && criteria->requiredType != ACHIEVEMENT_CRITERIA_TYPE_GOLD_SPENT_FOR_MAIL))
            return true;
        return ROWOW->IsInROForm(player) == false;
    }
};

class ROWOW_IdentityServerScript : public ServerScript
{
public:
    ROWOW_IdentityServerScript() : ServerScript("ROWOW_IdentityServerScript", { SERVERHOOK_CAN_PACKET_RECEIVE }) {}

    bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        // Runs where the stock handler of the packet runs (fix 1, review N7): a PROCESS_INPLACE opcode (CMSG_AUTOEQUIP_ITEM, CMSG_SWAP_ITEM) in the
        // session update that takes it, the map's or World::UpdateSessions' while the maps are idle; the same context as the core's own handler
        if (ROWOW->IsEnabled == false || session == nullptr)
            return true;
        Player* player = session->GetPlayer();
        if (player == nullptr)
            return true;
        // The client's interface has just loaded (a login, a reload) or come out of a loading screen: its raid frame asks for the raid info at each
        // PLAYER_ENTERING_WORLD.  The identities and the job sprites are told then, without being asked for: the same interface runs on servers
        // without mod-rowow, where a command it sent to ask would be said aloud, so it sends none (MergedWorldsIdentity.lua,
        // MergedWorldsInterfaceOptionsPanels.lua)
        // Told also in the middle of a teleport within the map (the arrival floor check's, at a login in Midgard, is under way when the request
        // comes): held back then, the client was never told, and its Ragnarok options page stayed unlisted until the next reload (Nathan 2026-11-10)
        if (packet.GetOpcode() == CMSG_REQUEST_RAID_INFO && player->IsInWorld() == true)
        {
            ROWOW->SendWorldIdentityToClient(player, true);
            ROWOW->SendSpriteJobsToClient(player);
        }
        // The Ragnarok bank tab's Adventurer's Bags, for every character
        if (IsStorageBagMoveRefused(player, packet) == true)
            return false;
        // RO mail's money lands in the right purse, for every character (MW-DEV chunk W4: items of any world come out in any world, but a COD mail's in the form;
        // MW-DEV chunk G4, Nathan's descope 2026-12-15, D3: but RO items and zeny only in Midgard)
        if (HandleMailTake(player, session, packet) == true)
            return false;
        // An identity's look isn't a buff to cancel (it has no icon to click; this is for a macro or a made-up packet)
        if (packet.GetOpcode() == CMSG_CANCEL_AURA)
        {
            WorldPacket packetCopy(packet);
            uint32 spellID = 0;
            packetCopy >> spellID;
            if (ROWOW->IsWorldIdentityLookAura(player, spellID) == true)
                return false;
        }
        // MW-DEV chunk W3b: the item moves of any character (RB4, and RB3 re-expressed: IsCarriedItemMoveRefused)
        if (IsCarriedItemMoveRefused(player, packet) == true)
            return false;
        if (ROWOW->IsInROForm(player) == false)
        {
            // MW-DEV stage 10 chunk 10.2 (research 15 R9): the client answers an action bar list with an empty button for each one it clears, and an
            // answer that comes in just after a form ended belongs to that form's bar, not the character's: it would delete the character's button
            if (packet.GetOpcode() == CMSG_SET_ACTION_BUTTON && player->GetGameFormEndedMSAgo() < ROWOW_FORM_END_ACTION_GUARD_IN_MS)
            {
                WorldPacket packetCopy(packet);
                uint8 button = 0;
                uint32 packedAction = 0;
                packetCopy >> button >> packedAction;
                if (packedAction == 0)
                    return false;
            }
            // auction_register's itemdb_canauction, for a character listing an RO item out of the form (in the form every auction is refused)
            char const* auctionRefusal = packet.GetOpcode() == CMSG_AUCTION_SELL_ITEM ? GetAuctionSaleRefusal(player, packet) : nullptr;
            if (auctionRefusal != nullptr)
            {
                // The answer the handler gives an item that can't be traded, or the client's auction window waits for one and lists nothing more
                ChatHandler(session).SendSysMessage(auctionRefusal);
                session->SendAuctionCommandResult(0, AUCTION_SELL_ITEM, ERR_AUCTION_DATABASE_ERROR);
                return false;
            }
            return true;
        }

        switch (packet.GetOpcode())
        {
            case CMSG_SET_ACTION_BUTTON:
            {
                // The form's action bars are its own, and the character's stay as they were
                WorldPacket packetCopy(packet);
                uint8 button = 0;
                uint32 packedAction = 0;
                packetCopy >> button >> packedAction;
                ROWOW->SetIdentityActionButton(player, button, packedAction);
                return false;
            }
            case CMSG_REPOP_REQUEST:
            {
                // An RO death has no spirit or corpse: releasing is RO's "return to save point"
                if (player->IsAlive() == true || player->HasPlayerFlag(PLAYER_FLAGS_GHOST) == true)
                    return false;
                ROWOW->RespawnAtSavePoint(player);
                return false;
            }
            case CMSG_DESTROYITEM:
            {
                // Worn RO equipment comes off before it can be thrown away
                WorldPacket packetCopy(packet);
                uint8 bag = 0;
                uint8 slot = 0;
                packetCopy >> bag >> slot;
                Item* item = player->GetItemByPos(bag, slot);
                if (item == nullptr || ROWOW->GetIdentityEquipPosition(*ROWOW->GetIdentity(player), item->GetGUID().GetCounter()) == 0)
                    return true;
                ChatHandler(session).SendSysMessage("Take it off before destroying it.");
                // MW-DEV chunk T430 (W4 Q2): the silent code, as EQUIP_ERR_NONE (59) shows "cannot be disenchanted" on this client
                player->SendEquipError(InventoryResult(ROWOW_EQUIP_ERR_SILENT), item, nullptr);
                return false;
            }
            case CMSG_SELL_ITEM:
            {
                // RO shops only buy RO items (and RO companion carriers)
                WorldPacket packetCopy(packet);
                ObjectGuid vendorGUID;
                ObjectGuid itemGUID;
                packetCopy >> vendorGUID >> itemGUID;
                Item* item = player->GetItemByGuid(itemGUID);
                if (item == nullptr || ROWOW->IsSoldForZeny(item->GetEntry()) == true)
                    return true;
                player->SendSellError(SELL_ERR_CANT_SELL_ITEM, nullptr, itemGUID, 0);
                return false;
            }
            case CMSG_INITIATE_TRADE:
            case CMSG_BANKER_ACTIVATE:
            case CMSG_GROUP_ACCEPT:
            case CMSG_GROUP_INVITE:
            case CMSG_TEXT_EMOTE:
            case CMSG_EMOTE:
            {
                // basic_skill_check: Basic Skill gates trading (1), emotions (2), the Kafra's storage (6), joining a party (5) and making one
                // (7: inviting when in no group)
                int32 basicSkill = ROWOW->PCCheckSkill(player, ROWOW_SKILL_NV_BASIC);
                int32 required = 0;
                char const* action = "";
                switch (packet.GetOpcode())
                {
                    case CMSG_INITIATE_TRADE: required = 1; action = "trade"; break;
                    case CMSG_TEXT_EMOTE:
                    case CMSG_EMOTE: required = 2; action = "use emotions"; break;
                    case CMSG_BANKER_ACTIVATE: required = 6; action = "use the storage"; break;
                    case CMSG_GROUP_ACCEPT: required = 5; action = "join a party"; break;
                    case CMSG_GROUP_INVITE: required = player->GetGroup() == nullptr ? 7 : 0; action = "make a party"; break;
                }
                if (ROWOW->BattleConfig.BasicSkillCheck == 0 || basicSkill >= required)
                    return true;
                ChatHandler(session).SendNotification("You need Basic Skill level {} to {}.", required, action);
                return false;
            }
            case CMSG_STANDSTATECHANGE:
            {
                // Sitting needs Basic Skill 3, and no performing or Gravitation Field (clif_parse_ActionRequest_sub: no sitting during these
                // states either)
                WorldPacket packetCopy(packet);
                uint32 standState = 0;
                packetCopy >> standState;
                ROWOWStatusChangeEntry const* gravitation = ROWOW->GetSCE(player, ROWOW_SC_GRAVITATION);
                // A refused sit sends the stand state back: the client has already sat the character down (its model and RO sprite) and
                // otherwise shows it seated while the server has it standing
                auto refuseSit = [player]()
                {
                    player->SetStandState(player->getStandState());
                    return false;
                };
                if (standState == UNIT_STAND_STATE_SIT && (ROWOW->GetSCE(player, ROWOW_SC_DANCING) != nullptr || (gravitation != nullptr && gravitation->Val3 == ROWOW_BCT_SELF)))
                    return refuseSit();
                if (standState != UNIT_STAND_STATE_SIT || ROWOW->BattleConfig.BasicSkillCheck == 0 || ROWOW->PCCheckSkill(player, ROWOW_SKILL_NV_BASIC) >= 3)
                    return true;
                ChatHandler(session).SendNotification("You need Basic Skill level 3 to sit.");
                return refuseSit();
            }
            case CMSG_OPEN_ITEM:
            {
                // A WoW item that opens can hold gold, and its loot window would pay that into the zeny purse.  No RO item opens this way, they run
                // scripts.  The client holds the item locked until it hears about it.  MW-DEV chunk W4 (T253, I-6): the silent code, as EQUIP_ERR_NONE (59)
                // shows "cannot be disenchanted" on this client; SendNotInROFormMessage is the line
                WorldPacket packetCopy(packet);
                uint8 bag = 0;
                uint8 slot = 0;
                packetCopy >> bag >> slot;
                SendNotInROFormMessage(player);
                if (Item* item = player->GetItemByPos(bag, slot))
                {
                    player->SendEquipError(InventoryResult(ROWOW_EQUIP_ERR_SILENT), item, nullptr);
                    player->SendLootRelease(item->GetGUID());
                }
                return false;
            }
            case CMSG_GOSSIP_SELECT_OPTION:
            {
                // A gossip option with a price would take it from the zeny purse.  No NPC in the RO world offers one today
                WorldPacket packetCopy(packet);
                ObjectGuid npcGUID;
                uint32 menuID = 0;
                uint32 listID = 0;
                packetCopy >> npcGUID >> menuID >> listID;
                GossipMenuItem const* gossipItem = player->PlayerTalkClass->GetGossipMenu().GetItem(listID);
                if (gossipItem == nullptr || gossipItem->BoxMoney == 0)
                    return true;
                SendNotInROFormMessage(player);
                player->PlayerTalkClass->SendCloseGossip();
                return false;
            }
            // Money that would cross between zeny and the character's money, or pay for the character's things with zeny (plan section 8 item 13).
            // MW-DEV chunk W4 (RM9 removed): a mail's text made into a letter is let through, a WoW item stored where any item goes (the stock handler
            // marks the mail copied before it stores the letter)
            case CMSG_AUCTION_SELL_ITEM:
            case CMSG_AUCTION_PLACE_BID:
            case CMSG_AUCTION_REMOVE_ITEM:
            case CMSG_ITEM_REFUND:
            case CMSG_LOOT_MONEY:
            case CMSG_QUESTGIVER_CHOOSE_REWARD:
            case MSG_SAVE_GUILD_EMBLEM:
            case CMSG_GUILD_BANK_DEPOSIT_MONEY:
            case CMSG_GUILD_BANK_WITHDRAW_MONEY:
            case CMSG_GUILD_BANK_BUY_TAB:
            case CMSG_REPAIR_ITEM:
            case CMSG_TRAINER_BUY_SPELL:
            case CMSG_ACTIVATETAXI:
            case CMSG_ACTIVATETAXIEXPRESS:
            case CMSG_BUY_STABLE_SLOT:
            case MSG_TALENT_WIPE_CONFIRM:
            case CMSG_PETITION_BUY:
            case CMSG_ALTER_APPEARANCE:
            {
                SendNotInROFormMessage(player);
                return false;
            }
            default:
                return true;
        }
    }
};

// RO experience: an RO monster remembers who hurt it how much, and shares its exp out to them when it dies.  A death in the form costs
// exp.  These run in the map's thread, which the monster and the players near it share
class ROWOW_IdentityUnitScript : public UnitScript
{
public:
    ROWOW_IdentityUnitScript() : UnitScript("ROWOW_IdentityUnitScript", true, { UNITHOOK_ON_DAMAGE, UNITHOOK_ON_UNIT_DEATH }) {}

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        if (ROWOW->IsEnabled == false || victim == nullptr)
            return;

        // status_damage: being hit ends the statuses that end when hit and stops an RO skill's cast that damage can stop
        // (unit_skillcastcancel), unless it's passive damage (a status's own, status_zap)
        ROWOWStatusChange const* sc = ROWOW->GetStatusChange(static_cast<Unit const*>(victim));
        if (ROWOW->IsROCombatant(victim) == true && (sc == nullptr || sc->IsPassiveDamage == false))
        {
            ROWOW->StatusDamaged(attacker, victim, damage);
            if (damage > 0)
                ROWOW->UnitSkillCastCancel(victim, 2);
            // MW-DEV chunk 18.32 (1832-PLAN R1, Q1): an RO hit is an RO fight for both sides' players (the identity override's combat: lock F, and
            // mode 1's flip), which Warcraft's combat never sees.  Not passive damage (status_zap): a poison's tick, and an HP cost the character
            // pays itself, are no fight.  Memory only, this map's thread.  Fix batch (1832-REVIEW S1): nor is damage with no attacker or from the
            // victim itself (Player::EnvironmentalDamage's falls, drowning and lava, a self-hit of battle_fix_damage)
            if (attacker != nullptr && attacker != victim)
            {
                ROWOW->NoteWorldIdentityROFight(attacker);
                ROWOW->NoteWorldIdentityROFight(victim);
            }
        }
        if (victim->IsCreature() == true)
            ROWOW->MobLogDamage(victim->ToCreature(), attacker, damage);

        // status_damage's mob_log_damage(src, target, 0, dhp): what a monster deals counts for its MVP
        if (attacker != nullptr && attacker != victim && attacker->IsCreature() == true && (victim->IsPlayer() == true || ROWOW->IsROFollower(victim) == true))
            ROWOW->MobLogDamage(attacker->ToCreature(), victim, 0, damage);

        // A monster's death is coming: its dead skills, and the revives that take the death away
        if (victim->IsCreature() == true && damage >= victim->GetHealth() && ROWOW->GetROMobID(victim->ToCreature()) != 0)
            ROWOW->MobBeforeDeath(victim->ToCreature(), attacker, damage);
    }

    void OnUnitDeath(Unit* unit, Unit* killer) override
    {
        if (ROWOW->IsEnabled == false || unit == nullptr)
            return;

        // Kaizel and a Super Novice's angel: up again at once (status_damage, pc_dead), so it didn't die in RO's eyes
        if (ROWOW->StatusDamageRevive(unit) == true)
            return;

        // status_damage's death: the statuses end, but those that stay through death (NoRemoveOnDead), and the ground units it stands in
        // act as if it left them (skill_unit_move with flag 4)
        ROWOW->StatusChangeClear(unit, 0);
        if (ROWOW->IsROCombatant(unit) == true)
        {
            std::vector<uint16> skillUnitCell;
            int32 x = 0, y = 0;
            ROWOW->GetUnitCell(unit, x, y);
            ROWOW->SkillUnitMove(unit, ROWOWMod::GetTick(), 4, x, y, skillUnitCell);
            ROWOW->SkillClearTimerSkill(unit);
        }
        if (Player* player = unit->ToPlayer())
        {
            ROWOW->VendingCloseVending(player);
            ROWOW->BuyingStoreClose(player);
            if (ROWOW->IsInROForm(player) == true)
            {
                // pc_dead: its devotions end, its Spirit Spheres go and it counts the death (PC_DIE_COUNTER)
                ROWOW->PCDelDevotions(player);
                ROWOW->PCDelSpiritBall(player, ROWOW->PCGetSpiritBall(player), 0);
                ROWOW->PCSetDieCounter(player, ROWOW->GetIdentityVariable(*ROWOW->GetIdentity(player), ROWOW_PCDIECOUNTER_VAR) + 1);
                ROWOW->PetOwnerDead(player);
                ROWOW->FollowerMasterDead(player);
            }
        }
        if (unit->IsCreature() == true)
        {
            ROWOW->MobDead(unit->ToCreature(), killer);
        }
        else if (unit->IsPlayer() == true)
            ROWOW->PCDeadPenalty(unit->ToPlayer());
    }
};

class ROWOW_IdentityAllSpellScript : public AllSpellScript
{
public:
    ROWOW_IdentityAllSpellScript() : AllSpellScript("ROWOW_IdentityAllSpellScript", { ALLSPELLHOOK_ON_SPELL_CHECK_CAST, ALLSPELLHOOK_CAN_PREPARE }) {}

    bool CanPrepare(Spell* spell, SpellCastTargets const* targets, AuraEffect const* /*triggeredByAura*/) override
    {
        // A look cast by hand that is the very look the character's identity has on (its own guise over its EverQuest identity): the cast would only
        // refresh the identity's hidden aura, and show no buff and count for nothing.  The identity's goes as the cast starts (a form is cast at once,
        // by the spell that gives it), so the cast puts on its own, which shows and acts as it does on any character; the identity's look comes
        // back when that ends (RefreshWorldIdentityLook)
        SpellInfo const* spellInfo = spell != nullptr ? spell->GetSpellInfo() : nullptr;
        if (ROWOW->IsEnabled == false || spellInfo == nullptr || spellInfo->HasAura(SPELL_AURA_TRANSFORM) == false)
            return true;
        Unit* target = targets != nullptr ? targets->GetUnitTarget() : nullptr;
        if (target == nullptr && spell->GetCaster() != nullptr)
            target = spell->GetCaster()->ToUnit(); // A spell that takes no target (cast on the character itself) has none
        if (target != nullptr && target->IsPlayer() == true && ROWOW->IsWorldIdentityLookAura(target->ToPlayer(), spellInfo->Id) == true
            && (ROWOW->IsInROForm(target->ToPlayer()) == false || ROWOW->IllusionsBySpellID.find(spellInfo->Id) == ROWOW->IllusionsBySpellID.end()))
            target->RemoveAurasDueToSpell(spellInfo->Id); // (In the RO form every RO illusion is the form's own)
        return true;
    }

    void OnSpellCheckCast(Spell* spell, bool /*strict*/, SpellCastResult& res) override
    {
        // The character's spells are hidden from the form, and refused if cast anyway (a macro, an old action button).  Item and
        // triggered casts go through their own checks
        if (res != SPELL_CAST_OK || spell == nullptr || spell->IsTriggered() == true)
            return;
        WorldObject* caster = spell->GetCaster();
        if (caster == nullptr || caster->IsPlayer() == false || ROWOW->IsInROForm(caster->ToPlayer()) == false)
            return;
        if (spell->m_CastItem != nullptr)
            return; // (OnPlayerCanCastItemUseSpell)
        if (ROWOW->IsSpellKeptInROForm(spell->GetSpellInfo()) == true || ROWOW->IsIdentitySkillSpell(caster->ToPlayer(), spell->GetSpellInfo()->Id) == true)
            return;
        // A skill item (Abracadabra's pick) is cast at its own level without being learned (SkillCastAbraSkill)
        uint16 skillID = 0;
        uint16 skillLevel = 0;
        ROWOWSkillUnitData const* ud = ROWOW->GetSkillUnitData(caster->ToPlayer());
        if (ROWOW->GetSkillOfSpell(spell->GetSpellInfo()->Id, skillID, skillLevel) == true && ud->SkillItemID == skillID && ud->SkillItemLevel == skillLevel)
            return;
        res = SPELL_FAILED_NOT_KNOWN;
    }
};

// The world travel spell, "Midgard Travel": 10 seconds to the RO world (where the identity last left it, or the training ground for a new one).  It is no
// way out (T1317): the other worlds' travel spells are.  The form follows the arrival (ROWOW_IdentityPlayerScript::OnPlayerMapChanged)
class ROWOW_WorldTravelSpellScript : public SpellScript
{
    PrepareSpellScript(ROWOW_WorldTravelSpellScript);

    SpellCastResult CheckTravel()
    {
        Player* player = GetCaster() != nullptr ? GetCaster()->ToPlayer() : nullptr;
        // MW-DEV chunk RO-GCD-refusal (T515, T519): World Travel starts the client's global cooldown, and the client skips
        // RemoveStartCooldown for SPELL_FAILED_DONT_REPORT (Spell_C.cpp:6890 before :6932), leaving ~1.5 s of client-only GCD.  CUSTOM_ERROR with
        // SPELL_CUSTOM_ERROR_NONE (0) resets it and shows no text: this relies on SPELL_FAILED_CUSTOM_ERROR_0 never being added to GlobalStrings.lua
        if (player == nullptr || ROWOW->IsEnabled == false)
            return SPELL_FAILED_CUSTOM_ERROR;
        Map* map = player->GetMap();
        if (map->IsDungeon() == true || map->IsBattlegroundOrArena() == true)
            return SPELL_FAILED_NOT_HERE;
        // T1317: nothing to do in Midgard itself, as the core's own world teleports (MWWorldTeleport::CheckTravel)
        if (ROWOW->IsROMap(player->GetMapId()) == true)
        {
            // A dry check (the Ability Link's) asks for the answer alone
            if (GetSpell()->IsMWDryCheck() == false)
                ChatHandler(player->GetSession()).SendSysMessage("You are already in Midgard.");
            return SPELL_FAILED_CUSTOM_ERROR; // (RO-GCD-refusal)
        }
        // A client without Ragnarok Online's content has no way in (ROWOW_Content.cpp)
        if (ROWOW->HasRagnarokContent(player) == false)
        {
            ROWOW->SendRagnarokContentMissingMessage(player);
            return SPELL_FAILED_CUSTOM_ERROR; // (RO-GCD-refusal: the chat line is the only message; no client GCD left)
        }
        // (R4, research 15e W.4, D643: cast from the book, a button or a macro in every world, as from the Ragnarok page's Enter; combat is the spell's
        // attribute, refused by the core before this)
        // Not on a boat or zeppelin: the way back is where the cast left from (OnPlayerBeforeTeleport), and a transport's spot is open sea or air
        if (player->GetTransport() != nullptr)
        {
            ChatHandler(player->GetSession()).SendSysMessage("You can't travel to Ragnarok Online from a boat or zeppelin. Wait until you are ashore.");
            return SPELL_FAILED_CUSTOM_ERROR; // (RO-GCD-refusal: the chat line is the only message; no client GCD left)
        }
        // MW-DEV 18.26: nor into a world the session leaves out or the character isn't set up in, as the core's own world teleports
        if (MWWorldTravelState const travelState = MWWorldTeleport::GetTravelState(player, MW_WORLD_MIDGARD); travelState != MW_WORLD_TRAVEL_USABLE)
        {
            if (GetSpell()->IsMWDryCheck() == false)
                ChatHandler(player->GetSession()).SendSysMessage(MWWorldTeleport::GetTravelStateLine(travelState, MW_WORLD_MIDGARD));
            return SPELL_FAILED_CUSTOM_ERROR; // (RO-GCD-refusal)
        }
        ROWOWPosition destination;
        bool isExact = false;
        if (ROWOW->GetWorldTravelDestination(player, destination, isExact) == false)
            return SPELL_FAILED_NOT_HERE;
        return SPELL_CAST_OK;
    }

    void HandleTravel(SpellEffIndex /*effIndex*/)
    {
        Player* player = GetCaster() != nullptr ? GetCaster()->ToPlayer() : nullptr;
        if (player == nullptr)
            return;
        ROWOW->GetIdentity(player)->WorldTravelRequestTick = 0;
        if (ROWOW->IsROMap(player->GetMapId()) == true)
            return;
        ROWOWPosition destination;
        bool isExact = false;
        if (ROWOW->GetWorldTravelDestination(player, destination, isExact) == false)
            return;
        // A stored true id (the last position) is its own plane; the save point and the start point keep the traveller's (A1b)
        player->TeleportTo(destination.MapID, destination.X, destination.Y, destination.Z, destination.O, isExact == true ? TELE_TO_EXACT_MAP : 0);
    }

    void Register() override
    {
        OnCheckCast += SpellCheckCastFn(ROWOW_WorldTravelSpellScript::CheckTravel);
        OnEffectHit += SpellEffectFn(ROWOW_WorldTravelSpellScript::HandleTravel, EFFECT_0, SPELL_EFFECT_SCRIPT_EFFECT);
    }
};

// GM commands for testing the RO identity, on the selected player (or yourself)
class ROWOW_CommandScript : public CommandScript
{
public:
    ROWOW_CommandScript() : CommandScript("ROWOW_CommandScript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable identityCommandTable =
        {
            { "reset", HandleROIdentityResetCommand, SEC_GAMEMASTER, Console::No },
        };

        // MW-DEV chunk 31-B23 (B23-PLAN 11): the lent part of the selected player (or your own)
        static ChatCommandTable lentCommandTable =
        {
            { "info", HandleROLentInfoCommand, SEC_GAMEMASTER, Console::No },
            { "exp",  HandleROLentExpCommand,  SEC_GAMEMASTER, Console::No },
        };

        // MW-DEV chunk R1 (research 15e 4.4): the placement of the selected player's (or your own) Ragnarok identities; online only
        static ChatCommandTable placementCommandTable =
        {
            { "list",   HandleROPlacementListCommand,   SEC_GAMEMASTER, Console::No },
            { "run",    HandleROPlacementRunCommand,    SEC_GAMEMASTER, Console::No },
            { "link",   HandleROPlacementLinkCommand,   SEC_GAMEMASTER, Console::No },
            { "unlink", HandleROPlacementUnlinkCommand, SEC_GAMEMASTER, Console::No },
            { "swap",   HandleROPlacementSwapCommand,   SEC_GAMEMASTER, Console::No },
        };

        // MW-DEV chunk W3a (research 19 section 3.4): read only, by name or guid, so the console reaches them (`mw gm`)
        static ChatCommandTable carriedCommandTable =
        {
            { "list",  HandleROCarriedListCommand,  SEC_GAMEMASTER, Console::Yes },
            { "check", HandleROCarriedCheckCommand, SEC_GAMEMASTER, Console::Yes },
        };

        static ChatCommandTable npcCommandTable =
        {
            { "talk",   HandleRONpcTalkCommand,   SEC_GAMEMASTER, Console::No },
            { "next",   HandleRONpcNextCommand,   SEC_PLAYER,     Console::No },
            { "select", HandleRONpcSelectCommand, SEC_PLAYER,     Console::No },
            { "input",  HandleRONpcInputCommand,  SEC_PLAYER,     Console::No },
            { "close",  HandleRONpcCloseCommand,  SEC_PLAYER,     Console::No },
            { "cancel", HandleRONpcCancelCommand, SEC_PLAYER,     Console::No },
            { "event",  HandleRONpcEventCommand,  SEC_GAMEMASTER, Console::No },
            { "var",    HandleRONpcVarCommand,    SEC_GAMEMASTER, Console::No },
            { "state",  HandleRONpcStateCommand,  SEC_GAMEMASTER, Console::No },
            { "killmob", HandleRONpcKillMobCommand, SEC_GAMEMASTER, Console::No },
        };

        static ChatCommandTable questCommandTable =
        {
            { "list",     HandleROQuestListCommand,     SEC_PLAYER,     Console::No },
            { "active",   HandleROQuestActiveCommand,   SEC_PLAYER,     Console::No },
            { "set",      HandleROQuestSetCommand,      SEC_GAMEMASTER, Console::No },
            { "complete", HandleROQuestCompleteCommand, SEC_GAMEMASTER, Console::No },
            { "erase",    HandleROQuestEraseCommand,    SEC_GAMEMASTER, Console::No },
            { "check",    HandleROQuestCheckCommand,    SEC_GAMEMASTER, Console::No },
        };

        static ChatCommandTable roomCommandTable =
        {
            { "join",   HandleRORoomJoinCommand,   SEC_PLAYER, Console::No },
            { "leave",  HandleRORoomLeaveCommand,  SEC_PLAYER, Console::No },
            { "create", HandleRORoomCreateCommand, SEC_PLAYER, Console::No },
            { "set",    HandleRORoomSetCommand,    SEC_PLAYER, Console::No },
            { "owner",  HandleRORoomOwnerCommand,  SEC_PLAYER, Console::No },
            { "kick",   HandleRORoomKickCommand,   SEC_PLAYER, Console::No },
            { "say",    HandleRORoomSayCommand,    SEC_PLAYER, Console::No },
        };

        static ChatCommandTable roCommandTable =
        {
            { "sync",     HandleROSyncCommand,   SEC_PLAYER,     Console::No },
            { "status",   HandleROStatusCommand, SEC_PLAYER,     Console::No }, // MW-DEV chunk R7a: SEC_PLAYER (a player account must reach it)
            { "hair",     HandleROHairCommand,   SEC_PLAYER,     Console::No },
            { "approachpath", HandleROApproachPathCommand, SEC_PLAYER, Console::No },
            { "create",   HandleROCreateCommand, SEC_PLAYER,     Console::No },
            { "spritejob", HandleROSpriteJobCommand, SEC_PLAYER, Console::No },
            { "pecomount", HandleROPecoMountCommand, SEC_PLAYER, Console::No },
            { "autoloot", HandleROAutolootCommand, SEC_PLAYER, Console::No },
            { "hpregen",  HandleROHPRegenCommand, SEC_PLAYER,    Console::No },
            { "spregen",  HandleROSPRegenCommand, SEC_PLAYER,    Console::No },
            // MW-DEV4 66g-2 (66g2-PLAN 7, Q4; G7 server half): "hidelook" retired; world 1's hidden slots are the wardrobe's Midgard hide (66h/66i)
            { "looksnapshot", HandleROLookSnapshotCommand, SEC_GAMEMASTER, Console::Yes }, // MW-DEV4 chunk 18.16: the Midgard look snapshot, decoded (F1 follow-up: the CLI too, with a name)
            { "enter",    HandleROEnterCommand,  SEC_PLAYER,     Console::No },
            { "content",  HandleROContentCommand, SEC_GAMEMASTER, Console::Yes },
            { "pendingmail", HandleROPendingMailCommand, SEC_ADMINISTRATOR, Console::Yes }, // MW-DEV4 O-295 (2): offline only, writes mail
            { "wornmigrate", HandleROWornMigrateCommand, SEC_ADMINISTRATOR, Console::Yes }, // MW-DEV4 chunk R8b-5: dry run, or mark online characters
            { "statup",   HandleROStatUpCommand, SEC_PLAYER,     Console::No },
            { "pet",      HandleROPetCommand,    SEC_PLAYER,     Console::No },
            { "hom",      HandleROHomCommand,    SEC_PLAYER,     Console::No },
            { "homname",  HandleROHomNameCommand, SEC_PLAYER,    Console::No },
            { "homorder", HandleROHomOrderCommand, SEC_PLAYER,   Console::No },
            { "homskill", HandleROHomSkillCommand, SEC_PLAYER,   Console::No },
            { "homskillup", HandleROHomSkillUpCommand, SEC_PLAYER, Console::No },
            { "homautofeed", HandleROHomAutoFeedCommand, SEC_PLAYER, Console::No },
            { "homset",   HandleROHomSetCommand, SEC_GAMEMASTER, Console::No },
            { "homstatus", HandleROHomStatusCommand, SEC_GAMEMASTER, Console::No },
            { "hombattle", HandleROHomBattleCommand, SEC_GAMEMASTER, Console::No },
            { "homforce", HandleROHomForceCommand, SEC_GAMEMASTER, Console::No },
            { "homforceskill", HandleROHomForceSkillCommand, SEC_GAMEMASTER, Console::No },
            { "merbattle", HandleROMerBattleCommand, SEC_GAMEMASTER, Console::No },
            { "merorder", HandleROMerOrderCommand, SEC_PLAYER,   Console::No },
            { "merskill", HandleROMerSkillCommand, SEC_PLAYER,   Console::No },
            { "merdismiss", HandleROMerDismissCommand, SEC_PLAYER, Console::No },
            { "merset",   HandleROMerSetCommand, SEC_GAMEMASTER, Console::No },
            { "merstatus", HandleROMerStatusCommand, SEC_GAMEMASTER, Console::No },
            { "petname",  HandleROPetNameCommand, SEC_PLAYER,    Console::No },
            { "adopt",    HandleROAdoptCommand,  SEC_PLAYER,     Console::No },
            { "family",   HandleROFamilyCommand, SEC_GAMEMASTER, Console::No },
            { "pethatch", HandleROPetHatchCommand, SEC_PLAYER,   Console::No },
            { "petset",   HandleROPetSetCommand, SEC_GAMEMASTER, Console::No },
            { "floortake", HandleROFloorTakeCommand, SEC_GAMEMASTER, Console::No },
            { "expinfo",  HandleROExpInfoCommand, SEC_GAMEMASTER, Console::No },
            { "petmake",  HandleROPetMakeCommand, SEC_GAMEMASTER, Console::No },
            { "petloot",  HandleROPetLootCommand, SEC_GAMEMASTER, Console::No },
            { "pettamerate", HandleROPetTameRateCommand, SEC_GAMEMASTER, Console::No },
            { "identify", HandleROIdentifyCommand, SEC_PLAYER,   Console::No },
            { "cardlist", HandleROCardListCommand, SEC_PLAYER,   Console::No },
            { "compound", HandleROCompoundCommand, SEC_PLAYER,   Console::No },
            { "cardslots", HandleROCardSlotsCommand, SEC_PLAYER, Console::No },
            { "cardinsert", HandleROCardInsertCommand, SEC_PLAYER, Console::No },
            { "cardremove", HandleROCardRemoveCommand, SEC_PLAYER, Console::No },
            { "skillup",  HandleROSkillUpCommand, SEC_PLAYER,    Console::No },
            { "skillplan", HandleROSkillPlanCommand, SEC_PLAYER, Console::No },
            { "lentplan", HandleROLentPlanCommand, SEC_PLAYER, Console::No }, // MW-DEV chunk 31-B23
            { "skills",   HandleROSkillsCommand, SEC_PLAYER,     Console::No },
            { "cart",     HandleROCartCommand,   SEC_PLAYER,     Console::No },
            { "cartadd",  HandleROCartAddCommand, SEC_PLAYER,    Console::No },
            { "cartget",  HandleROCartGetCommand, SEC_PLAYER,    Console::No },
            { "changecart", HandleROChangeCartCommand, SEC_PLAYER, Console::No },
            { "cartoff",  HandleROCartOffCommand, SEC_PLAYER,    Console::No },
            { "vend",     HandleROVendCommand,   SEC_PLAYER,     Console::No },
            { "vendclose", HandleROVendCloseCommand, SEC_PLAYER, Console::No },
            { "vendlist", HandleROVendListCommand, SEC_PLAYER,   Console::No },
            { "vendbuy",  HandleROVendBuyCommand, SEC_PLAYER,    Console::No },
            { "buyopen",  HandleROBuyOpenCommand, SEC_PLAYER,    Console::No },
            { "buyclose", HandleROBuyCloseCommand, SEC_PLAYER,   Console::No },
            { "buylist",  HandleROBuyListCommand, SEC_PLAYER,    Console::No },
            { "buysell",  HandleROBuySellCommand, SEC_PLAYER,    Console::No },
            { "ranking",  HandleRORankingCommand, SEC_PLAYER,    Console::No },
            { "doridori", HandleRODoriDoriCommand, SEC_PLAYER,   Console::No },
            { "addfame",  HandleROAddFameCommand, SEC_GAMEMASTER, Console::No },
            { "skillpoints", HandleROSkillPointsCommand, SEC_GAMEMASTER, Console::No },
            { "script",   HandleROScriptCommand, SEC_GAMEMASTER, Console::No },
            { "memo",     HandleROMemoCommand,   SEC_PLAYER,     Console::No },
            { "warp",     HandleROWarpCommand,   SEC_PLAYER,     Console::No },
            { "makearrow", HandleROMakeArrowCommand, SEC_PLAYER, Console::No },
            { "autospell", HandleROAutospellCommand, SEC_PLAYER, Console::No },
            { "feel",     HandleROFeelCommand,   SEC_PLAYER, Console::No },
            { "produce",  HandleROProduceCommand, SEC_PLAYER,    Console::No },
            { "repair",   HandleRORepairCommand, SEC_PLAYER,     Console::No },
            { "gstorage", HandleROGuildStorageCommand, SEC_PLAYER, Console::No },
            { "weaponrefine", HandleROWeaponRefineCommand, SEC_PLAYER, Console::No },
            { "message",  HandleROMessageCommand, SEC_PLAYER,    Console::No },
            { "mobcast",  HandleROMobCastCommand, SEC_GAMEMASTER, Console::No },
            { "mob",      HandleROMobCommand,    SEC_GAMEMASTER, Console::No },
            { "mobs",     HandleROMobsCommand,   SEC_GAMEMASTER, Console::No },
            { "mobdump",  HandleROMobDumpCommand, SEC_GAMEMASTER, Console::Yes },
            { "mobskilldump", HandleROMobSkillDumpCommand, SEC_GAMEMASTER, Console::Yes },
            { "mobtrace", HandleROMobTraceCommand, SEC_GAMEMASTER, Console::Yes },
            { "mobwound", HandleROMobWoundCommand, SEC_GAMEMASTER, Console::No },
            { "mobhit", HandleROMobHitCommand, SEC_GAMEMASTER, Console::No },
            { "mobskillimpl", HandleROMobSkillImplCommand, SEC_GAMEMASTER, Console::Yes },
            { "mobskilldirect", HandleROMobSkillDirectCommand, SEC_GAMEMASTER, Console::No },
            { "mobskillrun", HandleROMobSkillRunCommand, SEC_GAMEMASTER, Console::No },
            { "mobbattle", HandleROMobBattleCommand, SEC_GAMEMASTER, Console::No },
            { "flooritem", HandleROFloorItemCommand, SEC_GAMEMASTER, Console::No },
            { "flooritems", HandleROFloorItemsCommand, SEC_GAMEMASTER, Console::No },
            { "floorfill", HandleROFloorFillCommand, SEC_GAMEMASTER, Console::No },
            { "floorclear", HandleROFloorClearCommand, SEC_GAMEMASTER, Console::No },
            { "mobdropdump", HandleROMobDropDumpCommand, SEC_GAMEMASTER, Console::Yes },
            { "mobdropsample", HandleROMobDropSampleCommand, SEC_GAMEMASTER, Console::No },
            { "setcart",  HandleROSetCartCommand, SEC_GAMEMASTER, Console::No },
            { "setriding", HandleROSetRidingCommand, SEC_GAMEMASTER, Console::No },
            { "setfalcon", HandleROSetFalconCommand, SEC_GAMEMASTER, Console::No },
            { "spiritball", HandleROSpiritBallCommand, SEC_GAMEMASTER, Console::No },
            { "breakrate", HandleROBreakRateCommand, SEC_GAMEMASTER, Console::No },
            { "producerate", HandleROProduceRateCommand, SEC_GAMEMASTER, Console::No },
            { "units",    HandleROUnitsCommand,  SEC_GAMEMASTER, Console::No },
            { "info",     HandleROInfoCommand,   SEC_GAMEMASTER, Console::No },
            { "meta",     HandleROMetaCommand,   SEC_GAMEMASTER, Console::No }, // MW-DEV4 30-M5: the Meta reads, exact (memory only)
            { "go",       HandleROGoCommand,     SEC_GAMEMASTER, Console::No },
            { "form",     HandleROFormCommand,   SEC_GAMEMASTER, Console::No },
            { "job",      HandleROJobCommand,    SEC_GAMEMASTER, Console::No },
            { "level",    HandleROLevelCommand,  SEC_GAMEMASTER, Console::No },
            { "exp",      HandleROExpCommand,    SEC_GAMEMASTER, Console::No },
            { "stats",    HandleROStatsCommand,  SEC_GAMEMASTER, Console::No },
            { "zeny",     HandleROZenyCommand,   SEC_GAMEMASTER, Console::No },
            { "equip",    HandleROEquipCommand,  SEC_GAMEMASTER, Console::No },
            { "give",     HandleROGiveCommand,   SEC_GAMEMASTER, Console::No },
            { "refine",   HandleRORefineCommand, SEC_GAMEMASTER, Console::No },
            { "skill",    HandleROSkillCommand,  SEC_GAMEMASTER, Console::No },
            { "battle",   HandleROBattleCommand, SEC_GAMEMASTER, Console::No },
            { "sc",       HandleROStatusChangeCommand, SEC_GAMEMASTER, Console::No },
            { "song",     HandleROSongCommand,   SEC_GAMEMASTER, Console::No },
            { "scend",    HandleROStatusChangeEndCommand, SEC_GAMEMASTER, Console::No },
            { "scrate",   HandleROStatusChangeRateCommand, SEC_GAMEMASTER, Console::No },
            { "sclist",   HandleROStatusChangeListCommand, SEC_GAMEMASTER, Console::No },
            { "striprate", HandleROStripRateCommand, SEC_GAMEMASTER, Console::No },
            { "identity", identityCommandTable },
            { "lent",     lentCommandTable },
            { "placement", placementCommandTable },
            { "carried",  carriedCommandTable },
            { "npc",      npcCommandTable },
            { "quest",    questCommandTable },
            { "room",     roomCommandTable },
        };

        static ChatCommandTable commandTable =
        {
            { "ro", roCommandTable },
        };
        return commandTable;
    }

    static bool HandleROStatusCommand(ChatHandler* handler, Tail /*ignored*/)
    {
        // MW-DEV chunk R7a fix batch (R7a-REVIEW N3): any text after it is taken and ignored (Tail), so the command is true on every input and never
        // prints the .ro help
        // MW-DEV chunk R7a (R7a-PLAN Answers, Lane UI Q5; R7a-DESIGN-CHECK M1, M2): the addon-free status request.  FrameXML sends it once per login (on the
        // core's addon command channel: SendAddonMessage("AzerothCore", "i<4-char counter>ro status", "WHISPER", <self>), only when no ROWOWSTATUS came
        // first.  Its only reply of its own is the ROWOWSTATUS addon message (SendROStatusToClient), and only when there is one to send; every realm gets it,
        // so it is SILENT on every other path: true always (false would print the .ro help), no refusal helper, no line, the module checked first.  On the
        // addon channel the core still answers "a" and "o" under the AzerothCore prefix, never in chat.  Read-only and idempotent: memory only (never
        // GetIdentity, no database), and twice gives the same message
        WorldSession* session = handler->GetSession();
        Player* player = session != nullptr ? session->GetPlayer() : nullptr;
        if (player == nullptr || ROWOW->IsEnabled == false)
            return true;
        ROWOW->SendROStatusToClient(player, true); // Sends nothing for no identity in memory, the empty one, an unmade one or an unseated class
        return true;
    }

    static bool HandleROSyncCommand(ChatHandler* handler)
    {
        // The RO_Identity addon asks for the form state once it's loaded (after a login or a reload of the interface)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        ROWOW->SendROFormStateToClient(player);
        ROWOW->SendROStatusToClient(player, true); // MW-DEV chunk R7a: a request (out of the form, one compute a second at most)
        ROWOW->SendHairToClient(player);
        ROWOW->SendSavePlaceToClient(player, true); // The tooltips' "Your save is in" (ROWOW_ReturnTether.cpp; a command is the world thread)
        ROWOW->SendReturnTetherToClient(player, true); // ... and the return tether's place, on its aura's tooltip
        ROWOW->SendFamilyToClient(player); // The Ragnarok page's family (ROWOW_Family.cpp)
        ROWOW->SendJobNamesToClient(player); // The jobs' names, for the unit tooltip (ROWOW_WorldIdentity.cpp)
        ROWOW->SendROSkillViewCapability(player); // MW-DEV chunk 35-R1b: "ROWOWSKILLVIEW<tab>C<tab>1", .ro skills <classKey> is answered (module on only)
        if (ROWOWIdentity* spCostIdentity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity"))
        {
            spCostIdentity->IsSkillSPCostsSent = false; // The skills' SP costs again, at the next update (UpdateSkillSPCosts)
            ROWOW->SendLentTreesToClient(player, *spCostIdentity, true); // MW-DEV chunk 31-B23 (B23-PLAN 8.1): the lent tree (or an empty one) and ROWOWTREES
        }
        if (ROWOW->IsInROForm(player) == true)
        {
            ROWOW->SendItemCardsToClient(player, *ROWOW->GetIdentity(player), true);
            ROWOW->SendSkillsToClient(player, *ROWOW->GetIdentity(player), true);
            ROWOW->SendSpiritBallsToClient(player);
            ROWOW->SendQuestsToClient(player);
            ROWOW->ClifSendPetStatus(player);
            // The homunculus and mercenary windows lose what they had with a reload of the interface ("You have no mercenary." with one under contract)
            ROWOW->ClifHomInfo(player);
            ROWOW->ClifMercenaryInfo(player);
            ROWOW->GetIdentity(player)->SentWaitingRoomMessage.clear();
        }
        return true;
    }

    // Waiting rooms (R8.3): the RO_Identity addon's bubble joins a room (chat_joinchat, clif_parse_ChatRoomJoin) and its window's Leave button
    // leaves it (chat_leavechat, clif_parse_ChatLeave)
    static bool HandleRORoomJoinCommand(ChatHandler* handler, uint32 roomID, Optional<std::string> password)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->ChatJoinChat(player, roomID, password.has_value() == true ? *password : std::string());
        return true;
    }

    // The room window's creation (clif_parse_CreateChatRoom) and the owner's changes (clif_parse_ChatRoomStatusChange): the limit, 1 for public, a
    // password ("-" for none) and the title
    static bool HandleRORoomCreateCommand(ChatHandler* handler, int32 limit, uint32 isPublic, std::string password, Tail title)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->ChatCreatePCChat(player, std::string(title), password == "-" ? std::string() : password, limit, isPublic != 0);
        return true;
    }

    static bool HandleRORoomSetCommand(ChatHandler* handler, int32 limit, uint32 isPublic, std::string password, Tail title)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->ChatChangeChatStatus(player, std::string(title), password == "-" ? std::string() : password, limit, isPublic != 0);
        return true;
    }

    static bool HandleRORoomOwnerCommand(ChatHandler* handler, Tail name)
    {
        // clif_parse_ChangeChatOwner
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->ChatChangeChatOwner(player, std::string(name));
        return true;
    }

    static bool HandleRORoomKickCommand(ChatHandler* handler, Tail name)
    {
        // clif_parse_KickFromChat
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->ChatKickChat(player, std::string(name));
        return true;
    }

    static bool HandleRORoomSayCommand(ChatHandler* handler, Tail text)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->ChatRoomSay(player, std::string(text));
        return true;
    }

    static bool HandleRORoomLeaveCommand(ChatHandler* handler)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->ChatLeaveChat(player, false);
        return true;
    }

    // The quest log (R8): list and active are the RO quest window's (its list, and a quest switched on or off); set, complete, erase and
    // check are setquest, completequest, erasequest and checkquest for testing, on the selected player (or yourself)
    static bool HandleROQuestListCommand(ChatHandler* handler)
    {
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOW->SendQuestsToClient(player);
        return true;
    }

    static bool HandleROQuestActiveCommand(ChatHandler* handler, uint32 questID, uint32 isActive)
    {
        // clif_parse_questStateAck: an active quest made inactive or back
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOW->QuestUpdateStatus(player, questID, isActive != 0 ? ROWOW_QUEST_STATE_ACTIVE : ROWOW_QUEST_STATE_INACTIVE);
        return true;
    }

    static bool HandleROQuestSetCommand(ChatHandler* handler, uint32 questID)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        handler->PSendSysMessage("setquest {}: {}", questID, ROWOW->QuestAdd(player, questID) == 0 ? "given" : "refused (unknown, or already in the log)");
        return true;
    }

    static bool HandleROQuestCompleteCommand(ChatHandler* handler, uint32 questID)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        handler->PSendSysMessage("completequest {}: {}", questID, ROWOW->QuestUpdateStatus(player, questID, ROWOW_QUEST_STATE_COMPLETE) == 0 ? "complete" : "not active");
        return true;
    }

    static bool HandleROQuestEraseCommand(ChatHandler* handler, uint32 questID)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        handler->PSendSysMessage("erasequest {}: {}", questID, ROWOW->QuestDelete(player, questID) == 0 ? "erased" : "not in the log");
        return true;
    }

    static bool HandleROQuestCheckCommand(ChatHandler* handler, uint32 questID)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOWIdentity const& identity = *ROWOW->GetIdentity(player);
        handler->PSendSysMessage("checkquest {}: HAVEQUEST {}, PLAYTIME {}, HUNTING {}", questID, ROWOW->QuestCheck(identity, questID, ROWOW_QUEST_CHECK_HAVEQUEST),
            ROWOW->QuestCheck(identity, questID, ROWOW_QUEST_CHECK_PLAYTIME), ROWOW->QuestCheck(identity, questID, ROWOW_QUEST_CHECK_HUNTING));
        return true;
    }

    // MW-DEV chunk 31-B23 (B23-PLAN 8.2; OUTOFFORM H1, H4; design check S6): the body's tree is spent anywhere it can be spent now (CanSpendROSkillsNow:
    // made, the active Ragnarok class's, nothing waiting; no form term, O-140).  Else one line (QI5's), and the trees again only when the body is the
    // active seat's (GetROStatusClassKey: a body a swap still waits to replace would be filed under the wrong key).  Null when refused
    static ROWOWIdentity* GetSpendableBodyOrRefuse(ChatHandler* handler, Player* player)
    {
        if (IsModuleOffRefused(handler) == true || player == nullptr)
            return nullptr;
        ROWOWIdentity* body = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        bool const isLoaded = body != nullptr && body->IsLoaded == true && body->AreRowsLoaded == true;
        if (isLoaded == true && ROWOW->CanSpendROSkillsNow(player, *body) == true)
            return body;
        handler->SendErrorMessage("Your Ragnarok skills can't be changed right now.");
        SendTreesAgain(player, body);
        return nullptr;
    }

    // MW-DEV chunk 31-B23: both trees and ROWOWTREES again (a refusal's, a plan's end), only for a made body that is the active seat's (design check S6)
    static void SendTreesAgain(Player* player, ROWOWIdentity* body)
    {
        if (player == nullptr || body == nullptr || body->IsLoaded == false || body->AreRowsLoaded == false || body->Exists == false || body->IdentityID == 0 ||
            ROWOWMod::GetROStatusClassKey(player, *body) == 0)
            return;
        ROWOW->SendSkillsToClient(player, *body, true);
        ROWOW->SendLentTreesToClient(player, *body, true);
    }

    // A plan, "<skill ID>:<levels>,..." with the needed skills first, raised level by level on the target (the body or its lent part) until the first
    // refused level.  MW-DEV chunk 31-B23 (design check N4): the tree per level (PCSkillUp), the refresh and the sends once at the end.  True when no
    // level was refused.  Fix batch (B23-REVIEW-SERVER N9): a malformed entry (no "id:levels", skill 0) is a refusal too, so .ro lentplan says so
    static bool RaiseSkillPlan(Player* player, ROWOWIdentity& target, std::string const& planText)
    {
        bool isRefused = false;
        bool isRaised = false;
        for (std::string_view entryText : Acore::Tokenize(planText, ',', false))
        {
            std::vector<std::string_view> fields = Acore::Tokenize(entryText, ':', false);
            uint16 skillID = fields.size() == 2 ? uint16(strtoul(std::string(fields[0]).c_str(), nullptr, 10)) : 0;
            uint32 levelCount = fields.size() == 2 ? uint32(strtoul(std::string(fields[1]).c_str(), nullptr, 10)) : 0;
            if (skillID == 0)
            {
                isRefused = true;
                break;
            }
            for (uint32 levelIndex = 0; levelIndex < levelCount && isRefused == false; levelIndex++)
            {
                isRefused = ROWOW->PCSkillUp(player, target, skillID) == false;
                isRaised = isRaised == true || isRefused == false;
            }
            if (skillID == 0 || isRefused == true)
                break;
        }
        if (isRaised == true)
            ROWOW->RefreshROForm(player); // In the form the spells and the window; out of it the status (R7a)
        return isRefused == false;
    }

    static bool HandleROSkillUpCommand(ChatHandler* handler, std::string skillName)
    {
        // The Skill window's + buttons: one more level of a skill (by skill_db Name or ID), for a skill point (rAthena's clif_parse_SkillUp).  MW-DEV chunk
        // 31-B23 (B23-PLAN 8.2, OUTOFFORM H5): in or out of the form; the tree is sent after a success too
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        ROWOWIdentity* body = GetSpendableBodyOrRefuse(handler, player);
        if (body == nullptr)
            return false;
        uint16 skillID = ROWOW->GetSkillIDByName(skillName);
        if (skillID == 0)
            skillID = uint16(strtoul(skillName.c_str(), nullptr, 10));
        if (ROWOW->PCSkillUp(player, *body, skillID) == true)
            ROWOW->RefreshROForm(player);
        ROWOW->SendSkillsToClient(player, *body, true); // Refused: the window shows the tree again; raised: the new tree (in and out of the form)
        return true;
    }

    static bool HandleROSkillPlanCommand(ChatHandler* handler, std::string planText)
    {
        // The Skill window's Apply: the skill points it planned, "<skill ID>:<levels>,..." with the needed skills first, each level raised as
        // .ro skillup raises it (one command, as one chat line per level would trip the chat flood limit).  It stops at the first refused level.
        // MW-DEV chunk 31-B23 (B23-PLAN 8.2): the body's, in or out of the form
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        ROWOWIdentity* body = GetSpendableBodyOrRefuse(handler, player);
        if (body == nullptr)
            return false;
        RaiseSkillPlan(player, *body, planText);
        ROWOW->SendSkillsToClient(player, *body, true);
        return true;
    }

    static bool HandleROLentPlanCommand(ChatHandler* handler, uint32 classKey, std::string planText)
    {
        // MW-DEV chunk 31-B23 (B23-PLAN 8.3): the lent tree's Apply (the Progression screen's Secondary row), "<skill ID>:<levels>,..." as .ro skillplan,
        // on the seated Secondary named by its record key only (the client never names an identity: a stale window fails the key test).  Accepted only
        // while the lent tree can be spent now (CanSpendLentSkillsNow); else, or at the first refused level, one line, and both trees again
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (IsModuleOffRefused(handler) == true || player == nullptr)
            return false;
        ROWOWIdentity* body = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
        bool const isLoaded = body != nullptr && body->IsLoaded == true && body->AreRowsLoaded == true;
        if (isLoaded == false || ROWOW->CanSpendLentSkillsNow(player, *body) == false || ROWOW->GetLiveLentClassKey(player, *body) != classKey)
        {
            handler->SendErrorMessage("Your Ragnarok skills can't be changed right now.");
            SendTreesAgain(player, body);
            return false;
        }
        if (RaiseSkillPlan(player, *body->Lent, planText) == false)
            handler->SendSysMessage("Your Ragnarok skills can't be changed right now.");
        SendTreesAgain(player, body);
        return true;
    }

    // MW-DEV chunk RO-H1b (R3-PROOF F-1, W3b-PHASEB-PROOF-W2b F-7): a command refused for the identity in use says why, and that line is the reply
    // (SetSentErrorMessage: no core USAGE lines after it).  The empty identity (R3, ID 0) has its own line; the player's own or a GM's target
    // MW-DEV chunk RO-H1b fix batch (H1B-REVIEW S1): read only, never loaded here (GetIdentity's load puts a world equipment set in use, and the
    // next save writes its rows): with the module on, every logged-in character's identity is loaded at login; one not loaded yet is not "empty"
    static ROWOWIdentity const* GetLoadedIdentity(Player const* player)
    {
        ROWOWIdentity const* identity = player != nullptr ? player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") : nullptr;
        return identity != nullptr && identity->IsLoaded == true && identity->AreRowsLoaded == true ? identity : nullptr;
    }

    static bool IsEmptyIdentityInUse(Player const* player)
    {
        ROWOWIdentity const* identity = GetLoadedIdentity(player);
        return identity != nullptr && identity->IdentityID == 0;
    }

    // MW-DEV chunk RO-H1b fix batch (H1B-REVIEW S1): with the module off, this line first, and no identity is touched
    static bool IsModuleOffRefused(ChatHandler* handler)
    {
        if (ROWOW->IsEnabled == true)
            return false;
        handler->SendErrorMessage("Ragnarok Online is off on this realm.");
        return true;
    }

    static void SendEmptyIdentityRefusal(ChatHandler* handler, Player const* player)
    {
        if (handler->GetSession() != nullptr && handler->GetSession()->GetPlayer() == player)
            handler->SendErrorMessage("No Ragnarok Online character is in use.");
        else
            handler->SendErrorMessage("{} has no Ragnarok Online character in use.", player->GetName());
    }

    // True in the form; else the refusal is sent (MW-DEV chunk RO-H1b, R3-PROOF F-1)
    static bool IsFormPlayerOrRefuse(ChatHandler* handler, Player* player)
    {
        if (IsModuleOffRefused(handler) == true)
            return false;
        if (player != nullptr && ROWOW->IsInROForm(player) == true)
            return true;
        if (player != nullptr && IsEmptyIdentityInUse(player) == true)
            SendEmptyIdentityRefusal(handler, player);
        else if (player != nullptr && (handler->GetSession() == nullptr || handler->GetSession()->GetPlayer() != player))
            handler->SendErrorMessage("{} is not in the Ragnarok Online world.", player->GetName());
        else
            handler->SendErrorMessage("Only in the Ragnarok Online world.");
        return false;
    }

    // The player in the form, else null with the refusal sent (MW-DEV chunk RO-H1b, R3-PROOF F-1)
    static Player* GetFormPlayer(ChatHandler* handler)
    {
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        return IsFormPlayerOrRefuse(handler, player) == true ? player : nullptr;
    }

    static bool HandleROPetCommand(ChatHandler* handler, uint32 menuNum)
    {
        // The pet window's menu (clif_parse_PetMenu): 0 status, 1 feed, 2 performance, 3 return to egg, 4 take the accessory off
        Player* player = handler->GetSession()->GetPlayer();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOW->PetMenu(player, int32(menuNum));
        return true;
    }

    static bool HandleROHomCommand(ChatHandler* handler, uint32 menuNum)
    {
        // The homunculus window's menu (clif_parse_HomMenu): 0 information, 1 feed, 2 delete
        Player* player = handler->GetSession()->GetPlayer();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOW->HomMenu(player, int32(menuNum));
        return true;
    }

    static bool HandleROHomNameCommand(ChatHandler* handler, Tail name)
    {
        // The homunculus window's rename (clif_parse_ChangeHomunculusName)
        Player* player = handler->GetSession()->GetPlayer();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOW->HomChangeName(player, std::string(name));
        return true;
    }

    // ai.lua's commands: follow (Alt+T), hold, attack the selected monster, and move (the next ROWOW_SPELL_FOLLOWER_ORDER's spot, RO's Alt and click)
    static bool HandleFollowerOrder(ChatHandler* handler, int32 followerType, std::string_view order)
    {
        Player* player = handler->GetSession()->GetPlayer();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        if (MWMetaPetKeys::RefuseWindowCommand(player) == true) // MW-DEV T1314 (Meta 65 Focused Commander): no orders below full health
            return true;
        if (order == "follow")
            ROWOW->FollowerOrderFollow(player, followerType);
        else if (order == "hold")
            ROWOW->FollowerOrderHold(player, followerType);
        else if (order == "attack")
            ROWOW->FollowerOrderAttack(player, followerType, player->GetSelectedUnit());
        else if (order == "move")
            ROWOW->FollowerSendGroundOrder(player, followerType);
        else
            return false;
        return true;
    }

    static bool HandleROHomOrderCommand(ChatHandler* handler, std::string_view order)
    {
        return HandleFollowerOrder(handler, ROWOW_BL_HOM, order);
    }

    static bool HandleROMerOrderCommand(ChatHandler* handler, std::string_view order)
    {
        return HandleFollowerOrder(handler, ROWOW_BL_MER, order);
    }

    static bool HandleROHomSkillCommand(ChatHandler* handler, uint32 skillID, uint32 skillLevel)
    {
        // A skill of the homunculus window, on the selected unit (the master for a support skill, itself for a self skill)
        Player* player = handler->GetSession()->GetPlayer();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        if (MWMetaPetKeys::RefuseWindowCommand(player) == true) // MW-DEV T1314 (Meta 65)
            return true;
        ROWOW->FollowerOrderSkill(player, ROWOW_BL_HOM, uint16(skillID), uint16(skillLevel), player->GetSelectedUnit());
        return true;
    }

    static bool HandleROMerSkillCommand(ChatHandler* handler, uint32 skillID, uint32 skillLevel)
    {
        Player* player = handler->GetSession()->GetPlayer();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        if (MWMetaPetKeys::RefuseWindowCommand(player) == true) // MW-DEV T1314 (Meta 65)
            return true;
        ROWOW->FollowerOrderSkill(player, ROWOW_BL_MER, uint16(skillID), uint16(skillLevel), player->GetSelectedUnit());
        return true;
    }

    static bool HandleROHomSkillUpCommand(ChatHandler* handler, uint32 skillID)
    {
        // pc_skillup's homunculus branch
        Player* player = handler->GetSession()->GetPlayer();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOWHomunData* hd = ROWOW->GetHomunculus(player);
        if (hd == nullptr)
        {
            handler->SendErrorMessage("No homunculus is out.");
            return false;
        }
        ROWOW->HomSkillUp(player, *hd, uint16(skillID));
        return true;
    }

    static bool HandleROHomAutoFeedCommand(ChatHandler* handler, uint32 isOn)
    {
        // clif_parse_configuration's CONFIG_HOMUNCULUS_AUTOFEED
        Player* player = handler->GetSession()->GetPlayer();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOWHomunData* hd = ROWOW->GetHomunculus(player);
        if (hd == nullptr || ROWOW->BattleConfig.FeatureHomunculusAutofeed == 0)
        {
            handler->SendErrorMessage(hd == nullptr ? "No homunculus is out." : "Homunculus autofeed is off on this server.");
            return false;
        }
        hd->IsAutoFeed = isOn != 0;
        ROWOW->ClifHomInfo(player);
        return true;
    }

    static bool HandleROHomSetCommand(ChatHandler* handler, std::string_view field, int64 value)
    {
        // For tests: class (a new homunculus of it), level, intimacy, hunger, exp, gainexp, hp, sp, skill points
        Player* player = handler->GetSession()->GetPlayer();
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        if (field == "class")
            return ROWOW->HomGMSetClass(player, uint32(value));
        ROWOWHomunData* hd = identity->Homunculus.get();
        if (hd == nullptr)
        {
            handler->SendErrorMessage("No homunculus."); // MW-DEV chunk RO-H1b (R3-PROOF F-1)
            return false;
        }
        if (field == "evolve")
            return ROWOW->HomEvolution(player, *hd);
        if (field == "level")
            ROWOW->HomSetMaxLevels(player, int32(value));
        else if (field == "intimacy")
            hd->Intimacy = uint32(value);
        else if (field == "hunger")
            hd->Hunger = int32(value);
        else if (field == "exp")
            hd->Exp = uint64(value);
        else if (field == "gainexp")
            ROWOW->HomGainExp(player, *hd, uint64(value));
        else if (field == "points")
            hd->SkillPoints = int32(value);
        else if (field == "hungertimer")
            hd->HungryTimer = uint32(value);
        else if (Creature* md = ROWOW->GetFollowerCreature(player, *hd); md != nullptr && field == "hp")
            md->SetHealth(uint32(value));
        else if (md != nullptr && field == "sp")
            md->SetPower(POWER_MANA, uint32(value));
        else
            return false;
        ROWOW->ClifHomInfo(player);
        handler->PSendSysMessage("Homunculus {}: class {}, level {}, exp {}/{}, intimacy {}, hunger {}, points {}, hp {}, vaporize {}", hd->Name, hd->ClassID, hd->Level, hd->Exp, hd->ExpNext, hd->Intimacy, hd->Hunger,
            hd->SkillPoints, hd->HP, hd->Vaporize);
        return true;
    }

    static bool HandleROHomStatusCommand(ChatHandler* handler)
    {
        Player* player = handler->GetSession()->GetPlayer();
        handler->PSendSysMessage("{}", ROWOW->GetFollowerStatusDump(player, ROWOW_BL_HOM));
        return true;
    }

    static bool HandleROMerStatusCommand(ChatHandler* handler)
    {
        Player* player = handler->GetSession()->GetPlayer();
        handler->PSendSysMessage("{}", ROWOW->GetFollowerStatusDump(player, ROWOW_BL_MER));
        return true;
    }

    static bool HandleROHomForceCommand(ChatHandler* handler, uint32 classID, int32 level, uint32 maxHP, uint32 maxSP, int32 str, int32 agi, int32 vit, int32 int_, int32 dex, int32 luk, uint32 intimacy, int32 hunger)
    {
        // For tests, the oracle's @oraclehom set: stats whole, no skills known
        Player* player = handler->GetSession()->GetPlayer();
        ROWOWHomunData* hd = ROWOW->GetHomunculus(player);
        ROWOWHomunculusDB const* db = ROWOW->GetHomunculusDBForTest(classID);
        if (hd == nullptr || db == nullptr)
        {
            handler->SendErrorMessage(hd == nullptr ? "No homunculus is out." : "No such homunculus class."); // MW-DEV chunk RO-H1b (R3-PROOF F-1)
            return false;
        }
        hd->DB = db;
        hd->ClassID = classID;
        hd->Level = level;
        hd->MaxHP = maxHP;
        hd->MaxSP = maxSP;
        hd->Stats[ROWOW_STAT_STR] = str * 10;
        hd->Stats[ROWOW_STAT_AGI] = agi * 10;
        hd->Stats[ROWOW_STAT_VIT] = vit * 10;
        hd->Stats[ROWOW_STAT_INT] = int_ * 10;
        hd->Stats[ROWOW_STAT_DEX] = dex * 10;
        hd->Stats[ROWOW_STAT_LUK] = luk * 10;
        hd->Intimacy = intimacy;
        hd->Hunger = hunger;
        hd->Skills.clear();
        ROWOW->HomGMRefresh(player, *hd);
        return true;
    }

    static bool HandleROHomForceSkillCommand(ChatHandler* handler, uint32 skillID, uint32 skillLevel)
    {
        // For tests, the oracle's @oraclehom skill
        Player* player = handler->GetSession()->GetPlayer();
        ROWOWHomunData* hd = ROWOW->GetHomunculus(player);
        if (hd == nullptr)
        {
            handler->SendErrorMessage("No homunculus is out."); // MW-DEV chunk RO-H1b (R3-PROOF F-1)
            return false;
        }
        hd->Skills[uint16(skillID)] = uint16(skillLevel);
        ROWOW->HomGMRefresh(player, *hd);
        return true;
    }

    static bool RunFollowerBattle(ChatHandler* handler, int32 followerType, uint32 swings, Optional<uint32> skillID, Optional<uint32> skillLevel)
    {
        // RO attacks between the homunculus or mercenary and the selected monster, not dealt, as the oracle's @oraclehom dmg and @oraclemer dmg print them
        Player* player = handler->GetSession()->GetPlayer();
        Creature* mob = handler->getSelectedCreature();
        ROWOWFollower* fd = ROWOW->GetFollower(player, followerType);
        Creature* md = fd != nullptr ? ROWOW->GetFollowerCreature(player, *fd) : nullptr;
        if (md == nullptr || mob == nullptr || ROWOW->GetROMobID(mob) == 0)
        {
            handler->SendErrorMessage("Select an RO monster, with the homunculus or mercenary out.");
            return false;
        }
        bool isHomunculus = followerType == ROWOW_BL_HOM;
        RunBattleSwings(handler, isHomunculus == true ? "hom2mob" : "mer2mob", swings, md, mob, ROWOW_BF_WEAPON, 0, 0, 0);
        RunBattleSwings(handler, isHomunculus == true ? "mob2hom" : "mob2mer", swings, mob, md, ROWOW_BF_WEAPON, 0, 0, 0);
        ROWOWSkill const* skill = skillID.has_value() == true ? ROWOW->GetSkill(uint16(*skillID)) : nullptr;
        if (skill == nullptr)
            return true;
        uint16 level = uint16(skillLevel.value_or(1));
        BattlePrint(handler, fmt::format("skill id={} lv={} cast_ms={} delay_ms={} heal={}", *skillID, level, ROWOW->SkillCastFix(md, uint16(*skillID), level), ROWOW->SkillDelayFix(md, uint16(*skillID), level),
            ROWOW->SkillCalcHeal(md, player, uint16(*skillID), level, true)));
        if (skill->AttackType == ROWOW_BF_WEAPON || skill->AttackType == ROWOW_BF_MAGIC || skill->AttackType == ROWOW_BF_MISC)
            RunBattleSwings(handler, isHomunculus == true ? "homskill" : "merskill", swings, md, mob, skill->AttackType, uint16(*skillID), level, 0);
        return true;
    }

    static bool HandleROHomBattleCommand(ChatHandler* handler, uint32 swings, Optional<uint32> skillID, Optional<uint32> skillLevel)
    {
        return RunFollowerBattle(handler, ROWOW_BL_HOM, swings, skillID, skillLevel);
    }

    static bool HandleROMerBattleCommand(ChatHandler* handler, uint32 swings, Optional<uint32> skillID, Optional<uint32> skillLevel)
    {
        return RunFollowerBattle(handler, ROWOW_BL_MER, swings, skillID, skillLevel);
    }

    static bool HandleROMerDismissCommand(ChatHandler* handler)
    {
        // clif_parse_mercenary_action's delete
        Player* player = handler->GetSession()->GetPlayer();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        if (ROWOW->GetMercenary(player) == nullptr)
        {
            handler->SendErrorMessage("No mercenary is out.");
            return false;
        }
        ROWOW->MercenaryDelete(player, 2);
        return true;
    }

    static bool HandleROMerSetCommand(ChatHandler* handler, std::string_view field, int64 value)
    {
        // For tests: lifetime in ms, kills, hp, sp, faith; create <class> makes one for 30 minutes
        Player* player = handler->GetSession()->GetPlayer();
        if (field == "create")
            return ROWOW->MercenaryCreate(player, uint32(value), 1800000);
        ROWOWMercData* md = ROWOW->GetMercenary(player);
        if (md == nullptr)
            return false;
        if (field == "lifetime")
            md->LifeTime = value;
        else if (field == "kills")
            md->KillCount = uint32(value);
        else if (field == "faith")
            ROWOW->MercenarySetFaith(player, int32(value) - ROWOW->MercenaryGetFaith(player));
        else if (Creature* creature = ROWOW->GetFollowerCreature(player, *md); creature != nullptr && field == "hp")
            creature->SetHealth(uint32(value));
        else if (creature != nullptr && field == "sp")
            creature->SetPower(POWER_MANA, uint32(value));
        else
            return false;
        ROWOW->ClifMercenaryInfo(player);
        handler->PSendSysMessage("Mercenary {}: lifetime {}, kills {}, hp {}, faith {}, calls {}", md->DB->Name, md->LifeTime, md->KillCount, md->HP, ROWOW->MercenaryGetFaith(player), ROWOW->MercenaryGetCalls(player));
        return true;
    }

    static bool HandleROPetNameCommand(ChatHandler* handler, Tail name)
    {
        // The pet window's rename (clif_parse_ChangePetName)
        Player* player = handler->GetSession()->GetPlayer();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOW->PetChangeName(player, std::string(name));
        return true;
    }

    static bool HandleROAdoptCommand(ChatHandler* handler, Tail argument)
    {
        // Adoption (ROWOW_Family.cpp): .ro adopt <name> asks that player to be the child of this one and its partner (the unit menu's "Adopt as Child",
        // clif_parse_Adopt_request); the child answers .ro adopt accept or .ro adopt decline (its popup, clif_parse_Adopt_reply)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        std::string text(argument);
        if (text == "accept" || text == "decline")
        {
            ROWOW->PCAdoptReply(player, text == "accept");
            return true;
        }
        if (ROWOW->IsInROForm(player) == false)
        {
            handler->SendSysMessage("Adoption is only possible in Midgard.");
            return true;
        }
        if (text.empty() == true)
        {
            handler->SendSysMessage("Usage: .ro adopt <name> (a character in your party), or .ro adopt accept|decline when asked.");
            return true;
        }
        Player* baby = normalizePlayerName(text) == true ? ObjectAccessor::FindPlayerByName(text) : nullptr;
        if (baby == nullptr)
        {
            handler->PSendSysMessage("{} isn't online.", text);
            return true;
        }
        ROWOW->PCAdoptRequest(player, baby);
        return true;
    }

    static bool HandleROFamilyCommand(ChatHandler* handler)
    {
        // For testing: the selected player's (or your) RO identity's family (ROWOW_Family.cpp), by identity ID and character name
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr)
            return false;
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        ROWOWFamily family = ROWOW->GetFamily(player);
        auto describe = [](ObjectGuid::LowType identityID) -> std::string
        {
            if (identityID == 0)
                return "none";
            std::string name = ROWOW->GetIdentityCharacterName(identityID);
            Player* member = ROWOW->FindIdentityPlayer(identityID, false);
            return fmt::format("{} ({}, {})", identityID, name.empty() == false ? name : std::string("?"), member != nullptr ? "online" : "away");
        };
        // (MW-DEV chunk R3, R3-PLAN P17: the identity by its ID, or none in use: the empty identity; no save slot any more)
        handler->PSendSysMessage("{} RO identity {}: partner {}, father {}, mother {}, child {}{}; wearing a wedding ring: {}", player->GetName(),
            identity->IdentityID != 0 ? fmt::format("{}", identity->IdentityID) : std::string("none in use"), describe(family.PartnerID), describe(family.FatherID),
            describe(family.MotherID), describe(family.ChildID), family.IsRingRemovalPending == true ? ", ring removal pending" : "",
            ROWOW->IsWearingWeddingRing(player) == true ? "yes" : "no");
        return true;
    }

    static bool HandleROPetHatchCommand(ChatHandler* handler, uint32 itemGUID)
    {
        // The pet window's pick of an egg (clif_parse_SelectEgg)
        Player* player = handler->GetSession()->GetPlayer();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOW->PetSelectEgg(player, itemGUID);
        return true;
    }

    static bool HandleROPetSetCommand(ChatHandler* handler, std::string kind, int32 value)
    {
        // GM: .ro petset hungry|intimate <value>, for tests: the pet's value and what follows from it, as a feeding would leave it
        Player* player = handler->GetSession()->GetPlayer();
        ROWOWPetData* pd = ROWOW->GetPet(player);
        if (pd == nullptr)
        {
            handler->SendErrorMessage("No pet is out.");
            return false;
        }
        if (kind == "hungry")
        {
            pd->Pet.Hungry = std::clamp(value, 0, 100);
            pd->HungryTimer = std::min<uint32>(pd->HungryTimer, 1000);
        }
        else if (kind == "intimate")
        {
            pd->Pet.Intimate = std::clamp(value, 0, 1000);
            ROWOW->RefreshROForm(player);
        }
        ROWOW->ClifSendPetStatus(player);
        handler->PSendSysMessage("Pet {}: hungry {}, intimate {}, equip {}", pd->Pet.Name, pd->Pet.Hungry, pd->Pet.Intimate, pd->Pet.EquipID);
        return true;
    }

    static bool HandleROPetMakeCommand(ChatHandler* handler, uint32 mobID)
    {
        // GM: the script command makepet, an egg of the monster's pet
        if (IsModuleOffRefused(handler) == true) // MW-DEV chunk RO-H1b fix batch (H1B-REVIEW S1): first; PetCreateEgg would load the identity
            return false;
        auto petIter = ROWOW->PetsByMobID.find(mobID);
        if (petIter == ROWOW->PetsByMobID.end())
        {
            handler->SendErrorMessage("That monster isn't a pet.");
            return false;
        }
        // MW-DEV chunk RO-H1b (R3-PROOF F-1): PetCreateEgg makes nothing for the empty identity, and its other refusals send no line of their own
        Player* player = handler->GetSession()->GetPlayer();
        if (IsEmptyIdentityInUse(player) == true)
        {
            SendEmptyIdentityRefusal(handler, player);
            return false;
        }
        if (ROWOW->PetCreateEgg(player, petIter->second) == false)
        {
            handler->SendErrorMessage("No egg was made.");
            return false;
        }
        return true;
    }

    static bool HandleROPetLootCommand(ChatHandler* handler, int32 max)
    {
        // GM: the script command petloot, which no pre-renewal pet has by itself
        ROWOW->PetLoot(handler->GetSession()->GetPlayer(), max);
        return true;
    }

    static bool HandleROPetTameRateCommand(ChatHandler* handler, uint32 runs)
    {
        // GM: pet_catch_process_end's rate on the selected monster, the rate in 10000 and how often it would land in runs rolls
        Creature* md = handler->getSelectedCreature();
        if (md == nullptr)
            return false;
        auto petIter = ROWOW->PetsByMobID.find(ROWOW->GetROMobID(md));
        if (petIter == ROWOW->PetsByMobID.end())
        {
            handler->SendErrorMessage("That monster isn't a pet.");
            return false;
        }
        int32 rate = ROWOW->PetCatchRate(handler->GetSession()->GetPlayer(), petIter->second, md);
        uint32 hits = 0;
        for (uint32 run = 0; run < runs; run++)
            if (uint32(rand32() % 10000) < uint32(rate))
                hits++;
        handler->PSendSysMessage("rate {} hp {}/{} hits {} of {}", rate, md->GetHealth(), md->GetMaxHealth(), hits, runs);
        return true;
    }

    static bool HandleROCartCommand(ChatHandler* handler)
    {
        // The cart window asks for the cart when it opens (clif_cartlist)
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->SendCartToClient(player, *ROWOW->GetIdentity(player), true);
        return true;
    }

    static bool HandleROCartAddCommand(ChatHandler* handler, uint32 bag, uint32 slot, Optional<uint32> amount)
    {
        // An item dragged from the bags onto the cart window (clif_parse_PutItemToCart), all of its stack unless an amount is given
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        Item* item = ROWOWMod::GetItemByClientPosition(player, bag, slot);
        if (item != nullptr)
            ROWOW->PCPutItemToCart(player, item, int32(amount.value_or(item->GetCount())));
        return true;
    }

    static bool HandleROCartGetCommand(ChatHandler* handler, uint32 cartSlot, Optional<uint32> amount)
    {
        // A cart item taken back into the bags (clif_parse_GetItemFromCart)
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        if (ROWOW->PCIsCartOn(player) == false || cartSlot >= ROWOW_MAX_CART)
        {
            handler->SendErrorMessage("No cart is on, or no such cart slot."); // MW-DEV chunk RO-H1b (R3-PROOF F-1)
            return false;
        }
        ROWOW->PCGetItemFromCart(player, int32(cartSlot), int32(amount.value_or(ROWOW->GetIdentity(player)->CartItems[cartSlot].Count)));
        return true;
    }

    static bool HandleROChangeCartCommand(ChatHandler* handler, uint32 type)
    {
        // clif_parse_ChangeCart: Change Cart picks a look its base level allows (2 above 40, 3 above 65, 4 above 80, 5 above 90)
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        if (ROWOW->PCIsCartOn(player) == false)
        {
            handler->SendErrorMessage("No cart is on."); // MW-DEV chunk RO-H1b (R3-PROOF F-1)
            return false;
        }
        if (ROWOW->PCCheckSkill(player, ROWOW_SKILL_MC_CHANGECART) <= 0 && ROWOW->PCCheckSkill(player, ROWOW_SKILL_MC_CARTDECORATE) <= 0)
        {
            handler->SendErrorMessage("You don't know Change Cart."); // MW-DEV chunk RO-H1b (R3-PROOF F-1)
            return false;
        }
        uint32 baseLevel = ROWOW->GetIdentity(player)->BaseLevel;
        if ((type == 5 && baseLevel > 90) || (type == 4 && baseLevel > 80) || (type == 3 && baseLevel > 65) || (type == 2 && baseLevel > 40) || type == 1)
            ROWOW->PCSetCart(player, int32(type));
        return true;
    }

    static bool HandleROCartOffCommand(ChatHandler* handler)
    {
        // clif_parse_RemoveOption: the Peco and the falcon are let go of first, then the cart (its items stay in it)
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        if (ROWOW->PCIsRiding(player) == true || ROWOW->PCIsFalcon(player) == true)
        {
            ROWOW->PCSetRiding(player, false);
            ROWOW->PCSetFalcon(player, false);
        }
        else
            ROWOW->PCSetCart(player, 0);
        return true;
    }

    static bool HandleROSpiritBallCommand(ChatHandler* handler, uint32 number)
    {
        // rAthena's @spiritball: the selected player (or the player) has that many Spirit Spheres, which stay (as the oracle's runs set them)
        Player* player = handler->getSelectedPlayerOrSelf();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        number = std::min<uint32>(number, ROWOW_MAX_SPIRITBALL);
        ROWOW->PCDelSpiritBall(player, ROWOW->PCGetSpiritBall(player), 1);
        for (uint32 i = 0; i < number; i++)
            ROWOW->PCAddSpiritBall(player, -1, ROWOW_MAX_SPIRITBALL);
        ROWOW->SendSpiritBallsToClient(player);
        handler->PSendSysMessage("{} has {} Spirit Spheres.", player->GetName(), ROWOW->PCGetSpiritBall(player));
        return true;
    }

    static bool HandleROSetRidingCommand(ChatHandler* handler, Optional<uint32> flag)
    {
        // A Peco breeder's (the script command setriding, R8; rAthena's @mount toggles): mounts a Peco (it needs Riding) or, with 0,
        // dismounts it
        Player* player = handler->getSelectedPlayerOrSelf();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOW->PCSetRiding(player, flag.value_or(1) != 0);
        handler->PSendSysMessage("{} {}.", player->GetName(), ROWOW->PCIsRiding(player) == true ? "rides a Peco Peco" :
            (flag.value_or(1) != 0 ? "can't mount a Peco Peco (no Riding)" : "has released the Peco Peco"));
        return true;
    }

    static bool HandleROSetFalconCommand(ChatHandler* handler, Optional<uint32> flag)
    {
        // The Hunter guild's falcon breeder (the script command setfalcon, R8; rAthena's @falcon toggles): a falcon (it needs Falconry Mastery)
        // or, with 0, none
        Player* player = handler->getSelectedPlayerOrSelf();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOW->PCSetFalcon(player, flag.value_or(1) != 0);
        handler->PSendSysMessage("{} {}.", player->GetName(), ROWOW->PCIsFalcon(player) == true ? "has a falcon" :
            (flag.value_or(1) != 0 ? "can't take a falcon (no Falconry Mastery)" : "has no falcon"));
        return true;
    }

    // The NPC scripts (R7): talk starts an NPC's script for the player from anywhere (by name, or the selected NPC creature), its dialog
    // in the RO NPC window or, with -chat, the chat; next, select, input, close and cancel are the window's answers (players' too)
    static bool HandleRONpcTalkCommand(ChatHandler* handler, Tail arguments)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        // .ro npc talk [-chat] [@<label>] [<name>]: the NPC's start, or one of its labels
        std::string name;
        std::string startLabel;
        bool isChat = false;
        for (std::string_view wordView : Acore::Tokenize(arguments, ' ', false))
        {
            std::string word(wordView);
            if (name.empty() == true && word == "-chat")
                isChat = true;
            else if (name.empty() == true && startLabel.empty() == true && word.size() > 1 && word[0] == '@')
                startLabel = word.substr(1);
            else
                name += (name.empty() == true ? "" : " ") + word;
        }
        ROWOWNpc const* npc = name.empty() == true ? ROWOW->GetCreatureNpc(handler->getSelectedCreature()) : ROWOW->GetNpcByName(name, ROWOW->GetUnitMapKey(player));
        if (npc == nullptr || npc->Script == nullptr)
        {
            handler->SendErrorMessage("No such script NPC (give its name, or select its creature).");
            return false;
        }
        handler->PSendSysMessage("Talking to {} ({}:{}).", npc->FullName, npc->SourceFile, npc->SourceLine);
        ROWOWScriptDialog* dialog = isChat == true ? static_cast<ROWOWScriptDialog*>(&ROWOW->ChatScriptDialog) : &ROWOW->WindowScriptDialog;
        if (ROWOW->StartNpcRun(player, npc, startLabel, dialog) == false)
            handler->SendSysMessage("That NPC can't be talked to now (disabled, or no such label).");
        return true;
    }

    static bool HandleRONpcNextCommand(ChatHandler* handler)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->NpcDialogNext(player);
        return true;
    }

    static bool HandleRONpcSelectCommand(ChatHandler* handler, int32 choice)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->NpcDialogSelect(player, choice);
        return true;
    }

    static bool HandleRONpcInputCommand(ChatHandler* handler, Tail value)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->NpcDialogInput(player, std::string(value));
        return true;
    }

    static bool HandleRONpcCloseCommand(ChatHandler* handler)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->NpcDialogClose(player);
        return true;
    }

    static bool HandleRONpcCancelCommand(ChatHandler* handler)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->EndNpcRun(player);
        return true;
    }

    static bool HandleRONpcEventCommand(ChatHandler* handler, Tail eventNameText)
    {
        std::string eventName(eventNameText); // NPC names can have spaces
        // donpcevent "<NPC>::<label>", run at the next world update with no player.  MW-DEV4 T1261 (gap G4, I9, ruling Q3): on the GM's own
        // map's plane (the console, or a GM with no character: physical)
        Player* gmPlayer = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        uint8 plane = gmPlayer != nullptr ? MapWorlds::GetPlaneOfMap(gmPlayer->GetMapId()) : uint8(MAP_PLANE_PHYSICAL);
        if (ROWOW->QueueNpcEvent(eventName, plane) == false)
        {
            handler->SendErrorMessage("No such NPC event.");
            return false;
        }
        handler->PSendSysMessage("Queued {}.", eventName);
        return true;
    }

    static bool HandleRONpcKillMobCommand(ChatHandler* handler, Tail eventText)
    {
        // Kills the nearest script monster on your map whose death event has the text (Manager#hnt::OnMyMobDead, OnMyMobDead2...), you
        // the killer, as a hit would: for testing the job tests' waves, whose decoys look like their targets (a monster's script name
        // isn't shown)
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        std::string text(eventText);
        if (text == "list")
        {
            // The living script monsters on your map, by event
            std::map<std::string, uint32> countsByEvent;
            std::lock_guard<std::mutex> lock(ROWOW->NpcStateMutex);
            for (auto const& scriptMobByGUID : ROWOW->ScriptMobsByGUID)
                if (scriptMobByGUID.second.TrueMapID == player->GetMapId()) // (the Map it is on: an astral twin lists its own)
                    countsByEvent[scriptMobByGUID.second.Event]++;
            for (auto const& countByEvent : countsByEvent)
                handler->PSendSysMessage("{}: {}", countByEvent.first, countByEvent.second);
            return true;
        }
        Creature* nearest = nullptr;
        std::vector<ObjectGuid> mobGUIDs;
        {
            std::lock_guard<std::mutex> lock(ROWOW->NpcStateMutex);
            for (auto const& scriptMobByGUID : ROWOW->ScriptMobsByGUID)
                if (scriptMobByGUID.second.TrueMapID == player->GetMapId() && (text.empty() == true || scriptMobByGUID.second.Event == text))
                    mobGUIDs.push_back(scriptMobByGUID.first);
        }
        for (ObjectGuid const& mobGUID : mobGUIDs)
        {
            Creature* creature = player->GetMap()->GetCreature(mobGUID);
            if (creature != nullptr && creature->IsAlive() == true && (nearest == nullptr || player->GetDistance(creature) < player->GetDistance(nearest)))
                nearest = creature;
        }
        if (nearest == nullptr)
        {
            handler->SendSysMessage("No such script monster alive on this map.");
            return true;
        }
        handler->PSendSysMessage("Killed {} ({} yards away).", nearest->GetName(), uint32(player->GetDistance(nearest)));
        Unit::Kill(player, nearest);
        return true;
    }

    static bool HandleRONpcStateCommand(ChatHandler* handler, Tail name)
    {
        // An NPC's place, OnTouch area, shown state, timer and the player holding its OnTouch_, by exname (or shown name)
        ROWOWNpc const* npc = ROWOW->GetNpcByName(std::string(name));
        if (npc == nullptr)
        {
            handler->SendErrorMessage("No such NPC.");
            return false;
        }
        std::lock_guard<std::mutex> lock(ROWOW->NpcStateMutex);
        // (MW-DEV4 T1261: the timer's stored plane last, 0 physical or 1 astral)
        handler->PSendSysMessage("{} (id {}): {} {},{} span {},{}; enabled {}, hidden {}, timer {} at {}, touching {} (astral {}), waiting room {}, timer plane {}",
            npc->FullName, npc->ID, npc->MapName, npc->X, npc->Y, npc->TriggerSpanX, npc->TriggerSpanY, npc->IsEnabled, npc->IsHidden, npc->Timer.IsRunning,
            npc->Timer.StoppedTick, npc->TouchingPlayerGUIDs[MAP_PLANE_PHYSICAL].ToString(), npc->TouchingPlayerGUIDs[MAP_PLANE_ASTRAL].ToString(),
            ROWOW->WaitingRoomsByNpcID.count(npc->ID) != 0 ? int64(ROWOW->WaitingRoomsByNpcID[npc->ID].Users.size()) : -1, uint32(npc->Timer.Plane));
        // ... and your own side of the NPC events: the cell last checked for areas, the areas held, your run and queue
        if (Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr)
        {
            ROWOWIdentity* identity = ROWOW->GetIdentity(player);
            handler->PSendSysMessage("You: teleporting {}, areas checked at {},{}, holding OnTouch_ {}, area {}, in a run {} (waits {}), {} queued", player->IsBeingTeleported(),
                identity->NpcTouchX, identity->NpcTouchY, identity->OnTouchNpcIDs.size(), identity->AreaNpcIDs.size(), identity->NpcRun != nullptr,
                identity->NpcRun != nullptr ? int32(identity->NpcRun->Wait) : -1, identity->QueuedNpcEvents.size());
        }
        return true;
    }

    static bool HandleRONpcVarCommand(ChatHandler* handler, std::string name, Optional<std::string> value)
    {
        // A script variable of the selected player (or yourself) in any scope (name, @name, #name, $name...), shown or set
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr)
            return false;
        ROWOWScriptContext context;
        ROWOW->SetupNpcRunContext(context, player, nullptr);
        context.Frames.emplace_back();
        std::string variableName = name;
        uint32 index = 0;
        size_t bracketPosition = name.find('[');
        if (bracketPosition != std::string::npos)
        {
            variableName = name.substr(0, bracketPosition);
            index = uint32(strtoul(name.c_str() + bracketPosition + 1, nullptr, 10));
        }
        if (variableName.empty() == false && variableName[0] == '.')
        {
            handler->SendErrorMessage("NPC variables (.name) need their NPC; use a script.");
            return false;
        }
        // A parameter (SkillPoint, Zeny, StatusPoint...) is read and set as the scripts do
        ROWOWScriptCommand const* parameter = ROWOWSCRIPT->GetCommand(ROWOWSCRIPT->GetCommandIndex(variableName));
        if (parameter != nullptr && parameter->IsParameter == true)
        {
            if (value.has_value() == true && parameter->Setter != nullptr)
                parameter->Setter(context, ROWOWScriptValue::FromNumber(strtoll(value->c_str(), nullptr, 10)));
            handler->PSendSysMessage("{} = {}", variableName, parameter->Function(context, {}).GetText());
            return true;
        }
        if (value.has_value() == true)
            ROWOWSCRIPT->SetVariable(context, variableName, index, ROWOWScriptValue::FromText(*value));
        handler->PSendSysMessage("{}[{}] = {}", variableName, index, ROWOWSCRIPT->GetVariable(context, variableName, index).GetText());
        return true;
    }

    static bool HandleROMessageCommand(ChatHandler* handler, Tail message)
    {
        // What the player's next Talkie Box says (RO's client asks for it as the trap is set, clif_parse_UseSkillToPosMoreInfo's sd->message)
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->GetSkillUnitData(player)->Message = std::string(message).substr(0, 79); // MESSAGE_SIZE
        handler->PSendSysMessage("Talkie Box message: {}", ROWOW->GetSkillUnitData(player)->Message);
        return true;
    }

    static bool HandleROSetCartCommand(ChatHandler* handler, uint32 type, Optional<uint32> weight)
    {
        // A Kafra's cart rental (the script command setcart, R8): a cart of a look (1-5), or none (0).  A weight (in tenths) is what
        // the cart weighs until its items next change, as the oracle's @oraclecart sets it, for Cart Revolution's damage checks
        Player* player = handler->getSelectedPlayerOrSelf();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        if (ROWOW->PCSetCart(player, int32(type)) == false)
        {
            handler->SendSysMessage("No cart: it needs Pushcart (and a cart look of 1-5).");
            return true;
        }
        if (weight.has_value() == true)
        {
            ROWOWIdentity* identity = ROWOW->GetIdentity(player);
            if (identity != nullptr)
            {
                identity->CartWeight = int32(*weight);
                handler->PSendSysMessage("Cart weight {} of {}.", identity->CartWeight, identity->CartWeightMax);
            }
        }
        return true;
    }

    // The buying store (clif_parse_ReqOpenBuyingStore and the others): "<item template>:<amount>:<price>,...", and the sales "<item template>:<amount>,..."
    static bool HandleROBuyOpenCommand(ChatHandler* handler, uint32 zenyLimit, std::string items, Tail title)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        std::vector<ROWOWBuyingStoreItem> storeItems;
        for (std::string_view itemText : Acore::Tokenize(items, ',', false))
        {
            std::vector<std::string_view> fields = Acore::Tokenize(itemText, ':', false);
            if (fields.size() != 3)
                return false;
            ROWOWBuyingStoreItem storeItem;
            storeItem.ItemTemplateID = uint32(strtoul(std::string(fields[0]).c_str(), nullptr, 10));
            storeItem.Amount = uint32(strtoul(std::string(fields[1]).c_str(), nullptr, 10));
            storeItem.Price = uint32(strtoul(std::string(fields[2]).c_str(), nullptr, 10));
            storeItems.push_back(storeItem);
        }
        std::string storeTitle(title);
        if (storeTitle.empty() == true)
            storeTitle = "Buying";
        ROWOW->BuyingStoreCreate(player, zenyLimit, storeTitle, storeItems);
        return true;
    }

    static bool HandleROBuyCloseCommand(ChatHandler* handler)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->BuyingStoreClose(player);
        return true;
    }

    static bool HandleROBuyListCommand(ChatHandler* handler, uint32 buyerGUID)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->BuyingStoreOpen(player, ObjectAccessor::GetPlayer(player->GetMap(), ObjectGuid::Create<HighGuid::Player>(buyerGUID)));
        return true;
    }

    static bool HandleROBuySellCommand(ChatHandler* handler, uint32 buyerGUID, uint32 buyerID, std::string sales)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        std::vector<std::pair<uint32, uint32>> saleList;
        for (std::string_view saleText : Acore::Tokenize(sales, ',', false))
        {
            std::vector<std::string_view> fields = Acore::Tokenize(saleText, ':', false);
            if (fields.size() != 2)
                return false;
            saleList.emplace_back(uint32(strtoul(std::string(fields[0]).c_str(), nullptr, 10)), uint32(strtoul(std::string(fields[1]).c_str(), nullptr, 10)));
        }
        ROWOW->BuyingStoreTrade(player, ObjectAccessor::GetPlayer(player->GetMap(), ObjectGuid::Create<HighGuid::Player>(buyerGUID)), buyerID, saleList);
        return true;
    }

    // /blacksmith, /alchemist and /taekwon (clif_parse_ranklist): 0, 1 or 2
    static bool HandleRORankingCommand(ChatHandler* handler, uint32 fameType)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr || fameType >= ROWOW_FAME_COUNT)
            return false;
        ROWOW->ClifSubRanklist(player, int32(fameType));
        return true;
    }

    // /doridori (clif_parse_NoviceDoriDori): a resting Taekwon or Star Gladiator, or a Super Novice, doubles its next skill SP regen
    static bool HandleRODoriDoriCommand(ChatHandler* handler)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        int64 upperClass = ROWOW->PCJobIDToMapID(identity->JobID) & ROWOW_MAPID_UPPERMASK;
        if (upperClass == ROWOW_MAPID_SUPER_NOVICE || ((upperClass == ROWOW_MAPID_SOUL_LINKER || upperClass == ROWOW_MAPID_STAR_GLADIATOR || upperClass == ROWOW_MAPID_TAEKWON) &&
            identity->IsTaekwonRest == true))
            identity->IsDoriDori = true;
        return true;
    }

    // For testing: the skill points left, and a script line run with the player attached (dispbottom shows what it finds)
    static bool HandleROSkillPointsCommand(ChatHandler* handler, uint32 points)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->GetIdentity(player)->SkillPoints = points;
        ROWOW->RefreshROForm(player);
        return true;
    }

    static bool HandleROScriptCommand(ChatHandler* handler, Tail text)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        std::shared_ptr<ROWOWScript> script = ROWOWSCRIPT->Compile(std::string(text), "GM");
        if (script == nullptr || script->Error.empty() == false)
        {
            handler->PSendSysMessage("Script error: {}", script != nullptr ? script->Error : "nothing compiled");
            return true;
        }
        ROWOWScriptContext context;
        ROWOW->SetupNpcRunContext(context, player, nullptr);
        ROWOWSCRIPT->Run(*script, context, true);
        if (context.Error.empty() == false)
            handler->PSendSysMessage("Script stopped: {}", context.Error);
        return true;
    }

    // @addfame, for testing
    static bool HandleROAddFameCommand(ChatHandler* handler, int32 fame)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        if (ROWOW->PCAddFame(player, fame) == false)
        {
            handler->SendErrorMessage("This job has no fame ranking."); // MW-DEV chunk RO-H1b (R3-PROOF F-1)
            return false;
        }
        return true;
    }

    static bool HandleROVendCommand(ChatHandler* handler, std::string items, Tail title)
    {
        // The shop setup's "Open shop" (clif_parse_OpenVending): "<cart slot>:<amount>:<price>,..." and the shop's title
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        std::vector<ROWOWVendingItem> vendingItems;
        for (std::string_view itemText : Acore::Tokenize(items, ',', false))
        {
            std::vector<std::string_view> fields = Acore::Tokenize(itemText, ':', false);
            if (fields.size() != 3)
                return false;
            ROWOWVendingItem vendingItem;
            vendingItem.CartSlot = uint16(strtoul(std::string(fields[0]).c_str(), nullptr, 10));
            vendingItem.Amount = uint32(strtoul(std::string(fields[1]).c_str(), nullptr, 10));
            vendingItem.Value = uint32(strtoul(std::string(fields[2]).c_str(), nullptr, 10));
            vendingItems.push_back(vendingItem);
        }
        std::string shopTitle(title);
        if (shopTitle.empty() == true)
            shopTitle = "Shop";
        ROWOW->VendingOpenVending(player, shopTitle, vendingItems);
        return true;
    }

    static bool HandleROVendCloseCommand(ChatHandler* handler)
    {
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->VendingCloseVending(player);
        return true;
    }

    static bool HandleROVendListCommand(ChatHandler* handler, Optional<uint32> vendorGUID)
    {
        // A shop's items for the shop window (clif_parse_VendingListReq): the target's, or a vendor by GUID
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        Player* vendor = vendorGUID.has_value() == true ? ObjectAccessor::GetPlayer(player->GetMap(), ObjectGuid::Create<HighGuid::Player>(*vendorGUID)) :
            handler->getSelectedPlayer();
        ROWOW->VendingVendingListReq(player, vendor);
        return true;
    }

    static bool HandleROVendBuyCommand(ChatHandler* handler, uint32 vendorGUID, uint32 vendingID, std::string purchases)
    {
        // The shop window's "Buy" (clif_parse_PurchaseReq2): the shop id its list came with, and "<index>:<amount>,..."
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        Player* vendor = ObjectAccessor::GetPlayer(player->GetMap(), ObjectGuid::Create<HighGuid::Player>(vendorGUID));
        std::vector<std::pair<uint16, uint32>> purchaseList;
        for (std::string_view purchaseText : Acore::Tokenize(purchases, ',', false))
        {
            std::vector<std::string_view> fields = Acore::Tokenize(purchaseText, ':', false);
            if (fields.size() != 2)
                return false;
            purchaseList.emplace_back(uint16(strtoul(std::string(fields[0]).c_str(), nullptr, 10)), uint32(strtoul(std::string(fields[1]).c_str(), nullptr, 10)));
        }
        ROWOW->VendingPurchaseReq(player, vendor, vendingID, purchaseList);
        return true;
    }

    static bool HandleROMemoCommand(ChatHandler* handler, Optional<int32> pos)
    {
        // /memo (clif_parse_memo): the spot as a Warp Portal memo point, the newest unless a slot (0-2) is given
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->PCMemo(player, pos.value_or(-1));
        return true;
    }

    static bool HandleROWarpCommand(ChatHandler* handler, uint32 skillID, std::string mapName)
    {
        // The warp point menu's pick (clif_parse_UseSkillMap): "Random", "cancel" or a map ID it listed
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->SkillCastendMap(player, uint16(skillID), mapName);
        return true;
    }

    static bool HandleROMakeArrowCommand(ChatHandler* handler, uint32 itemTemplateID)
    {
        // The Arrow Crafting list's pick, or the Elemental Converter list's (clif_parse_SelectArrow), by the item's template
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        auto itemIter = ROWOW->ItemsByItemTemplateID.find(itemTemplateID);
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        if (identity->MenuSkillID == ROWOW_SKILL_SA_CREATECON)
        {
            identity->MenuSkillID = 0; // clif_menuskill_clear
            identity->MenuSkillValue = 0;
            if (itemIter == ROWOW->ItemsByItemTemplateID.end() || ROWOW->SkillProduceMix(player, ROWOW_SKILL_SA_CREATECON, itemIter->second.ItemID, 0, 0, 0, 1, -1) == false)
                ROWOW->ClifSkillFail(player, ROWOW_SKILL_SA_CREATECON, ROWOW_USESKILL_FAIL_LEVEL);
            return true;
        }
        if (itemIter == ROWOW->ItemsByItemTemplateID.end() || ROWOW->SkillArrowCreate(player, itemIter->second.ItemID) == false)
            ROWOW->ClifSkillFail(player, ROWOW_SKILL_AC_MAKINGARROW, ROWOW_USESKILL_FAIL_LEVEL);
        return true;
    }

    static bool HandleROAutospellCommand(ChatHandler* handler, uint32 skillID)
    {
        // Hindsight's menu pick (clif_parse_AutoSpell)
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->SkillAutospell(player, uint16(skillID));
        return true;
    }

    static bool HandleROFeelCommand(ChatHandler* handler)
    {
        // The Star Gladiator confirming its place (clif_parse_FeelSaveOk), from the RO_Identity addon's ROWOWFEEL menu
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->ClifParseFeelSaveOk(player);
        return true;
    }

    static bool HandleROProduceCommand(ChatHandler* handler, uint32 itemTemplateID, Optional<uint32> slot1, Optional<uint32> slot2, Optional<uint32> slot3)
    {
        // The produce list's pick (clif_parse_ProduceMix): the item to make and, for a weapon, up to three additions (Star Crumbs, an element
        // stone), all by their item templates; 0 closes the list
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        auto getItemID = [](Optional<uint32> const& templateID)
        {
            auto itemIter = templateID.has_value() == true ? ROWOW->ItemsByItemTemplateID.find(*templateID) : ROWOW->ItemsByItemTemplateID.end();
            return itemIter != ROWOW->ItemsByItemTemplateID.end() ? itemIter->second.ItemID : 0;
        };
        ROWOW->ClifParseProduceMix(player, getItemID(itemTemplateID), getItemID(slot1), getItemID(slot2), getItemID(slot3));
        return true;
    }

    static bool HandleRORepairCommand(ChatHandler* handler, uint64 itemGUID)
    {
        // Weapon Repair's list pick (clif_parse_RepairItem), the item's GUID; 0 cancels
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->SkillRepairWeapon(player, ObjectGuid::LowType(itemGUID));
        return true;
    }

    static bool HandleROGuildStorageCommand(ChatHandler* handler)
    {
        // The bank window's Guild Storage button (RO_Identity): while a Kafra's storage is open, the guild's bank too (plan section 8 item 7),
        // with storage_guild_storageopen's answers (the @gstorage command's messages)
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        if (ROWOW->GetIdentity(player)->StorageFlag == 0)
        {
            handler->SendSysMessage("Talk to a Kafra to use the storage.");
            return true;
        }
        switch (ROWOW->StorageGuildStorageOpen(player))
        {
            case ROWOW_GSTORAGE_OPEN:
                break;
            case ROWOW_GSTORAGE_NO_GUILD:
                handler->SendSysMessage("You are not in a guild.");
                break;
            case ROWOW_GSTORAGE_NO_STORAGE:
                handler->SendSysMessage("Your guild hasn't bought a guild bank tab yet.");
                break;
            default:
                handler->SendSysMessage("The guild storage can't be opened.");
                break;
        }
        return true;
    }

    static bool HandleROWeaponRefineCommand(ChatHandler* handler, uint64 itemGUID)
    {
        // Upgrade Weapon's list pick (clif_parse_WeaponRefine), the item's GUID; 0 cancels
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        ROWOW->SkillWeaponRefine(player, ObjectGuid::LowType(itemGUID));
        return true;
    }

    static bool HandleROProduceRateCommand(ChatHandler* handler, uint32 itemID, Optional<uint32> runs, Optional<uint32> starCrumbs, Optional<uint32> stone)
    {
        // For comparing with the oracle's @oracleproduce: the player's chance to make an item (item_db Id) of its recipe's skill, with Star Crumbs
        // and an element stone (1-4: Flame Heart, Mystic Frozen, Rough Wind, Great Nature), over many tries of skill_produce_mix's rate (its random
        // part rolled each), without making anything
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false; // MW-DEV chunk RO-H1b fix batch (H1B-REVIEW S3): GetFormPlayer sent the line; no recipe line after it
        auto produceIter = std::find_if(ROWOW->ProduceDB.begin(), ROWOW->ProduceDB.end(), [itemID](ROWOWProduce const& produce) { return produce.NameID == itemID; });
        if (produceIter == ROWOW->ProduceDB.end())
        {
            handler->SendErrorMessage("No produce_db recipe makes {}.", itemID);
            return false;
        }
        int32 const stoneElements[5] = { ROWOW_ELEMENT_NEUTRAL, ROWOW_ELEMENT_FIRE, ROWOW_ELEMENT_WATER, ROWOW_ELEMENT_WIND, ROWOW_ELEMENT_EARTH };
        uint32 runCount = std::clamp<uint32>(runs.value_or(10000), 1, 1000000);
        int32 sc = int32(std::min<uint32>(starCrumbs.value_or(0), 3));
        int32 ele = stoneElements[std::min<uint32>(stone.value_or(0), 4)];
        uint32 made = 0;
        int64 totalMakePer = 0;
        for (uint32 run = 0; run < runCount; run++)
        {
            int32 makePer = ROWOW->SkillProduceMixRate(player, produceIter->RequireSkillID, itemID, sc, ele);
            totalMakePer += makePer;
            if (int32(urand(0, 9999)) < makePer)
                made++;
        }
        std::string line = fmt::format("produce nameid={} skill={} star_crumbs={} element={} runs={} made={} pct={:.2f} avg_make_per={:.1f}", itemID,
            produceIter->RequireSkillID, sc, ele, runCount, made, 100.0 * made / runCount, double(totalMakePer) / runCount);
        handler->SendSysMessage(line);
        LOG_INFO("module.ROWOW", ".ro producerate: {}", line);
        return true;
    }

    static bool HandleROBreakRateCommand(ChatHandler* handler, int32 rate)
    {
        // For seeing equipment break: sets equip_self_break_rate (the percent of a self-break chance that counts, 100 normally; at 20000 Over
        // Thrust's 0.1% a weapon hit is 20%).  A world-thread command, run between the maps' updates; the converter's value is back at restart
        ROWOW->BattleConfig.EquipSelfBreakRate = std::clamp(rate, 0, 1000000);
        handler->PSendSysMessage("equip_self_break_rate is now {}.", ROWOW->BattleConfig.EquipSelfBreakRate);
        return true;
    }

    static bool HandleROMobCommand(ChatHandler* handler, Optional<uint32> spawnID)
    {
        // What the selected RO monster (or the one of a spawn id, on the GM's map) is thinking: its modes, state, target and spawn line
        Creature* md = handler->getSelectedCreature();
        if (spawnID.has_value() == true && handler->GetSession() != nullptr)
        {
            auto creatures = handler->GetSession()->GetPlayer()->GetMap()->GetCreatureBySpawnIdStore().equal_range(*spawnID);
            md = creatures.first != creatures.second ? creatures.first->second : nullptr;
        }
        ROWOWStatus const* status = md != nullptr ? ROWOW->GetROStatus(md) : nullptr;
        if (status == nullptr)
        {
            handler->SendErrorMessage("Select an RO monster.");
            return false;
        }
        static char const* const stateNames[] = { "idle", "walk", "loot", "dead", "berserk", "angry", "rush", "follow" };
        ROWOWMobData* mob = ROWOW->GetMobData(md);
        Unit* target = ObjectAccessor::GetUnit(*md, mob->TargetID);
        int32 x = 0, y = 0;
        ROWOW->GetUnitCell(md, x, y);
        handler->PSendSysMessage("{} (mob {}) mode {:#x} range {} view {} chase {} state {} aggressive {} target {} victim {} walking {} combat {} hp {}/{} cell {},{}",
            md->GetName(), ROWOW->GetROMobID(md), status->Mode, status->Range, status->Range2, status->Range3, stateNames[mob->SkillState], mob->IsAggressive,
            target != nullptr ? target->GetName() : "none", md->GetVictim() != nullptr ? md->GetVictim()->GetName() : "none", mob->IsWalking, md->IsInCombat(),
            md->GetHealth(), md->GetMaxHealth(), x, y);
        if (Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr)
        {
            // What mob_ai_sub_hard_activesearch finds of the GM
            ROWOWMapGrid const* mapGrid = ROWOW->GetMapGrid(md->GetMapId());
            int32 px = 0, py = 0;
            ROWOW->GetUnitCell(player, px, py);
            std::vector<uint8> path;
            bool hasPath = mapGrid != nullptr && ROWOW->PathSearch(path, md->GetMap(), *mapGrid, x, y, px, py, ROWOW_CELL_CHKWALL);
            handler->PSendSysMessage("of you: distance {} valid {} skilluse {} target {} cantarget {} range {} path {} len {} near {} think in {}", ROWOW->DistanceBL(md, player), md->IsValidAttackTarget(player),
                ROWOW->StatusCheckSkillUse(md, player, 0, 0), ROWOW->BattleCheckTarget(md, player, ROWOW_BCT_ENEMY), ROWOW->MobCanTarget(md, player), ROWOW->BattleCheckRange(md, player, status->Range2),
                hasPath, path.size(), ROWOW->MobIsNearPC(md, mob), mob->ThinkTimer);
        }
        if (ROWOWCreatureSpawn const* spawn = ROWOW->GetCreatureSpawn(md))
            handler->PSendSysMessage("spawn id {} line {},{} span {},{} delay1 {} delay2 {} boss {} center {},{} last return {} ms of {}", md->GetSpawnId(), spawn->Line->X, spawn->Line->Y,
                spawn->Line->XS, spawn->Line->YS, spawn->Line->Delay1, spawn->Line->Delay2, spawn->Line->IsBoss, spawn->CenterX, spawn->CenterY, mob->LastSpawnDelay, mob->LastSpawnTime);
        return true;
    }

    static bool HandleROMobDumpCommand(ChatHandler* handler, std::string filePath)
    {
        // For comparing with the oracle's @oraclemobs
        handler->PSendSysMessage("{}", ROWOW->WriteMobDump(filePath) == true ? "written" : "can't write it");
        return true;
    }

    static bool HandleROMobsCommand(ChatHandler* handler, Optional<uint32> mobID)
    {
        // The RO monsters on the GM's map: those alive and dead in the map's creature store, of one monster or all.  A grid not loaded doesn't count
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        uint32 aliveCount = 0;
        uint32 deadCount = 0;
        std::map<uint32, uint32> aliveByMob;
        for (auto const& creatureByGUID : player->GetMap()->GetCreatureBySpawnIdStore())
        {
            Creature* md = creatureByGUID.second;
            uint32 id = ROWOW->GetROMobID(md);
            if (id == 0 || (mobID.has_value() == true && id != *mobID))
                continue;
            if (md->IsAlive() == true)
            {
                aliveCount++;
                aliveByMob[id]++;
            }
            else
                deadCount++;
        }
        std::string counts;
        for (auto const& countByMob : aliveByMob)
            counts += fmt::format(" {}:{}", countByMob.first, countByMob.second);
        handler->PSendSysMessage("RO monsters here: {} alive, {} dead;{}", aliveCount, deadCount, counts);
        return true;
    }

    static bool HandleROMobTraceCommand(ChatHandler* handler, std::string mode, Optional<std::string> filePath)
    {
        // `.ro mobtrace on`, `off`, `dump <file>`: counts each skill row monsters use, for sampling which of them run
        if (mode == "dump" && filePath.has_value() == true)
        {
            if (ROWOW->WriteMobSkillTrace(*filePath) == false)
                return false;
        }
        else
            ROWOW->SetMobSkillTrace(mode == "on");
        handler->PSendSysMessage("Monster skill trace: {}", mode);
        return true;
    }

    static bool HandleROFloorItemCommand(ChatHandler* handler, uint32 itemID, Optional<uint32> amount, Optional<uint32> isUnidentified)
    {
        // `.ro flooritem <item> [amount] [1: unidentified]`: an item on a cell around the player (map_addflooritem), free for all.  The item is RO's, or a
        // template of a ground item that isn't (a companion carrier)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        auto itemTemplateIDIter = ROWOW->ItemTemplateIDsByItemID.find(itemID);
        if (player == nullptr || (itemTemplateIDIter == ROWOW->ItemTemplateIDsByItemID.end() && ROWOW->GroundItemsByItemTemplateID.count(itemID) == 0))
            return false;
        ROWOWDropItem item;
        item.ItemTemplateID = itemTemplateIDIter != ROWOW->ItemTemplateIDsByItemID.end() ? itemTemplateIDIter->second : itemID;
        item.Amount = amount.value_or(1);
        item.IsIdentified = isUnidentified.value_or(0) == 0;
        int32 x = 0, y = 0;
        ROWOW->GetUnitCell(player, x, y);
        ObjectGuid guid = ROWOW->MapAddFloorItem(player->GetMap(), item, x, y, ObjectGuid::Empty, ObjectGuid::Empty, ObjectGuid::Empty, ROWOW_FLOORITEM_NO_DROP_CHECK, ROWOW_RO_DIRECTION_COUNT, false);
        handler->PSendSysMessage("Floor item: {}", guid.GetCounter());
        return guid.IsEmpty() == false;
    }

    static bool HandleROFloorTakeCommand(ChatHandler* handler)
    {
        // GM: pc_takeitem of the closest floor item, as a click on it, saying if it was had
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        ROWOWMapFloorItems const* floorItems = player != nullptr ? player->GetMap()->CustomData.Get<ROWOWMapFloorItems>("ROWOWMapFloorItems") : nullptr;
        if (floorItems == nullptr)
            return false;
        int32 x = 0, y = 0;
        ROWOW->GetUnitCell(player, x, y);
        ObjectGuid closest;
        int32 closestDistance = 0;
        for (auto const& floorItem : floorItems->ItemsByGUID)
        {
            int32 distance = std::max(std::abs(floorItem.second.X - x), std::abs(floorItem.second.Y - y));
            if (closest.IsEmpty() == true || distance < closestDistance)
            {
                closest = floorItem.first;
                closestDistance = distance;
            }
        }
        if (closest.IsEmpty() == true)
            return false;
        bool isHad = ROWOW->PCTakeItem(player, closest, false);
        handler->PSendSysMessage("floortake {} at distance {}", isHad == true ? "ok" : "refused", closestDistance);
        return true;
    }

    static bool HandleROFloorItemsCommand(ChatHandler* handler)
    {
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        ROWOW->WriteFloorItemList(handler, player->GetMap());
        return true;
    }

    static bool HandleROFloorFillCommand(ChatHandler* handler, uint32 count, Optional<uint32> range)
    {
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        handler->PSendSysMessage("Floor items added: {}", ROWOW->MapFloorItemFill(player, count, int32(range.value_or(20))));
        return true;
    }

    static bool HandleROFloorClearCommand(ChatHandler* handler)
    {
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        Map* map = player->GetMap();
        ROWOWMapFloorItems const* floorItems = map->CustomData.Get<ROWOWMapFloorItems>("ROWOWMapFloorItems");
        if (floorItems == nullptr)
            return true;
        std::vector<ObjectGuid> guids;
        for (auto const& floorItem : floorItems->ItemsByGUID)
            guids.push_back(floorItem.first);
        for (ObjectGuid const& guid : guids)
            ROWOW->MapClearFloorItem(map, guid);
        handler->PSendSysMessage("Floor items cleared: {}", guids.size());
        return true;
    }

    static bool HandleROMobDropDumpCommand(ChatHandler* handler, std::string filePath)
    {
        // `.ro mobdropdump <file>`: every monster's drops as the oracle's @oraclemobdrops writes them
        if (ROWOW->WriteMobDropDump(filePath) == false)
            return false;
        handler->PSendSysMessage("Wrote {}", filePath);
        return true;
    }

    static bool HandleROMobDropSampleCommand(ChatHandler* handler, uint32 mobID, uint32 kills, std::string filePath)
    {
        // `.ro mobdropsample <mob> <kills> <file>`: the rolls of that many kills by this player, nothing landing
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr || ROWOW->WriteMobDropSample(player, mobID, kills, filePath) == false)
            return false;
        handler->PSendSysMessage("Wrote {}", filePath);
        return true;
    }

    static bool HandleROMobHitCommand(ChatHandler* handler, Optional<uint32> isLong)
    {
        // What a normal attack that connects tells the selected RO monster (battle_damage's events), from any distance, melee or (1) long range
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        Creature* creature = handler->getSelectedCreature();
        if (player == nullptr || creature == nullptr || ROWOW->GetROMobID(creature) == 0)
            return false;
        ROWOW->MobBattleAttacked(player, creature, 1, 1, ROWOWMod::GetTick(), 0, true, ROWOW_BF_WEAPON | ROWOW_BF_NORMAL | (isLong.value_or(0) != 0 ? ROWOW_BF_LONG : ROWOW_BF_SHORT), 0);
        return true;
    }

    static bool HandleROMobWoundCommand(ChatHandler* handler, uint32 percent, Optional<uint32> range)
    {
        // Every RO monster within range cells of you down to percent of its HP and turned on you, for the HP conditions of monster skills, or at 0 the
        // temporary ones gone
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        int32 count = ROWOW->MapForEachInRange(player, int32(range.value_or(20)), [percent, player](Unit* bl)
        {
            Creature* md = bl->ToCreature();
            if (md == nullptr || md->IsAlive() == false || ROWOW->GetROMobID(md) == 0)
                return 0;
            if (percent == 0) // 0 clears the temporary ones instead
            {
                if (md->IsSummon() == true)
                    md->DespawnOrUnsummon();
                return md->IsSummon() == true ? 1 : 0;
            }
            md->SetHealth(std::max<uint32>(1, uint32(uint64(md->GetMaxHealth()) * percent / 100)));
            ROWOW->MobTarget(md, player);
            return 1;
        });
        handler->PSendSysMessage("{} monsters at {}%", count, percent);
        return true;
    }

    static bool HandleROMobSkillDumpCommand(ChatHandler* handler, std::string filePath)
    {
        // Every monster's skill rows as loaded, in the format of the oracle's @oraclemobskills
        if (ROWOW->WriteMobSkillDump(filePath) == false)
        {
            handler->SendErrorMessage("Can't write that file.");
            return false;
        }
        handler->PSendSysMessage("Wrote {}", filePath);
        return true;
    }

    static bool HandleROMobSkillImplCommand(ChatHandler* handler)
    {
        // The skills of the mob skill table that no skill class answers
        uint32 skillCount = 0;
        std::vector<std::string> skillNames = ROWOW->GetMobSkillsWithoutImpl(skillCount);
        handler->PSendSysMessage("{} skills in the mob skill table, {} with no skill class", skillCount, skillNames.size());
        for (std::string const& skillName : skillNames)
            handler->SendSysMessage(skillName);
        return true;
    }

    // The skill's id from its skill_db name or number, or 0
    static uint16 GetSkillIDByNameOrNumber(std::string const& skillName)
    {
        uint16 skillID = ROWOW->GetSkillIDByName(skillName);
        if (skillID == 0 && std::all_of(skillName.begin(), skillName.end(), ::isdigit) == true)
            skillID = uint16(strtoul(skillName.c_str(), nullptr, 10));
        return ROWOW->GetSkill(skillID) != nullptr ? skillID : uint16(0);
    }

    // The skill's end from md (skill_castend_id's dispatch, no spell, no checks) at the target, or at the target's spot for a ground skill, with the nth row
    // of md's skill list that has the skill as the row in use: what a monster's skill does past its WoW spell
    static void MobSkillDirect(Creature* md, Unit* target, uint16 skillID, uint16 skillLevel, uint32 rowNumber = 1)
    {
        ROWOWSkill const* skill = ROWOW->GetSkill(skillID);
        ROWOWMobData* mob = ROWOW->GetMobData(md);
        std::vector<ROWOWMobSkill> const* skills = ROWOW->GetMobSkills(ROWOW->GetROMobID(md));
        mob->SkillIdx = -1;
        for (size_t i = 0; skills != nullptr && i < skills->size() && rowNumber > 0; i++)
        {
            if ((*skills)[i].SkillID == skillID)
            {
                mob->SkillIdx = int32(i);
                rowNumber--;
            }
        }
        ROWOWMobSkill const* ms = ROWOW->GetMobSkillInUse(md);
        uint64 tick = ROWOWMod::GetTick();
        uint8 castType = ROWOW->SkillGetCastType(skillID);
        bool isSelf = (skill->Inf & ROWOW_INF_SELF_SKILL) != 0 || (ms != nullptr && ms->Target == ROWOW_MST_SELF);
        if (castType == ROWOW_CAST_GROUND)
        {
            int32 x = 0, y = 0;
            ROWOW->GetUnitCell(target, x, y);
            ROWOW->GetSkillUnitData(md)->SkillZ = target->GetPositionZ();
            ROWOW->SkillCastendPos2(md, x, y, skillID, skillLevel, tick, 0);
        }
        else if (castType == ROWOW_CAST_NODAMAGE)
            ROWOW->SkillCastendNoDamageID(md, isSelf == true ? md : target, skillID, skillLevel, tick, 0);
        else
            ROWOW->SkillCastendDamageID(md, target, skillID, skillLevel, tick, 0);
        if (md->IsAlive() == true)
            mob->SkillIdx = -1;
    }

    static bool HandleROMobSkillDirectCommand(ChatHandler* handler, std::string skillName, uint32 skillLevel, Optional<uint32> rowNumber)
    {
        // Has the selected RO monster use a skill at the player with no WoW spell, its level as a row gives it (the skill's nth row of its list in use, the
        // first by default): for the skills with no shell yet.  Prints what it left on both
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        Creature* creature = handler->getSelectedCreature();
        uint16 skillID = GetSkillIDByNameOrNumber(skillName);
        if (player == nullptr || creature == nullptr || ROWOW->GetROMobID(creature) == 0 || ROWOW->GetROStatus(creature) == nullptr || skillID == 0 || skillLevel == 0)
        {
            handler->SendErrorMessage("Select an RO monster and name an RO skill and level.");
            return false;
        }
        MobSkillDirect(creature, player, skillID, uint16(skillLevel), rowNumber.value_or(1));
        auto statuses = [](Unit const* unit)
        {
            std::string list;
            if (ROWOWStatusChange const* sc = ROWOW->GetStatusChange(unit))
                for (auto const& entry : sc->EntriesByType)
                    list += fmt::format("{},", entry.first);
            return list;
        };
        int32 x = 0, y = 0;
        ROWOW->GetUnitCell(creature, x, y);
        BattlePrint(handler, fmt::format("direct {} {}: {} (mob {}) hp {}/{} cell {},{} mode {:#x} slaves {} state {} sc [{}], player hp {}/{} sp {} sc [{}]", ROWOW->GetSkill(skillID)->Name, skillLevel,
            creature->GetName(), ROWOW->GetROMobID(creature), creature->GetHealth(), creature->GetMaxHealth(), x, y, ROWOW->GetROStatus(creature) != nullptr ? ROWOW->GetROStatus(creature)->Mode : 0,
            ROWOW->MobCountSlave(creature), uint32(ROWOW->GetMobData(creature)->SkillState), statuses(creature), player->GetHealth(), player->GetMaxHealth(), player->GetPower(POWER_RO_SP), statuses(player)));
        return true;
    }

    static bool HandleROMobSkillRunCommand(ChatHandler* handler, Optional<uint32> firstSkillID, Optional<uint32> lastSkillID)
    {
        // Every skill of the mob skill table (or those from first to last), at its first row's level, from a temporary monster of that row next to the player
        // at the player: the check that no skill class assumes a player.  What a skill does is left to the world (a level 1 character can die of it)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        ROWOWDataTable const* skillTable = ROWOW->GetDataTable("mod_rowow_db_mob_skill");
        if (player == nullptr || ROWOW->IsInROForm(player) == false || skillTable == nullptr)
        {
            handler->SendErrorMessage("In the Ragnarok Online world, with the mob skill table loaded.");
            return false;
        }
        int32 skillColumnIndex = skillTable->GetColumnIndex("SkillID");
        int32 levelColumnIndex = skillTable->GetColumnIndex("SkillLevel");
        int32 mobColumnIndex = skillTable->GetColumnIndex("MobID");
        std::map<uint16, size_t> firstRowBySkillID;
        for (size_t rowIndex = 0; rowIndex < skillTable->Rows.size(); rowIndex++)
            if (ROWOW->GetMobCreatureEntry(uint32(skillTable->GetInt(rowIndex, mobColumnIndex, 0))) != 0)
                firstRowBySkillID.emplace(uint16(skillTable->GetInt(rowIndex, skillColumnIndex, 0)), rowIndex);
        int32 x = 0, y = 0;
        ROWOW->GetUnitCell(player, x, y);
        uint32 ran = 0, noMonster = 0;
        for (auto const& firstRow : firstRowBySkillID)
        {
            if (firstRow.first < firstSkillID.value_or(0) || firstRow.first > lastSkillID.value_or(0xFFFF) || ROWOW->GetSkill(firstRow.first) == nullptr)
                continue;
            uint32 mobID = uint32(skillTable->GetInt(firstRow.second, mobColumnIndex, 0));
            uint16 level = uint16(std::clamp<int64>(skillTable->GetInt(firstRow.second, levelColumnIndex, 1), 1, ROWOW->BattleConfig.MobMaxSkillLevel));
            Creature* md = ROWOW->MobOnceSpawnSub(player, x, y, mobID, ROWOW_AI_NONE, 30000);
            if (md == nullptr)
            {
                noMonster++;
                continue;
            }
            LOG_INFO("module.ROWOW", ".ro mobskillrun: {} {} from {}", ROWOW->GetSkill(firstRow.first)->Name, level, mobID);
            MobSkillDirect(md, player, firstRow.first, level);
            ran++;
        }
        handler->PSendSysMessage("Ran {} skills, {} with no monster to spawn", ran, noMonster);
        return true;
    }

    static bool HandleROMobBattleCommand(ChatHandler* handler, uint32 swings, std::string skillName, uint32 skillLevel, Optional<int32> mflag)
    {
        // Works out the selected RO monster's skill on the player without dealing it, the level as a row gives it (past the skill's MaxLevel too), and prints
        // the totals of the rAthena oracle's @oraclemobdmg.  mflag is battle_calc_attack's flag (a split skill's targets)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        Creature* creature = handler->getSelectedCreature();
        uint16 skillID = GetSkillIDByNameOrNumber(skillName);
        if (player == nullptr || ROWOW->IsInROForm(player) == false || creature == nullptr || ROWOW->GetROStatus(creature) == nullptr || skillID == 0 || skillLevel == 0)
        {
            handler->SendErrorMessage("Select an RO monster, in the Ragnarok Online world, and name an RO skill and level.");
            return false;
        }
        ROWOWSkill const* skill = ROWOW->GetSkill(skillID);
        ROWOWStatus const& pc = *ROWOW->GetROStatus(player);
        ROWOWStatus const& mob = *ROWOW->GetROStatus(creature);
        BattlePrint(handler, fmt::format("pc_status maxhp={} maxsp={} hp={} sp={} def={} def2={} mdef={} mdef2={} flee={} flee2={} def_ele={} ele_lv={} race={} size={}", pc.MaxHP, pc.MaxSP,
            player->GetHealth(), player->GetPower(POWER_RO_SP), pc.Def, pc.Def2, pc.MDef, pc.MDef2, pc.Flee, pc.Flee2, pc.DefElement, pc.ElementLevel, pc.Race, pc.Size));
        BattlePrint(handler, fmt::format("mob_status str={} agi={} vit={} int={} dex={} luk={} maxhp={} watk={} watk2={} batk={} matk_min={} matk_max={} hit={} lv={}", mob.Stats[0], mob.Stats[1],
            mob.Stats[2], mob.Stats[3], mob.Stats[4], mob.Stats[5], mob.MaxHP, mob.WeaponAttack, mob.WeaponRefineAttack, mob.BaseAttack, mob.MagicAttackMin, mob.MagicAttackMax, mob.Hit, mob.Level));
        BattlePrint(handler, fmt::format("skill id={} lv={} type={} ele={}", skillID, skillLevel, skill->AttackType, ROWOWSkill::GetLevelValue(skill->Element, uint16(skillLevel))));
        if (skill->AttackType == 0)
            return true;
        RunBattleSwings(handler, "mobskill", std::clamp<uint32>(swings, 1, 1000000), creature, player, skill->AttackType, skillID, uint16(skillLevel), mflag.value_or(0));
        return true;
    }

    static bool HandleROMobCastCommand(ChatHandler* handler, std::string skillName, Optional<uint32> skillLevel)
    {
        // Has the selected RO monster cast a skill (its skill_db name or id) at the player, as its spell with its cast time (a ground skill at
        // the player's spot): for checking what meets a monster's skills (Magic Rod, Spell Breaker) until monsters use skills (R10)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        Creature* creature = handler->getSelectedCreature();
        uint16 skillID = ROWOW->GetSkillIDByName(skillName);
        if (skillID == 0 && std::all_of(skillName.begin(), skillName.end(), ::isdigit) == true)
            skillID = uint16(strtoul(skillName.c_str(), nullptr, 10));
        ROWOWSkill const* skill = ROWOW->GetSkill(skillID);
        if (player == nullptr || creature == nullptr || ROWOW->GetROStatus(creature) == nullptr || skill == nullptr)
        {
            handler->SendErrorMessage("Select an RO monster and name an RO skill.");
            return false;
        }
        uint16 level = uint16(std::clamp<uint32>(skillLevel.value_or(1), 1, skill->MaxLevel));
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(ROWOW->GetSkillSpellID(skillID, level));
        if (spellInfo == nullptr)
        {
            handler->SendErrorMessage("That skill level has no spell.");
            return false;
        }
        SpellCastTargets targets;
        if (ROWOW->SkillGetCastType(skillID) == ROWOW_CAST_GROUND)
            targets.SetDst(*player);
        else
            targets.SetUnitTarget((skill->Inf & ROWOW_INF_SELF_SKILL) != 0 ? static_cast<Unit*>(creature) : static_cast<Unit*>(player));
        SpellCastResult result = creature->CastSpell(targets, spellInfo, nullptr, TRIGGERED_NONE);
        handler->PSendSysMessage("{} casts {} {}: {}", creature->GetName(), skill->Name, level, uint32(result));
        return true;
    }

    static bool HandleROUnitsCommand(ChatHandler* handler)
    {
        // The ground skill unit groups on the player's map: skill, level, unit, live cells, time left, and the first live cell (its RO cell and
        // WoW position)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        ROWOWMapSkillUnits* mapUnits = player != nullptr ? ROWOW->GetMapSkillUnits(player->GetMap(), false) : nullptr;
        if (mapUnits == nullptr || mapUnits->GroupsByID.empty() == true)
        {
            handler->SendSysMessage("No ground skill units on this map.");
            return true;
        }
        uint64 tick = ROWOWMod::GetTick();
        for (auto const& groupByID : mapUnits->GroupsByID)
        {
            ROWOWSkillUnitGroup const& group = *groupByID.second;
            ROWOWSkill const* skill = ROWOW->GetSkill(group.SkillID);
            auto unitIter = std::find_if(group.Units.begin(), group.Units.end(), [](ROWOWSkillUnit const& unit) { return unit.IsAlive == true; });
            float x = 0, y = 0;
            if (unitIter != group.Units.end())
                ROWOW->GetCellWorldPosition(player->GetMapId(), unitIter->X, unitIter->Y, x, y);
            handler->PSendSysMessage("Group {}: {} {} unit {:#x}, {} of {} cells alive, {} ms left, val1 {} val2 {} val3 {}, cell {},{} at {:.2f} {:.2f} {:.2f}", group.GroupID,
                skill != nullptr ? skill->Name : "?", group.SkillLevel, group.UnitID, group.AliveCount, group.Units.size(), group.Limit - (int64(tick) - int64(group.Tick)),
                group.Val1, group.Val2, group.Val3, unitIter != group.Units.end() ? unitIter->X : 0, unitIter != group.Units.end() ? unitIter->Y : 0, x, y,
                unitIter != group.Units.end() ? unitIter->Z : 0.0f);
        }
        return true;
    }

    static bool HandleROSkillsCommand(ChatHandler* handler, Optional<uint32> classKey)
    {
        // The Skill window asks for the tree when it opens
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        // MW-DEV chunk 35-R1b (35R1b-PLAN 2.3): with a class key, the read-only tree of that seated Ragnarok class under ROWOWSKILLVIEW, in or out of the
        // form (the Progression screen's Ragnarok host asks it, after .ro sync's capability line); the player's own session only.  Its reply is the H line
        // (and the tree), never a chat error, except the module's off line (and H 5).  Bare: unchanged (the live tree, the form only)
        if (classKey.has_value() == true)
        {
            if (player == nullptr)
                return false;
            if (IsModuleOffRefused(handler) == true)
            {
                ROWOW->RequestROSkillView(player, *classKey); // Answers H 5 (nothing read)
                return false;
            }
            ROWOW->RequestROSkillView(player, *classKey);
            return true;
        }
        // MW-DEV chunk 31-B23 (B23-PLAN 8.2; closes 35-R1b's declared deviation): bare, the body's tree, the lent tree and ROWOWTREES, in or out of the
        // form while the body can be spent now; else the line (and the trees only for the active seat's made body: design check S6, OUTOFFORM H4)
        ROWOWIdentity* body = GetSpendableBodyOrRefuse(handler, player);
        if (body == nullptr)
            return false;
        ROWOW->SendSkillsToClient(player, *body, true);
        ROWOW->SendLentTreesToClient(player, *body, true);
        return true;
    }

    static bool HandleROSkillCommand(ChatHandler* handler, std::string skillName, uint32 level)
    {
        // Sets a skill's level directly, without skill points (rAthena's @skillid / a quest NPC's skill), 0 taking it away
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr || ROWOW->GetIdentity(player)->Exists == false)
        {
            handler->SendErrorMessage("No identity yet.");
            return false;
        }
        uint16 skillID = ROWOW->GetSkillIDByName(skillName);
        if (skillID == 0)
            skillID = uint16(strtoul(skillName.c_str(), nullptr, 10));
        ROWOWSkill const* skill = ROWOW->GetSkill(skillID);
        if (skill == nullptr)
        {
            handler->SendErrorMessage("There is no RO skill '{}'.", skillName);
            return false;
        }
        ROWOW->PCSkill(player, skillID, uint16(std::min<uint32>(level, skill->MaxLevel)));
        handler->PSendSysMessage("{} now has {} ({}) at level {}.", player->GetName(), skill->Description, skill->Name, std::min<uint32>(level, skill->MaxLevel));
        if (level > 0 && ROWOW->GetIdentity(player)->TreeSkillIDs.find(skillID) == ROWOW->GetIdentity(player)->TreeSkillIDs.end())
            handler->SendSysMessage("It isn't on this job's tree, or the skills it needs aren't learned (pc_calc_skilltree), so it stays off the spellbook.");
        return true;
    }

    static bool HandleROCardListCommand(ChatHandler* handler, uint32 bag, uint32 slot)
    {
        // A card used from the bags: the items it can go into (rAthena's clif_parse_UseCard)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOW->SendCardTargetsToClient(player, ROWOWMod::GetItemByClientPosition(player, bag, slot));
        return true;
    }

    static bool HandleROCompoundCommand(ChatHandler* handler, uint32 cardBag, uint32 cardSlot, uint32 bag, uint32 slot)
    {
        // The item picked from a card's list (rAthena's clif_parse_InsertCard)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        Item* card = ROWOWMod::GetItemByClientPosition(player, cardBag, cardSlot);
        Item* equipment = ROWOWMod::GetItemByClientPosition(player, bag, slot, true); // Worn or not
        if (card == nullptr || equipment == nullptr || ROWOW->InsertCardFreely(player, card, equipment) == false)
            handler->SendSysMessage("Compounding has failed."); // clif_insert_card's failure (msgstringtable 494)
        return true;
    }

    // MergedWorlds ro-card-slots (Nathan 2026-11-13): the RO Cards window's, cards in and out of the bags' RO items freely, worn or not
    static bool HandleROCardSlotsCommand(ChatHandler* handler, uint32 bag, uint32 slot)
    {
        // An item's card slots and the cards in the bags that fit it (ROWOWCARDSLOTS)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOW->SendCardSlotsToClient(player, ROWOWMod::GetItemByClientPosition(player, bag, slot, true)); // Worn or not
        return true;
    }

    static bool HandleROCardInsertCommand(ChatHandler* handler, uint32 cardBag, uint32 cardSlot, uint32 bag, uint32 slot)
    {
        // A card from the bags into the item's first free slot, then the item's slots again
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        Item* card = ROWOWMod::GetItemByClientPosition(player, cardBag, cardSlot);
        Item* equipment = ROWOWMod::GetItemByClientPosition(player, bag, slot, true); // Worn or not
        if (card == nullptr || equipment == nullptr || ROWOW->InsertCardFreely(player, card, equipment) == false)
            handler->SendSysMessage("Compounding has failed."); // clif_insert_card's failure (msgstringtable 494)
        ROWOW->SendCardSlotsToClient(player, equipment);
        return true;
    }

    static bool HandleROCardRemoveCommand(ChatHandler* handler, uint32 bag, uint32 slot, uint32 cardSlot)
    {
        // The card in one of the item's slots (from 1) out into the bags, then the item's slots again
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        Item* equipment = ROWOWMod::GetItemByClientPosition(player, bag, slot, true); // Worn or not
        if (equipment == nullptr || cardSlot < 1 || ROWOW->RemoveCardFreely(player, equipment, uint8(cardSlot - 1)) == false)
            handler->SendSysMessage("The card couldn't be removed.");
        ROWOW->SendCardSlotsToClient(player, equipment);
        return true;
    }

    static bool HandleROIdentifyCommand(ChatHandler* handler, uint32 bag, uint32 slot)
    {
        // The item picked from a Magnifier's list (rAthena's clif_parse_ItemIdentify)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        if (ROWOW->PCCantAct(player) == false) // A Magnifier is used up by this
            ROWOW->SkillIdentify(player, ROWOWMod::GetItemByClientPosition(player, bag, slot));
        return true;
    }

    // ".ro create <style> <color>" for the character's first identity; ".ro create" beside one in another save slot, whose head it has (a style and
    // color passed then are left aside: one head for every slot, Nathan 2026-11-09)
    static bool HandleROCreateCommand(ChatHandler* handler, Optional<uint32> style, Optional<uint32> color)
    {
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        if (ROWOW->CreateIdentity(player, style.value_or(0), color.value_or(0)) == false)
        {
            handler->SendErrorMessage("Your Ragnarok Online character can't be made right now."); // MW-DEV chunk RO-H1b (R3-PROOF F-1): the reply
            return false;
        }
        return true;
    }

    // Options > Interface > Ragnarok's job sprite (Nathan 2026-11-09): ".ro spritejob" asks for the list (the page, once the interface has loaded),
    // ".ro spritejob -1" shows the job of the save slot in use, ".ro spritejob <job ID>" a job the character's RO characters are or have been.  The
    // answer is the list and the choice, under the ROWOWSPRITE prefix
    static bool HandleROSpriteJobCommand(ChatHandler* handler, Optional<int32> jobID)
    {
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        if (jobID.has_value() == false)
        {
            ROWOW->SendSpriteJobsToClient(player);
            return true;
        }
        if (player->IsInCombat() == true)
        {
            handler->SendSysMessage("You can't change your job sprite while you are in combat.");
            ROWOW->SendSpriteJobsToClient(player); // The page shows what's kept again
            return true;
        }
        if (ROWOW->SetSpriteJob(player, *jobID) == false)
        {
            handler->SendSysMessage("None of your Ragnarok Online characters has been that job, or it has no sprite for your character.");
            ROWOW->SendSpriteJobsToClient(player); // The page shows what's kept again
            return true; // Answered above (false would add the command's usage lines)
        }
        return true;
    }

    // Options > Interface > Ragnarok's "Show Peco on Ground Mounts" (Nathan 2026-11-10): ".ro pecomount 1" shows a Peco rider's job sprite on its
    // Peco in a ground mount's place out of Midgard (the default), ".ro pecomount 0" shows the mount with the sprite sitting on it.  The answer is
    // the ROWOWSPRITE message, which carries the choice
    static bool HandleROPecoMountCommand(ChatHandler* handler, Optional<uint32> isEnabled)
    {
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        if (isEnabled.has_value() == false)
        {
            ROWOW->SendSpriteJobsToClient(player);
            return true;
        }
        if (player->IsInCombat() == true)
        {
            handler->SendSysMessage("You can't change your Peco mount look while you are in combat.");
            ROWOW->SendSpriteJobsToClient(player); // The page shows what's kept again
            return true;
        }
        if (ROWOW->SetPecoMountLook(player, *isEnabled != 0) == false)
        {
            handler->SendSysMessage("You have no Ragnarok Online character yet.");
            ROWOW->SendSpriteJobsToClient(player); // The page shows what's kept again
        }
        return true; // Answered above (false would add the command's usage lines)
    }

    // Options > Interface > Ragnarok's "Autoloot" (Nathan 2026-11-10): ".ro autoloot 1" puts a monster's drops the character has the loot priority on
    // straight into its bags when they fit, ".ro autoloot 0" (the default) leaves them on the ground.  The answer is the ROWOWSPRITE message, which
    // carries the choice
    static bool HandleROAutolootCommand(ChatHandler* handler, Optional<uint32> isEnabled)
    {
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        if (isEnabled.has_value() == false)
        {
            ROWOW->SendSpriteJobsToClient(player);
            return true;
        }
        if (ROWOW->SetAutoloot(player, *isEnabled != 0) == false)
        {
            handler->SendSysMessage("You have no Ragnarok Online character yet.");
            ROWOW->SendSpriteJobsToClient(player); // The page shows what's kept again
        }
        return true; // Answered above (false would add the command's usage lines)
    }

    // Options > Interface > Ragnarok's "HP Regen Type" (Nathan 2026-11-17): ".ro hpregen 0" (the default) Warcraft's, 1% of the max HP every 2 seconds
    // out of combat (2% sitting), ".ro hpregen 1" RO's natural regen.  The answer is the ROWOWSPRITE message, which carries the choice
    static bool HandleROHPRegenCommand(ChatHandler* handler, Optional<uint32> regenType)
    {
        return HandleRORegenOption(handler, regenType.has_value() == true ? Optional<bool>(*regenType == 0) : Optional<bool>(), Optional<bool>());
    }

    // ... "Enable WoW-like 5-second rule SP regen": ".ro spregen 1" (the default) on, ".ro spregen 0" off
    static bool HandleROSPRegenCommand(ChatHandler* handler, Optional<uint32> isEnabled)
    {
        return HandleRORegenOption(handler, Optional<bool>(), isEnabled.has_value() == true ? Optional<bool>(*isEnabled != 0) : Optional<bool>());
    }

    // MW-DEV4 chunk 18.16: GM .ro looksnapshot [$player], the Midgard look snapshot of a character (the target, or yourself), decoded: online, the bytes
    // built now (when it is in a Midgard session) and the last ones this session wrote; online or not, the stored row (a blocking read), for the rig
    static bool HandleROLookSnapshotCommand(ChatHandler* handler, Optional<PlayerIdentifier> target)
    {
        if (IsModuleOffRefused(handler) == true)
            return false;
        if (!target)
            target = PlayerIdentifier::FromTargetOrSelf(handler);
        if (!target)
        {
            handler->SendErrorMessage("No such character (name one, or target a player).");
            return false;
        }
        handler->PSendSysMessage("Midgard look snapshot of {} ({}):", target->GetName(), target->GetGUID().GetCounter());
        std::vector<uint8> stored = ROWOW->ReadStoredLookSnapshot(target->GetGUID().GetCounter());
        if (Player* player = target->GetConnectedPlayer())
        {
            bool const isMidgardSession = ROWOW->IsInROForm(player) == true && ROWOW->IsROMap(player->GetMapId()) == true;
            std::vector<uint8> current;
            std::string reason;
            if (isMidgardSession == false)
                handler->SendSysMessage(" now: not in a Midgard session (nothing is written)");
            else if (ROWOW->BuildLookSnapshot(player, current, reason) == false)
                handler->PSendSysMessage(" now: none ({})", reason);
            else
            {
                handler->SendSysMessage(" now:");
                for (std::string const& line : ROWOWMod::DescribeLookSnapshot(current))
                    handler->SendSysMessage(line);
            }
            std::vector<uint8> const lastWritten = ROWOW->GetLastWrittenLookSnapshot(player);
            handler->PSendSysMessage(" last written this session: {}", lastWritten.empty() == true ? "none" : (lastWritten == stored ? "the stored row" : "differs from the stored row (its write may still be queued)"));
        }
        if (stored.empty() == true)
            handler->SendSysMessage(" stored: no row");
        else
        {
            handler->SendSysMessage(" stored:");
            for (std::string const& line : ROWOWMod::DescribeLookSnapshot(stored))
                handler->SendSysMessage(line);
        }
        return true;
    }

    static bool HandleRORegenOption(ChatHandler* handler, Optional<bool> isWarcraftHPRegen, Optional<bool> isFiveSecondRuleSPRegen)
    {
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        if (isWarcraftHPRegen.has_value() == false && isFiveSecondRuleSPRegen.has_value() == false)
        {
            ROWOW->SendSpriteJobsToClient(player);
            return true;
        }
        if (ROWOW->SetRegenOptions(player, isWarcraftHPRegen, isFiveSecondRuleSPRegen) == false)
        {
            handler->SendSysMessage("You have no Ragnarok Online character yet.");
            ROWOW->SendSpriteJobsToClient(player); // The page shows what's kept again
        }
        return true; // Answered above (false would add the command's usage lines)
    }

    static bool HandleROEnterCommand(ChatHandler* handler)
    {
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        ROWOW->StartWorldTravel(player);
        return true;
    }

    // Optional content (ROWOW_Content.cpp): .ro content [on|off|auto] [player or account] treats an account's client as having Ragnarok Online's
    // content or not (to test both with one client folder), or as its client says; .ro content [player or account] says how it stands
    static bool HandleROContentCommand(ChatHandler* handler, Optional<std::string> modeText, Optional<std::string> nameText)
    {
        return ROWOW->HandleContentCommand(handler, modeText.value_or(""), nameText.value_or(""));
    }

    // MW-DEV chunk W3a: .ro carried list <character name or guid> | check (ROWOW_CarriedSetCut.cpp)
    static bool HandleROCarriedListCommand(ChatHandler* handler, std::string characterText)
    {
        if (ROWOW->IsEnabled == false)
            return false;
        return ROWOW->HandleCarriedListCommand(handler, characterText);
    }

    static bool HandleROCarriedCheckCommand(ChatHandler* handler)
    {
        if (ROWOW->IsEnabled == false)
            return false;
        return ROWOW->HandleCarriedCheckCommand(handler);
    }

    // MW-DEV4 O-295 (2) (T749; O295-FEASIBILITY.md 6 a): .ro pendingmail <character name> mails an offline character's waiting carried-set items so a
    // .pdump keeps them (ROWOW_CarriedSetCut.cpp HandlePendingMailCommand; it answers the module being off itself)
    static bool HandleROPendingMailCommand(ChatHandler* handler, std::string characterName)
    {
        return ROWOW->HandlePendingMailCommand(handler, characterName);
    }

    // MW-DEV4 chunk R8b-5 (D763): .ro wornmigrate <name|all> [dry] [from guid] (fix 1, review S-2: `all dry` is paged from a guid)
    static bool HandleROWornMigrateCommand(ChatHandler* handler, std::string target, Optional<std::string> mode, Optional<uint32> fromGuid)
    {
        return ROWOW->HandleWornMigrateCommand(handler, target, mode.has_value() == true ? *mode : std::string(), fromGuid.has_value() == true ? *fromGuid : 0);
    }

    static bool HandleROHairCommand(ChatHandler* handler, uint32 style, uint32 color)
    {
        // Options > Video > Ragnarok (the RO_Identity addon): the identity's hair style and color, as a stylist sets them (R9.1)
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        if (ROWOW->SetIdentityHair(player, style, color) == false)
        {
            handler->SendErrorMessage("There's no RO hair style {} in color {}.", style, color);
            ROWOW->SendHairToClient(player);
            return false;
        }
        return true;
    }

    static bool HandleROApproachPathCommand(ChatHandler* handler, std::string guidText)
    {
        // The client's Walk Into Range (Options > Interface > Ragnarok, MergedWorlds ro-approach): RO's path to beside the target (a unit's GUID, hex),
        // sent back under the ROWOWPATH prefix as "<GUID>\t<x>,<y>;<x>,<y>;..." (the corners, WoW X,Y), with no corners when RO can't walk there
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        if (player == nullptr)
            return false;
        uint64 rawGuid = std::strtoull(guidText.c_str(), nullptr, 16);
        Unit* target = rawGuid != 0 ? ObjectAccessor::GetUnit(*player, ObjectGuid(rawGuid)) : nullptr;
        std::vector<std::pair<float, float>> corners;
        if (target != nullptr && target->IsInWorld() == true && player->IsWithinDistInMap(target, 80.0f) == true &&
            ROWOW->GetApproachPath(player, target, corners) == false)
            corners.clear();
        // At most 10 corners, to keep within an addon message (the client asks again from the last one when the target isn't in range by then)
        std::string text = fmt::format("ROWOWPATH\t{}\t", guidText.substr(0, 20));
        for (size_t i = 0; i < corners.size() && i < 10; i++)
            text += fmt::format("{}{:.1f},{:.1f}", i == 0 ? "" : ";", corners[i].first, corners[i].second);
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_ADDON, nullptr, nullptr, text);
        player->SendDirectMessage(&data);
        return true;
    }

    static bool HandleROStatUpCommand(ChatHandler* handler, std::string statName, Optional<uint32> amount)
    {
        // The Status window's + buttons: raises a stat of the player's own identity, paying its status points (rAthena's pc_statusup)
        static char const* const statNames[ROWOW_STAT_COUNT] = { "str", "agi", "vit", "int", "dex", "luk" };
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        // MW-DEV chunk R7a2 (O-281, default per O-091/O-140; T575): out of the form too, while ROWOW.StatusPointsAnywhere is on, for the body in use only
        // when CanRaiseROStatusNow (else one line, and the status again when there is one to send).  The switch off, or the module off: R7a's refusal
        // exactly (IsFormPlayerOrRefuse).  Read from memory (CustomData.Get): never GetIdentity's lazy load
        if (player != nullptr && ROWOW->IsEnabled == true && ROWOW->ConfigIsStatusPointsAnywhere == true && ROWOW->IsInROForm(player) == false)
        {
            ROWOWIdentity const* identity = player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity");
            if (identity == nullptr || ROWOW->CanRaiseROStatusNow(player, *identity) == false)
            {
                // MW-DEV chunk R7a2 fix batch (R7a2-REVIEW N2): no Ragnarok character in use (identity 0) keeps R7a's own line; every other refusal the
                // generic one (B23's wording)
                if (IsEmptyIdentityInUse(player) == true)
                    SendEmptyIdentityRefusal(handler, player);
                else
                    handler->SendErrorMessage("Your Ragnarok status can't be changed right now.");
                ROWOW->SendROStatusToClient(player, true); // (Nothing when not sendable; a request: a refusal spam is one compute a second)
                return false;
            }
        }
        else if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        for (char& curChar : statName)
            curChar = char(tolower((unsigned char)curChar));
        for (uint8 statIndex = 0; statIndex < ROWOW_STAT_COUNT; statIndex++)
        {
            if (statName != statNames[statIndex])
                continue;
            // Raised: PCStatusUp's RefreshROForm sends the one ROWOWSTATUS (out of the form: R7a's A1, memory only, no unit change).  Refused: the window
            // shows the values again (MW-DEV chunk R7a2: as a request, so a refused spam out of the form is one compute a second)
            if (ROWOW->PCStatusUp(player, statIndex, int32(std::min<uint32>(amount.value_or(1), ROWOW_STAT_MAX_RAISE))) == false)
                ROWOW->SendROStatusToClient(player, true);
            return true;
        }
        handler->SendErrorMessage("Raise which stat: str, agi, vit, int, dex or luk?");
        return false;
    }

    // MW-DEV4 30-M5 (Lane RO; 30M5-PLAN 5): GM .ro meta, the Meta vector as mod-rowow reads it, in exact numbers for the rig (no sampling).  Memory
    // only; every line also goes to the server log.  "with" is the live number, "without" the same functions again with every mod-rowow Meta read at 0
    // on this thread (ROWOWMod::MetaReadsOffScope; the status's without pass is put back at once); a subcommand's "without" (and the status's
    // amotion_no8) is factor-only: just the one stat it names at 0, so a held 51-56 is on both sides.  The subject is the selected player (or you):
    //   .ro meta                       per read id total:read:live (read: what mod-rowow reads, 0 out of the form), the stats, ASPD, max HP and SP, the
    //                                  regen amounts and the Meta tick's, run speed, the followers' max HP and the last follower attack (17)
    //   .ro meta cast <skill> <lv>     cast time: skill_castfix + unit_skilluse_id2's switch (not skill_castfix_sc: no Suffragium used up), x 9
    //   .ro meta delay <skill> <lv>    after-cast delay (skill_delayfix) and the per-skill cooldown, x 46
    //   .ro meta heal <skill> <lv>     skill_calc_heal on the subject, x 5 (and Heal's damage to the undead, unchanged)
    // With an RO unit selected, the subject is you (the GM's own player) and the selection the other side:
    //   .ro meta crit                  the selection's normal attack on you: is_attack_critical's final chance (per mille) with and without your 42
    //   .ro meta sc <status> [ms]      your 45 against the selection's <status> (per 10000; a friendly, an unavoidable and your own: 0), and your 47 on
    //                                  the duration of <status> you start on the selection (default 10000 ms; LOADED: unchanged)
    static bool HandleROMetaCommand(ChatHandler* handler, Tail args)
    {
        std::vector<std::string_view> words = Acore::Tokenize(args, ' ', false);
        std::string what = words.empty() == true ? std::string() : std::string(words[0]);
        std::transform(what.begin(), what.end(), what.begin(), [](unsigned char c) { return char(tolower(c)); });
        bool const isSelectionOther = what == "crit" || what == "sc";
        Player* self = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        Player* player = isSelectionOther == true ? self : handler->getSelectedPlayerOrSelf();
        ROWOWIdentity* identity = player != nullptr ? player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") : nullptr;
        if (identity == nullptr || identity->IsLoaded == false)
        {
            handler->SendErrorMessage("rometa: no RO identity in memory for that player.");
            return false;
        }
        std::string const name = player->GetName();
        auto say = [handler](std::string const& line)
        {
            handler->SendSysMessage(line);
            LOG_INFO("module.ROWOW", ".ro meta: {}", line);
        };
        auto skillArgs = [&](uint16& skillID, uint16& level) -> bool
        {
            if (words.size() < 3)
                return false;
            std::string const skillName(words[1]);
            skillID = ROWOW->GetSkillIDByName(skillName);
            if (skillID == 0 && std::all_of(skillName.begin(), skillName.end(), ::isdigit) == true)
                skillID = uint16(strtoul(skillName.c_str(), nullptr, 10));
            level = uint16(std::clamp<unsigned long>(strtoul(std::string(words[2]).c_str(), nullptr, 10), 1, 20));
            return ROWOW->GetSkill(skillID) != nullptr;
        };

        if (what == "cast" || what == "delay" || what == "heal" || what == "range")
        {
            uint16 skillID = 0;
            uint16 level = 1;
            if (skillArgs(skillID, level) == false)
            {
                handler->SendErrorMessage("rometa: .ro meta {} <skill name or id> <level>", what);
                return false;
            }
            if (what == "range")
            {
                // MW-DEV4 36-X10 (28 Battlemage): the server's range in cells, with and without 28 read
                int32 const rangeWithout = ROWOW->SkillGetRange2(player, skillID, level, true);
                int32 const rangeWith = ROWOW->MetaMechRange(player, skillID, level, rangeWithout); // (the cast check's reach, UnitSkillUse)
                say(fmt::format("rometa {} range skill={} lv={} with={} without={} total28={}", name, skillID, level, rangeWith, rangeWithout,
                    ROWOW->MetaTotal(player, MW_META_STAT_CLOSE_QUARTERS_CASTING)));
            }
            else if (what == "cast")
            {
                int32 const base = ROWOW->UnitSkillCastTimeFix(player, player, skillID, level, ROWOW->SkillCastFix(player, skillID, level));
                Unit* other = handler->getSelectedUnit();
                if (other == player || other == nullptr)
                    if (ROWOWHomunData* hd = ROWOW->GetHomunculus(player))
                        other = ROWOW->GetFollowerCreature(player, *hd);
                say(fmt::format("rometa {} cast skill={} lv={} base={} with={} without={} total9={} other={} other_with={}", name, skillID, level, base,
                    ROWOW->MetaCastTime(player, base), base, ROWOW->MetaTotal(player, MW_META_STAT_CAST_TIME_PCT),
                    other != nullptr ? other->GetName() : std::string("-"), other != nullptr ? ROWOW->MetaCastTime(other, base) : base));
            }
            else if (what == "delay")
            {
                int32 const delayWith = ROWOW->SkillDelayFix(player, skillID, level);
                int32 const cooldownWith = ROWOW->PCSkillCooldown(player, skillID, level);
                int32 delayWithout = 0;
                int32 cooldownWithout = 0;
                {
                    ROWOWMod::MetaReadsOffScope off(MW_META_STAT_ABILITY_COOLDOWN_PCT);
                    delayWithout = ROWOW->SkillDelayFix(player, skillID, level);
                    cooldownWithout = ROWOW->PCSkillCooldown(player, skillID, level);
                }
                say(fmt::format("rometa {} delay skill={} lv={} delay_with={} delay_without={} cooldown_with={} cooldown_without={} total46={}", name, skillID,
                    level, delayWith, delayWithout, cooldownWith, cooldownWithout, ROWOW->MetaTotal(player, MW_META_STAT_ABILITY_COOLDOWN_PCT)));
            }
            else
            {
                int32 const healWith = ROWOW->SkillCalcHeal(player, player, skillID, level, true);
                int32 const undeadWith = ROWOW->SkillCalcHeal(player, player, skillID, level, false);
                int32 healWithout = 0;
                int32 undeadWithout = 0;
                {
                    ROWOWMod::MetaReadsOffScope off(MW_META_STAT_HEALING_DONE_PCT);
                    healWithout = ROWOW->SkillCalcHeal(player, player, skillID, level, true);
                    undeadWithout = ROWOW->SkillCalcHeal(player, player, skillID, level, false);
                }
                say(fmt::format("rometa {} heal skill={} lv={} heal_with={} heal_without={} undead_with={} undead_without={} total5={}", name, skillID, level,
                    healWith, healWithout, undeadWith, undeadWithout, ROWOW->MetaTotal(player, MW_META_STAT_HEALING_DONE_PCT)));
            }
            return true;
        }

        if (isSelectionOther == true)
        {
            Unit* other = handler->getSelectedUnit();
            if (other == nullptr || other == player || ROWOW->IsROCombatant(other) == false || ROWOW->IsInROForm(player) == false)
            {
                handler->SendErrorMessage("rometa: select another RO unit, yourself in the RO form.");
                return false;
            }
            if (what == "crit")
            {
                int32 const with = ROWOW->MetaCritChancePreview(other, player);
                int32 without = 0;
                {
                    ROWOWMod::MetaReadsOffScope off(MW_META_STAT_CRIT_CHANCE_TAKEN_PTS);
                    without = ROWOW->MetaCritChancePreview(other, player);
                }
                ROWOWStatus const* ostatus = ROWOW->GetROStatus(other);
                say(fmt::format("rometa {} crit attacker={} attacker_cri={} cri_with={} cri_without={} term42={} total42={}", name, other->GetName(),
                    ostatus != nullptr ? ostatus->Critical : 0, with, without, ROWOW->MetaCritTakenTerm(player),
                    ROWOW->MetaTotal(player, MW_META_STAT_CRIT_CHANCE_TAKEN_PTS)));
                return true;
            }
            int32 const type = words.size() >= 2 ? GetStatusTypeByName(std::string(words[1])) : -1;
            ROWOWStatusChangeDB const* scdb = type >= 0 ? ROWOW->GetStatusChangeDB(type) : nullptr;
            if (scdb == nullptr)
            {
                handler->SendErrorMessage("rometa: .ro meta sc <status> [ms]");
                return false;
            }
            int64 const ms = words.size() >= 3 ? std::max<int64>(1, strtoll(std::string(words[2]).c_str(), nullptr, 10)) : 10000;
            int64 durationWithout = ms;
            {
                ROWOWMod::MetaReadsOffScope off(MW_META_STAT_TARGETED_EFFECT_DURATION_PCT);
                durationWithout = ROWOW->MetaTargetedDuration(player, other, ms, ROWOW_SCSTART_NONE);
            }
            say(fmt::format("rometa {} sc status={} type={} debuff={} enemy={} resist_hostile={} resist_noavoid={} resist_self={} total45={} duration_base={} "
                "duration_with={} duration_without={} duration_loaded={} total47={}", name, scdb->Name, type, scdb->Flag[ROWOW_SCF_DEBUFF] == true ? 1 : 0,
                ROWOW->BattleCheckTarget(other, player, ROWOW_BCT_ENEMY) > 0 ? 1 : 0, ROWOW->MetaDebuffResistChance(other, player, type, ROWOW_SCSTART_NONE),
                ROWOW->MetaDebuffResistChance(other, player, type, ROWOW_SCSTART_NOAVOID), ROWOW->MetaDebuffResistChance(player, player, type, ROWOW_SCSTART_NONE),
                ROWOW->MetaTotal(player, MW_META_STAT_DEBUFF_RESIST_PTS), ms, ROWOW->MetaTargetedDuration(player, other, ms, ROWOW_SCSTART_NONE), durationWithout,
                ROWOW->MetaTargetedDuration(player, other, ms, ROWOW_SCSTART_LOADED), ROWOW->MetaTotal(player, MW_META_STAT_TARGETED_EFFECT_DURATION_PCT)));
            return true;
        }
        if (what.empty() == false)
        {
            handler->SendErrorMessage("rometa: .ro meta [cast|delay|heal|range <skill> <level> | crit | sc <status> [ms]]");
            return false;
        }

        // The vector: per id the core's total (36-X10: the mechanic keystones 20 to 31 among them), what mod-rowow reads (0 out of the form) and whether the engine playing now has it in its world set
        static uint8 const ids[] = { 3, 4, 5, 7, 8, 9, 10, 11, 12, 17, 20, 22, 25, 26, 28, 29, 31, 35, 36, 40, 41, 42, 43, 45, 46, 47, 48, 49, 51, 52, 53, 54, 55, 56 };
        std::string vector;
        for (uint8 id : ids)
            vector += fmt::format(" {}:{}:{}:{}", id, player->GetMetaBonus(MWMetaStat(id)), ROWOW->MetaTotal(player, MWMetaStat(id)),
                player->IsMetaStatLiveHere(id) == true ? 1 : 0);
        say(fmt::format("rometa {} vector form={} formworld={} refreshes={} (id:total:read:live){}", name, identity->IsInForm == true ? 1 : 0,
            uint32(player->GetGameFormWorld()), identity->MetaBonusRefreshes, vector));

        // The status without Meta: CalculateIdentityStatus again with every read at 0, then the live status put back as it was
        ROWOWStatus const withBase = identity->BaseStatus;
        ROWOWStatus const withStatus = identity->Status;
        ROWOWStatus offStatus = withStatus;
        int32 amotionNo8 = withStatus.AttackMotion;
        if (identity->IsInForm == true)
        {
            {
                ROWOWMod::MetaReadsOffScope off;
                ROWOW->CalculateIdentityStatus(player, *identity);
                offStatus = identity->Status;
            }
            {
                ROWOWMod::MetaReadsOffScope off(MW_META_STAT_ATTACK_SPEED_PCT);
                ROWOW->CalculateIdentityStatus(player, *identity);
                amotionNo8 = identity->Status.AttackMotion;
            }
            identity->BaseStatus = withBase;
            identity->Status = withStatus;
        }
        auto six = [](auto const& values)
        {
            return fmt::format("{},{},{},{},{},{}", values[0], values[1], values[2], values[3], values[4], values[5]);
        };
        int32 bonus[ROWOW_STAT_COUNT] = { };
        int32 meta[ROWOW_STAT_COUNT] = { };
        for (uint8 statIndex = 0; statIndex < ROWOW_STAT_COUNT; statIndex++)
        {
            bonus[statIndex] = withStatus.Stats[statIndex] - int32(identity->Stats[statIndex]);
            meta[statIndex] = ROWOW->MetaStatBonus(player, *identity, statIndex);
        }
        std::string raiseCosts;
        for (uint8 statIndex = 0; statIndex < ROWOW_STAT_COUNT; statIndex++)
            raiseCosts += fmt::format("{}{}", statIndex == 0 ? "" : ",", ROWOW->PCNeedStatusPoint(*identity, statIndex, 1));
        say(fmt::format("rometa {} stats base={} with={} without={} bonus={} meta={} raisecost={}", name, six(identity->Stats), six(withStatus.Stats),
            six(offStatus.Stats), six(bonus), six(meta), raiseCosts));
        say(fmt::format("rometa {} aspd amotion_with={} amotion_without={} amotion_no8={} adelay_with={} adelay_without={} attacktime={} aspd_with={} "
            "aspd_without={} cri_with={} cri_without={} hit_with={} hit_without={} flee_with={} flee_without={} total8={}", name, withStatus.AttackMotion,
            offStatus.AttackMotion, amotionNo8, withStatus.AttackDelay, offStatus.AttackDelay, player->GetAttackTime(BASE_ATTACK),
            (2000 - withStatus.AttackMotion) / 10, (2000 - offStatus.AttackMotion) / 10, withStatus.Critical, offStatus.Critical, withStatus.Hit,
            offStatus.Hit, withStatus.Flee, offStatus.Flee, ROWOW->MetaTotal(player, MW_META_STAT_ATTACK_SPEED_PCT)));
        say(fmt::format("rometa {} hpsp maxhp_ro={} maxhp_unit={} maxhp_without={} maxsp_ro={} maxsp_unit={} maxsp_without={} formmaxsp={} regenhp_with={} "
            "regenhp_without={} regensp_with={} regensp_without={} skillregensp_with={} skillregensp_without={} matk_with={}-{} matk_without={}-{} run_rate={}",
            name, withStatus.MaxHP, player->GetMaxHealth(), offStatus.MaxHP, withStatus.MaxSP, player->GetMaxPower(POWER_RO_SP), offStatus.MaxSP,
            ROWOW->FormMaxSP(player, withStatus), withStatus.RegenHP, offStatus.RegenHP, withStatus.RegenSP, offStatus.RegenSP, withStatus.SkillRegenSP,
            offStatus.SkillRegenSP, withStatus.MagicAttackMin, withStatus.MagicAttackMax, offStatus.MagicAttackMin, offStatus.MagicAttackMax,
            player->GetSpeedRate(MOVE_RUN)));
        float const hpTotal = ROWOW->MetaTotal(player, MW_META_STAT_HEALTH_REGEN_PCT);
        float const spTotal = ROWOW->MetaTotal(player, MW_META_STAT_POWER_REGEN_PCT);
        say(fmt::format("rometa {} regen hp_per_s={:.4f} sp_per_s={:.4f} hp_given={} sp_given={} hp_carry={:.4f} sp_carry={:.4f} timer={} flag={} hp={}/{} sp={}/{}",
            name, double(player->GetMaxHealth()) * double(std::max(0.f, hpTotal)) / 100.0,
            double(player->GetMaxPower(POWER_RO_SP)) * double(std::max(0.f, spTotal)) / 500.0, identity->MetaRegenHPGiven, identity->MetaRegenSPGiven,
            identity->MetaRegenHPCarry, identity->MetaRegenSPCarry, identity->MetaRegenTimer, uint32(withStatus.RegenFlag), player->GetHealth(),
            player->GetMaxHealth(), player->GetPower(POWER_RO_SP), player->GetMaxPower(POWER_RO_SP)));
        std::string followers;
        for (ROWOWFollower const* fd : { static_cast<ROWOWFollower const*>(ROWOW->GetHomunculus(player)), static_cast<ROWOWFollower const*>(ROWOW->GetMercenary(player)) })
        {
            Creature* md = fd != nullptr ? ROWOW->GetFollowerCreature(player, *fd) : nullptr;
            ROWOWStatus const* fstatus = md != nullptr ? ROWOW->GetROStatus(md) : nullptr;
            if (fstatus == nullptr)
                continue;
            followers += fmt::format(" {}:maxhp_unit={},maxhp_ro={},maxhp_expect={},hp={},create={}", fd->FollowerType == ROWOW_BL_HOM ? "hom" : "mer",
                md->GetMaxHealth(), fstatus->MaxHP, ROWOW->FollowerMetaMaxHP(md, fstatus->MaxHP), md->GetHealth(), md->GetCreateHealth());
        }
        say(fmt::format("rometa {} followers{} lastpet pre={} post={} type={} attacks={} total17={} total48={}", name, followers.empty() == true ? " none" : followers,
            identity->MetaLastPetDamagePre, identity->MetaLastPetDamagePost, identity->MetaLastPetFollowerType, identity->MetaPetAttacks,
            ROWOW->MetaTotal(player, MW_META_STAT_PET_DAMAGE_PCT), ROWOW->MetaTotal(player, MW_META_STAT_PET_MAX_HEALTH_PCT)));
        say(fmt::format("rometa {} restore pre={} post={} count={} total40={}", name, identity->MetaLastSPRestorePre, identity->MetaLastSPRestorePost,
            identity->MetaSPRestores, ROWOW->MetaTotal(player, MW_META_STAT_RESTORATION_POWER_PCT)));
        return true;
    }

    static bool HandleROInfoCommand(ChatHandler* handler)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr)
            return false;
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        if (identity->Exists == false)
        {
            handler->PSendSysMessage("{} has no Ragnarok Online identity yet.", player->GetName());
            return true;
        }
        ROWOWJob const* job = ROWOW->GetJob(identity->JobID);
        handler->PSendSysMessage("{}: {} ({}) base {} ({} exp), job {} ({} exp), {} status points, {} skill points, STR {} AGI {} VIT {} INT {} DEX {} LUK {}, {} zeny, {}",
            player->GetName(), job != nullptr ? ROWOW->GetJobDisplayName(identity->JobID) : "?", identity->JobID, identity->BaseLevel, identity->BaseExp, identity->JobLevel, identity->JobExp,
            identity->StatusPoints, identity->SkillPoints, identity->Stats[0], identity->Stats[1], identity->Stats[2], identity->Stats[3], identity->Stats[4],
            identity->Stats[5], identity->IsInForm == true ? player->GetMoney() : identity->Zeny, identity->IsInForm == true ? "in the form" : "not in the form");
        // MW-DEV4 Meta step 1 (Lane RO): the Meta progress of the identity's class record, through the core's own path (the world handler's override)
        if (MWClassRecordRow const* row = identity->ClassID != 0 ? player->GetClassRecord(MW_WORLD_MIDGARD, identity->ClassID) : nullptr)
        {
            uint16 num = 0;
            uint16 den = 0;
            sMWMetaMgr->GetMetaProgressFor(player, *row, num, den);
            handler->PSendSysMessage("Meta progress of class {}: {} / {} base level-ups, {} points", identity->ClassID, num, den, sMWMetaMgr->PointsFor(num, den));
        }
        handler->PSendSysMessage("Bank {}", player->GetSession()->IsPlayerBanker() == true ? "in reach" : "out of reach");
        int32 x = 0, y = 0;
        ROWOW->GetUnitCell(player, x, y);
        int32 mapX = x, mapY = y;
        std::string mapName = ROWOW->GetMapNameAt(player->GetMapId(), mapX, mapY);
        if (mapX != x || mapY != y)
            handler->PSendSysMessage("RO map {} cell {},{} (stitched map {} cell {},{})", mapName, mapX, mapY, player->GetMapId(), x, y);
        else
            handler->PSendSysMessage("RO map {} cell {},{}", mapName.empty() == false ? mapName : std::string("-"), x, y);
        return true;
    }

    static bool HandleROGoCommand(ChatHandler* handler, std::string mapName, int32 x, int32 y)
    {
        // For testing: the warp command's teleport (an RO map name, rAthena's aliases too, and an RO cell), on the selected player (or yourself)
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr || ROWOW->GetMapIDByMapName(mapName) == 0)
        {
            handler->SendErrorMessage("No converted RO map '{}'.", mapName);
            return false;
        }
        ROWOWPosition destination;
        int32 mapX = x, mapY = y;
        uint32 mapID = ROWOW->ResolveMapCell(mapName, mapX, mapY);
        if (ROWOW->GetCellPosition(mapID, mapX, mapY, destination) == true)
        {
            if (mapX != x || mapY != y)
                handler->PSendSysMessage("To {} cell {},{}: {} cell {},{} (height {:.1f}).", mapName, x, y, ROWOW->MapNamesByMapID.count(mapID) != 0 ?
                    ROWOW->MapNamesByMapID.at(mapID) : std::string("?"), mapX, mapY, destination.Z);
            else
                handler->PSendSysMessage("To {} cell {},{} (height {:.1f}).", mapName, x, y, destination.Z);
        }
        ROWOW->WarpPlayerToCell(player, mapName, x, y);
        return true;
    }

    static bool HandleROFormCommand(ChatHandler* handler, std::string mode)
    {
        // For testing only: the RO world turns the form on and off by itself
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr)
            return false;
        if (mode == "on")
        {
            player->CustomData.GetDefault<ROWOWGMFormOffHold>("ROWOWGMFormOffHold")->IsSet = false; // MW-DEV4 (T831)
            // MW-DEV stage 10 chunk 10.2: only on a Ragnarok map, where the form stays (off one the arrival's safety net ended it at once, before the
            // client answered the form's action bar, and the character's saved bar was deleted: TODO T152 e); the core refuses it there too
            if (ROWOW->IsROMap(player->GetMapId()) == false)
            {
                handler->SendErrorMessage("The Ragnarok Online form can be turned on only on a Ragnarok map.");
                return false;
            }
            ROWOW->EnterROForm(player);
            if (ROWOW->IsInROForm(player) == false)
            {
                handler->SendErrorMessage("The Ragnarok Online form did not start (another world's form is on, or a transfer is under way).");
                return false;
            }
        }
        else if (mode == "off")
        {
            // MW-DEV4 (T831): held off on this map, or the core's game-form layer turns it straight back on (WantsGameForm)
            ROWOWGMFormOffHold* hold = player->CustomData.GetDefault<ROWOWGMFormOffHold>("ROWOWGMFormOffHold");
            hold->IsSet = true;
            hold->MapID = player->GetMapId();
            ROWOW->LeaveROForm(player);
        }
        else
            return false;
        return true;
    }

    // MW-DEV chunk 31-B23 (B23-PLAN 11): GM .ro lent info, the lent part of the selected player (or your own): its line, its learned skills, the levels
    // in both trees and its flags.  Memory only
    static bool HandleROLentInfoCommand(ChatHandler* handler)
    {
        if (IsModuleOffRefused(handler) == true)
            return false;
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr)
            return false;
        std::vector<std::string> lines;
        ROWOW->AddLentInfoLines(player, lines, true);
        for (std::string const& line : lines)
            handler->SendSysMessage(line);
        return true;
    }

    // MW-DEV chunk 31-B23 (B23-PLAN 9, 11; C10): GM .ro lent exp <base> <job>, exp credited to the selected player's (or your own) lent part, as 37-E6
    // does (GainLentExp, uncapped: no half-level cap), in or out of the form.  For proofs
    static bool HandleROLentExpCommand(ChatHandler* handler, uint32 baseExp, uint32 jobExp)
    {
        if (IsModuleOffRefused(handler) == true)
            return false;
        Player* player = handler->getSelectedPlayerOrSelf();
        ROWOWIdentity const* body = player != nullptr ? player->CustomData.Get<ROWOWIdentity>("ROWOWIdentity") : nullptr;
        ObjectGuid::LowType const lentID = body != nullptr && body->Lent != nullptr ? body->Lent->IdentityID : 0;
        if (lentID == 0)
        {
            handler->SendErrorMessage("{} has no lent Ragnarok Online character.", player != nullptr ? player->GetName() : std::string("?"));
            return false;
        }
        ROWOWLentExpResult const result = ROWOW->GainLentExp(player, lentID, baseExp, jobExp);
        handler->PSendSysMessage("Lent identity {}: {} base and {} job exp {}.", lentID, baseExp, jobExp, result == ROWOW_LENT_EXP_CREDITED ? "credited" :
            (result == ROWOW_LENT_EXP_HELD ? "held (detached or not made: nothing written)" : "not loaded"));
        return true;
    }

    static bool HandleROIdentityResetCommand(ChatHandler* handler)
    {
        // MW-DEV chunk W3b phase B (Nathan O-162: "identity reset shouldn't delete the player's bags or items, just reset progress"; O-223..O-227;
        // PHASEB-PLAN 15): resets the identity's PROGRESS (its row: job, levels, exp, stats, points, positions, fame; its hotbar, skills, NPC and quest
        // state, statuses, warp memos, return tether, homunculus and mercenary), so the next entry into the RO world makes a level 1 Novice (at once,
        // when in the RO world now).  Anything that is an item or holds one stays: its class's bags and items (class inventory rows, untouched: no W2
        // call), a set still waiting for adoption (pending rows), the put away record, the marker, the worn set (put away until the new one is made,
        // then back on: what a Novice can't wear comes off to the bags, else by mail), its legacy worn rows, the cart, the pet (its egg), the zeny and
        // the family.  The new identity gets no start items (O-226).  Its class stays linked and may stay seated (no "take its class out" refusal: D5
        // is never needed, 15.3)
        if (ROWOW->IsEnabled == false) // MW-DEV W3a (review S1): with the module off no identity is loaded as the gates see it
            return false;
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr || player->IsBeingTeleportedFar() == true)
            return false;
        // MW-DEV chunk R3 (R3-PLAN P18; research 15e 5.1, K1): never the empty identity: nothing of it exists, and its rows and world equipment set would be
        // keyed by 0 (DestroyWorldEquipmentSet below)
        if (ROWOW->GetIdentity(player)->IdentityID == 0)
        {
            handler->SendSysMessage("No Ragnarok Online character is in use.");
            handler->SetSentErrorMessage(true); // The refusal is the reply: no "USAGE" lines (R3-REBASE-CHECK N1, as W3b's two refusals below)
            return false;
        }
        bool wasInForm = ROWOW->IsInROForm(player);
        // Asked before anything changes (the form is left below).  MW-DEV chunk W3b phase B (15.2, I-8): EVERY identity the cut has not marked is refused.
        // The new identity is told from a new one by its kept marker (MakeNewIdentity: IsCarriedSetCut with no row), so an uncut one would come back as
        // a new one (start items, an empty cart), and an uncut state 1 identity's own set is its put away rows, which a marked new identity would make a
        // dead record.  Reachable only when the start's cut skipped the character (a rollover window) or with no cut tables at all
        ROWOWIdentity const* resetIdentity = ROWOW->GetIdentity(player);
        if (resetIdentity->Exists == false && resetIdentity->IsCarriedSetCut == false)
        {
            handler->SendSysMessage("This identity is not made yet: there is nothing to reset.");
            handler->SetSentErrorMessage(true); // The refusal is the reply: no "USAGE" lines (W3b-PHASEB-PROOF-W2a finding)
            return false;
        }
        if (resetIdentity->IsCarriedSetCut == false)
        {
            handler->SendSysMessage("This identity waits for the next start's carried-set cut. Reset it after that.");
            handler->SetSentErrorMessage(true); // The refusal is the reply: no "USAGE" lines (W3b-PHASEB-PROOF-W2a finding)
            return false;
        }
        // MW-DEV chunk W3b phase B (delta 1): a start store still waiting goes by mail before the identity object is made again
        if (ROWOW->GetIdentity(player)->IsStartStorePending == true)
            ROWOW->MailStartStoreItems(player, *ROWOW->GetIdentity(player), "the identity was reset first");
        // Out of the form, on an RO map too (put back on there, the new identity would take the form's values for the character's own), so the
        // character's own values are back on it
        ROWOW->GetIdentity(player)->IsLeavingForReset = true;
        ROWOW->LeaveROForm(player);
        // One transaction saves the character as it is now, then deletes the identity's progress rows (DeleteIdentityProgressRows).  It's queued (a save
        // can't be committed directly), so the new identity isn't read from the database, where the old rows may still be: it starts as a new one does,
        // with the account's variables as the old one had them.  MW-DEV chunk W3b phase B fix batch (review N4): the save in it writes the character's
        // items and carried rows as any save does; its own statements touch no item, bag or class row, so it needs no row lock and no waited commit
        // (an ordinary save).  A failed commit leaves the old progress rows: the new identity's first save writes over them, and deletes the old
        // script variables, homunculus and mercenary rows first (IsResetCleanupPending, review S2)
        // Only the identity in use is reset (MW-DEV chunk R3: no save slot any more; R3-REBASE-CHECK N3): the new identity takes its place, with what the
        // character's identities share (the zeny, the head, the job history, which keeps the reset one's jobs, and the job sprite picked)
        ROWOWIdentity* oldIdentity = ROWOW->GetIdentity(player);
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        player->SaveToDB(trans, false, false);
        ROWOW->DeleteIdentityProgressRows(oldIdentity->IdentityID, trans);
        // Before the new identity's save, which is queued after it.  MW-DEV chunk 31-B23 (B23-PLAN 5.6; design check N2): the save above wrote the body's
        // lent part (the hook), which dies with the body below: its ID is counted (CountedCommit, the same queue and order), so a view read of it waits for
        // this commit.  The lent identity's rows stay (only the body is reset); the session update reads the part again for the new body
        ObjectGuid::LowType const lentID = oldIdentity->Lent != nullptr && oldIdentity->Lent->Exists == true ? oldIdentity->Lent->IdentityID : 0;
        ROWOW->CountedCommit(player, trans, { lentID }, "HandleROIdentityResetCommand");
        ROWOWScriptVariables accountVariables = oldIdentity->AccountVariables;
        bool const isAccountDeleted = oldIdentity->IsAccountDeleted; // MW-DEV chunk RO-H1b fix batch (H1B-REVIEW Q1): kept with the account's variables
        ObjectGuid::LowType identityID = oldIdentity->IdentityID;
        uint32 zeny = oldIdentity->Zeny;
        bool isZenyShared = oldIdentity->IsZenyShared;
        uint8 hairStyle = oldIdentity->HairStyle;
        uint8 hairColor = oldIdentity->HairColor;
        bool isHairShared = oldIdentity->IsHairShared;
        std::set<uint16> jobHistoryJobIDs = oldIdentity->JobHistoryJobIDs;
        int32 spriteJobID = oldIdentity->SpriteJobID;
        bool isPecoMountLookEnabled = oldIdentity->IsPecoMountLookEnabled;
        bool isAutolootEnabled = oldIdentity->IsAutolootEnabled;
        bool isWarcraftHPRegen = oldIdentity->IsWarcraftHPRegen;
        bool isFiveSecondRuleSPRegen = oldIdentity->IsFiveSecondRuleSPRegen;
        // MW-DEV chunk W3a (review M1 b, S8): the ID is used again and its marker stays, so the new identity is cut too, and its saves write the record's
        // carried_set back
        bool isCarriedSetCut = oldIdentity->IsCarriedSetCut;
        uint8 recordedCarriedSet = oldIdentity->RecordedCarriedSet;
        // MW-DEV chunk W3b phase B (O-162, 15.2): the cart's items and the legacy worn rows (items still waiting to be worn) go with the new object
        std::array<ROWOWCartItem, ROWOW_MAX_CART> cartItems = oldIdentity->CartItems;
        int32 cartNum = oldIdentity->CartNum;
        // The cart in memory is the cart only when it was read (a made identity) or kept by an earlier reset in this session; a reset of one not made
        // again yet after a relog has none in memory, so its creation reads the kept rows (else an empty copy would be saved over them)
        bool isCartInMemory = oldIdentity->Exists == true || oldIdentity->IsCartKeptByReset == true;
        std::map<uint32, ObjectGuid::LowType> legacyEquipmentRows = oldIdentity->LegacyEquipmentRows;
        // MW-DEV chunk R2 (R2-PLAN A14): the reset identity's summary goes (not made now), by its ID, in a save slot or not (a Ragnarok class's identity in
        // use may be in no save slot); its next put away writes it again (UpdateIdentitySummary)
        ROWOW->GetIdentitySummaries(player)->ByID.erase(identityID);
        player->CustomData.Erase("ROWOWIdentity");
        ROWOWIdentity* identity = player->CustomData.GetDefault<ROWOWIdentity>("ROWOWIdentity");
        identity->IsLoaded = true;
        identity->AreRowsLoaded = true; // MW-DEV chunk R1 batch 2 (N4): a new identity, its rows deleted: nothing to read (it starts as a new one does)
        identity->CharacterGUID = player->GetGUID().GetCounter();
        identity->IdentityID = identityID;
        identity->ClassID = ROWOW->GetIdentityClassID(player, identityID); // MW-DEV 10.3: a linked identity stays linked (its record keeps its level until the new one reports)
        identity->Zeny = zeny;
        identity->IsZenyShared = isZenyShared;
        player->MarkCurrenciesChanged(); // MW-DEV 77: the identity remade (Midgard's currency row)
        player->MarkSpellOwnersChanged(); // MW-DEV 75e: its old skills are not listed any more
        identity->HairStyle = hairStyle;
        identity->HairColor = hairColor;
        identity->IsHairShared = isHairShared;
        identity->JobHistoryJobIDs = jobHistoryJobIDs;
        identity->SpriteJobID = spriteJobID;
        identity->IsPecoMountLookEnabled = isPecoMountLookEnabled;
        identity->IsAutolootEnabled = isAutolootEnabled;
        identity->IsWarcraftHPRegen = isWarcraftHPRegen;
        identity->IsFiveSecondRuleSPRegen = isFiveSecondRuleSPRegen;
        identity->IsCarriedSetCut = isCarriedSetCut;
        identity->RecordedCarriedSet = recordedCarriedSet;
        identity->AccountVariables = accountVariables;
        identity->IsAccountDeleted = isAccountDeleted;
        identity->CartItems = cartItems;
        identity->CartNum = cartNum;
        identity->IsCartKeptByReset = isCartInMemory; // MakeNewIdentity: true, the cart in memory is the cart (no read, no rewrite); false, it reads the rows
        identity->LegacyEquipmentRows = legacyEquipmentRows;
        // The kept worn set: with the identity not made it is put away under its key (ActivateIdentityEquipment), so memory and the set agree until the
        // new one is made, which puts it back on (GiveNewIdentityStartItems)
        ROWOW->ActivateIdentityEquipment(player, *identity);
        if (wasInForm == true)
            ROWOW->EnterROForm(player);
        if (ROWOWClassLinks* links = ROWOW->GetClassLinksInMemory(player)) // MW-DEV chunk 31-B23 (B23-PLAN 5.6): the lent part back at the session update
        {
            links->IsLentSelectPending = true;
            links->LentRetryTick = 0; // Fix batch (B23-REVIEW-SERVER N2): due at once, as the override's (no wait left from an earlier deferral)
        }
        ROWOW->SendLentTreesToClient(player, *identity, true); // (The part went with the old body: an empty lent tree, ROWOWTREES lent 0)
        ROWOW->SendSpriteJobsToClient(player); // With no identity left in any slot, the options page's job sprite is off
        ROWOW->MarkROProgression(player); // MW-DEV chunk 35-R1b (M6): the reset identity's row (not made: count 0) and its summary gone
        ROWOW->MarkClassBook(player); // MW-DEV 68b (PLAN-68b S1): an identity reset
        LOG_INFO("module.ROWOW", "{} ({}): Ragnarok identity {} reset (progress only, O-162): its bags, items, worn set, cart ({} slots used) and family are kept",
            player->GetName(), player->GetGUID().GetCounter(), identityID, cartNum);
        handler->PSendSysMessage("Reset {}'s Ragnarok Online identity (its progress; its bags and items stay).", player->GetName());
        return true;
    }

    // MW-DEV chunk R1 (research 15e 4.4; ROWOW_ClassHandler.cpp): .ro placement list | run | link <identity> <class> | unlink <class> | swap <class> <identity>,
    // on the selected player or yourself (online).  The world thread while the maps are idle (a chat command)
    static bool HandleROPlacementListCommand(ChatHandler* handler)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr || ROWOW->IsEnabled == false)
            return false;
        std::vector<std::string> lines;
        ROWOW->ListIdentityPlacement(player, lines);
        for (std::string const& line : lines)
            handler->SendSysMessage(line);
        return true;
    }

    static bool HandleROPlacementRunCommand(ChatHandler* handler)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr || ROWOW->IsEnabled == false || handler->GetSession() == nullptr)
            return false;
        // The same guards as a change of the identity in use (the form, Midgard, combat, a trade, travel, an NPC run)
        if (char const* blockedText = ROWOW->GetIdentityChangeBlockedText(player, *ROWOW->GetIdentity(player)))
        {
            handler->SendErrorMessage(blockedText);
            return false;
        }
        // MW-DEV chunk R1's fix batch (R1-REVIEW S3): the core refuses a class record between the switch's two commits
        if (player->IsClassSwitchPending() == true)
        {
            handler->SendErrorMessage("A class switch is under way: try again once it has ended.");
            return false;
        }
        if (ROWOW->GetClassLinks(player)->IsIdentitySelectPending == true)
        {
            handler->SendErrorMessage("The identity in use is about to change (a class switch just ended): try again in a moment.");
            return false;
        }
        std::vector<std::string> lines = ROWOW->RunIdentityPlacement(player, handler->GetSession()->GetAccountId());
        handler->PSendSysMessage("Placement of {}'s Ragnarok identities ({} lines; a row changes only when its outcome, class or reason did):", player->GetName(), lines.size());
        for (std::string const& line : lines)
            handler->SendSysMessage(line);
        return true;
    }

    static bool HandleROPlacementLinkCommand(ChatHandler* handler, uint32 identityID, uint16 classID)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr || ROWOW->IsEnabled == false || handler->GetSession() == nullptr)
            return false;
        std::string reply;
        bool isDone = ROWOW->LinkIdentityPlacementByGM(player, identityID, classID, handler->GetSession()->GetAccountId(), reply);
        if (isDone == false)
        {
            handler->SendErrorMessage(reply, false);
            return false;
        }
        handler->SendSysMessage(reply);
        return true;
    }

    static bool HandleROPlacementUnlinkCommand(ChatHandler* handler, uint16 classID)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr || ROWOW->IsEnabled == false || handler->GetSession() == nullptr)
            return false;
        std::string reply;
        bool isDone = ROWOW->UnlinkIdentityPlacementByGM(player, classID, handler->GetSession()->GetAccountId(), reply);
        if (isDone == false)
        {
            handler->SendErrorMessage(reply, false);
            return false;
        }
        handler->SendSysMessage(reply);
        return true;
    }

    static bool HandleROPlacementSwapCommand(ChatHandler* handler, uint16 classID, uint32 identityID)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr || ROWOW->IsEnabled == false || handler->GetSession() == nullptr)
            return false;
        std::string reply;
        bool isDone = ROWOW->SwapIdentityPlacementByGM(player, classID, identityID, handler->GetSession()->GetAccountId(), reply);
        if (isDone == false)
        {
            handler->SendErrorMessage(reply, false);
            return false;
        }
        handler->SendSysMessage(reply);
        return true;
    }

    static bool HandleROJobCommand(ChatHandler* handler, uint16 jobID)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr)
            return false;
        ROWOWJob const* job = ROWOW->GetJob(jobID);
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        if (job == nullptr || identity->Exists == false)
        {
            handler->SendErrorMessage("No such job, or no identity yet.");
            return false;
        }
        // A job change, as rAthena's @job makes it (job level 1, the skills and skill points kept).  MW-DEV stage 10 chunk 10.3: a GM's change is not held
        // to a linked identity's job line (logged by PCJobChange)
        ROWOW->PCJobChange(player, jobID, true);
        std::string const jobName = ROWOW->GetJobDisplayName(jobID);
        bool const vowel = !jobName.empty() && std::string("AEIOUaeiou").find(jobName[0]) != std::string::npos;
        handler->PSendSysMessage("{} is now {} {}.", player->GetName(), vowel ? "an" : "a", jobName);
        return true;
    }

    static bool HandleROLevelCommand(ChatHandler* handler, uint32 baseLevel, Optional<uint32> jobLevel)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr)
            return false;
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        ROWOWJob const* job = ROWOW->GetJob(identity->JobID);
        if (job == nullptr || identity->Exists == false)
        {
            handler->SendErrorMessage("No identity yet.");
            return false;
        }
        // The status points go with the base level (statpoint.yml's totals), and a skill point with each job level, as rAthena's level
        // commands give and take them
        uint32 newBaseLevel = std::max<uint32>(1, std::min(baseLevel, job->MaxBaseLevel));
        auto oldPointsIter = ROWOW->StatusPointsByBaseLevel.find(identity->BaseLevel);
        auto newPointsIter = ROWOW->StatusPointsByBaseLevel.find(newBaseLevel);
        int64 statusPointChange = int64(newPointsIter != ROWOW->StatusPointsByBaseLevel.end() ? newPointsIter->second : 0) -
            int64(oldPointsIter != ROWOW->StatusPointsByBaseLevel.end() ? oldPointsIter->second : 0);
        identity->StatusPoints = uint32(std::max<int64>(0, int64(identity->StatusPoints) + statusPointChange));
        identity->BaseLevel = newBaseLevel;
        identity->BaseExp = 0;
        if (jobLevel.has_value() == true)
        {
            uint32 newJobLevel = std::max<uint32>(1, std::min(*jobLevel, job->MaxJobLevel));
            identity->SkillPoints = uint32(std::max<int64>(0, int64(identity->SkillPoints) + int64(newJobLevel) - int64(identity->JobLevel)));
            identity->JobLevel = newJobLevel;
            identity->JobExp = 0;
        }
        ROWOW->RefreshROForm(player);
        ROWOW->GrantMidgardAchievements(player);
        ROWOW->ReportClassProgress(player, *identity, true); // MW-DEV stage 10 chunk 10.3: a linked identity's level is its Ragnarok class record's (MW-DEV4 F1: a GM's level, down too)
        if (player->IsGameMaster() == true && (identity->BaseLevel >= ROWOW_ACHIEVEMENT_MIDGARD_PATHFINDER_BASE_LEVEL ||
            ROWOW->IsMidgardWorldwalkerJob(identity->JobID, identity->JobLevel) == true))
            handler->SendSysMessage("In GM mode no Midgard achievement is earned: they come as soon as GM mode is off (.gm off).");
        handler->PSendSysMessage("{} is now base level {} and job level {}.", player->GetName(), identity->BaseLevel, identity->JobLevel);
        return true;
    }

    static bool HandleROExpInfoCommand(ChatHandler* handler)
    {
        // What the rAthena oracle's @oracleexp prints, and the party's sharing (exp: 1 Even Share; item: ROWOW_PARTY_ITEM_*), for comparing what a kill gave
        Player* player = handler->getSelectedPlayerOrSelf();
        if (IsFormPlayerOrRefuse(handler, player) == false) // MW-DEV chunk RO-H1b (R3-PROOF F-1): the refusal is the reply
            return false;
        ROWOWIdentity const* identity = ROWOW->GetIdentity(player);
        handler->PSendSysMessage("expinfo {} base {} job {} blvl {} jlvl {} party {} exp {} item {} spheres {}", player->GetName(), identity->BaseExp, identity->JobExp, identity->BaseLevel, identity->JobLevel,
            player->GetGroup() != nullptr ? 1 : 0, ROWOW->IsPartyExpShared(player->GetGroup()) == true ? 1 : 0, uint32(ROWOW->GetPartyItemShare(player->GetGroup())), ROWOW->PCGetSpiritBall(player));
        return true;
    }

    static bool HandleROExpCommand(ChatHandler* handler, uint32 baseExp, Optional<uint32> jobExp)
    {
        // Gives exp as a kill would (pc_gainexp), levelling up as it goes
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr || ROWOW->IsInROForm(player) == false)
        {
            handler->SendErrorMessage("Only in the Ragnarok Online world.");
            return false;
        }
        ROWOW->PCGainExp(player, baseExp, jobExp.value_or(0));
        return true;
    }

    static bool HandleROStatsCommand(ChatHandler* handler, uint32 str, uint32 agi, uint32 vit, uint32 int_, uint32 dex, uint32 luk)
    {
        // Sets the six base stats directly, without paying status points (for comparing with the rAthena oracle's @oraclechar)
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr || ROWOW->GetIdentity(player)->Exists == false)
        {
            handler->SendErrorMessage("No identity yet.");
            return false;
        }
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        uint32 const stats[ROWOW_STAT_COUNT] = { str, agi, vit, int_, dex, luk };
        for (uint8 statIndex = 0; statIndex < ROWOW_STAT_COUNT; statIndex++)
            identity->Stats[statIndex] = std::max<uint32>(1, std::min<uint32>(stats[statIndex], uint32(ROWOW->PCMaxParameter(*identity))));
        if (identity->IsInForm == true)
            ROWOW->RefreshROForm(player);
        else
        {
            ROWOW->CalculateIdentityStatus(player, *identity); // (What is printed below, sendable or not)
            ROWOW->SendROStatusToClient(player); // MW-DEV chunk R7a (R7a-PLAN A4): the out-of-form status with the new stats
        }
        ROWOWStatus const& status = identity->Status;
        handler->PSendSysMessage("{}: STR {} AGI {} VIT {} INT {} DEX {} LUK {}, HP {} SP {}, ATK {} + {}, MATK {} ~ {}, DEF {} + {}, MDEF {} + {}, HIT {}, FLEE {} + {}, "
            "CRIT {}, ASPD {} (amotion {})", player->GetName(), status.Stats[0], status.Stats[1], status.Stats[2], status.Stats[3], status.Stats[4], status.Stats[5],
            status.MaxHP, status.MaxSP, status.BaseAttack + status.WeaponAttack + status.LeftWeaponAttack, status.WeaponRefineAttack + status.LeftWeaponRefineAttack,
            status.MagicAttackMin, status.MagicAttackMax, status.Def, status.Def2, status.MDef, status.MDef2 - status.Stats[ROWOW_STAT_VIT] / 2, status.Hit, status.Flee,
            status.Flee2 / 10, status.Critical / 10, (2000 - status.AttackMotion) / 10, status.AttackMotion);
        return true;
    }

    static bool HandleROEquipCommand(ChatHandler* handler, uint32 itemID, Optional<uint32> amount, Optional<uint32> refine, Optional<uint32> card1,
        Optional<uint32> card2, Optional<uint32> card3, Optional<uint32> card4, Optional<uint32> position)
    {
        // For testing until the RO equipment window (R4): gives an RO item (item_db Id) and wears it in its RO equipment positions, taking
        // off whatever is worn there.  Ammo comes as a stack (100 unless told, 0 is the default).  The rest is the oracle's @oracleequip
        // (R12 matrix): the refine, four cards by item_db Id, and the equipment positions to wear it in (32 a left-hand weapon)
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr || ROWOW->GetIdentity(player)->Exists == false)
        {
            handler->SendErrorMessage("No identity yet.");
            return false;
        }
        auto itemTemplateIDIter = ROWOW->ItemTemplateIDsByItemID.find(itemID);
        auto itemIter = itemTemplateIDIter != ROWOW->ItemTemplateIDsByItemID.end() ? ROWOW->ItemsByItemTemplateID.find(itemTemplateIDIter->second) : ROWOW->ItemsByItemTemplateID.end();
        if (itemIter == ROWOW->ItemsByItemTemplateID.end() || itemIter->second.Locations == 0)
        {
            handler->SendErrorMessage("There is no converted RO item {} that can be worn.", itemID);
            return false;
        }
        ROWOWItem const& roItem = itemIter->second;
        uint32 count = amount.value_or(0) != 0 ? *amount : (roItem.IsAmmo == true ? 100 : 1);
        if (refine.value_or(0) > ROWOW_MAX_REFINE)
        {
            handler->SendErrorMessage("A refine level past 10.");
            return false;
        }
        ItemPosCountVec itemDestination;
        if (count == 0 || player->CanStoreNewItem(NULL_BAG, NULL_SLOT, itemDestination, roItem.ItemTemplateID, count) != EQUIP_ERR_OK)
        {
            handler->SendErrorMessage("No room in the bags for it.");
            return false;
        }
        Item* item = player->StoreNewItem(itemDestination, roItem.ItemTemplateID, true);
        if (item == nullptr)
            return false;
        player->SendNewItem(item, count, true, false);
        if (refine.value_or(0) != 0)
            ROWOWMod::SetItemState(player, item, *refine, false, true);
        uint32 const cards[ROWOW_MAX_SLOTS] = { card1.value_or(0), card2.value_or(0), card3.value_or(0), card4.value_or(0) };
        for (uint8 slot = 0; slot < ROWOW_MAX_SLOTS; slot++)
            if (cards[slot] != 0)
                ROWOW->SetItemCard(player, item, slot, cards[slot]);

        // Worn by the player's own rules (PCEquipItem: the RO bags on, the job and level, what's displaced comes off); both accessory positions take
        // the free one, or the right
        // (The item can be used up by it: ammo joins the worn stack of its kind.  Only what's taken before is used after)
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        uint32 equipPosition = position.value_or(0) != 0 ? *position : roItem.Locations;
        std::string itemName = item->GetTemplate()->Name1;
        ObjectGuid::LowType itemGUID = item->GetGUID().GetCounter();
        InventoryResult result = EQUIP_ERR_OK;
        if (ROWOW->PCEquipItem(player, item, int32(equipPosition), &result) == false)
        {
            handler->PSendSysMessage("{} got {} x{} in the bags: it couldn't be worn there (InventoryResult {}).", player->GetName(), itemName, count, uint32(result));
            return true;
        }
        if (identity->IsInForm == false)
            ROWOW->CalculateIdentityStatus(player, *identity);
        uint32 wornPosition = ROWOW->GetIdentityEquipPosition(*identity, itemGUID);
        if (wornPosition != 0)
            handler->PSendSysMessage("{} now wears {} x{} (position {:#x}).", player->GetName(), itemName, count, wornPosition);
        else
            handler->PSendSysMessage("{}'s worn {} took the {} more.", player->GetName(), itemName, count);
        return true;
    }

    static bool HandleRORefineCommand(ChatHandler* handler, uint32 equipPosition, uint32 refine, Optional<uint32> isBroken)
    {
        // For testing: sets the refine level of what's worn in an RO equipment position, and breaks or mends it
        Player* player = handler->getSelectedPlayerOrSelf();
        Item* item = player != nullptr ? ROWOW->GetIdentityEquippedItem(player, equipPosition) : nullptr;
        if (item == nullptr || refine > ROWOW_MAX_REFINE)
        {
            handler->SendErrorMessage("Nothing worn there, or a refine level past 10.");
            return false;
        }
        ROWOWMod::SetItemState(player, item, refine, isBroken.has_value() == true ? *isBroken != 0 : ROWOWMod::IsItemBroken(item), ROWOWMod::IsItemIdentified(item));
        ROWOW->RefreshROForm(player);
        handler->PSendSysMessage("{} is now +{}.", item->GetTemplate()->Name1, refine);
        return true;
    }

    static bool HandleROGiveCommand(ChatHandler* handler, uint32 itemID, Optional<uint32> amount)
    {
        // Gives an RO item (item_db Id) as a monster drop or a box would: equipment comes unidentified
        Player* player = handler->getSelectedPlayerOrSelf();
        auto itemTemplateIDIter = ROWOW->ItemTemplateIDsByItemID.find(itemID);
        auto itemIter = itemTemplateIDIter != ROWOW->ItemTemplateIDsByItemID.end() ? ROWOW->ItemsByItemTemplateID.find(itemTemplateIDIter->second) : ROWOW->ItemsByItemTemplateID.end();
        if (player == nullptr || itemIter == ROWOW->ItemsByItemTemplateID.end())
        {
            handler->SendErrorMessage("There is no converted RO item {}.", itemID);
            return false;
        }
        uint8 type = itemIter->second.Type;
        bool isIdentified = type != ROWOW_ITEM_TYPE_WEAPON && type != ROWOW_ITEM_TYPE_ARMOR && type != ROWOW_ITEM_TYPE_PETARMOR;
        ROWOW->GiveROItem(player, itemID, amount.value_or(1), isIdentified);
        return true;
    }

    // A line of `.ro battle` or `.ro mobbattle`, to the GM and the server log
    static void BattlePrint(ChatHandler* handler, std::string const& line)
    {
        handler->SendSysMessage(line);
        LOG_INFO("module.ROWOW", ".ro battle: {}", line);
    }

    // The totals of swingCount evaluations of battle_calc_attack, as the oracle's oracle_dmg_print
    static void RunBattleSwings(ChatHandler* handler, char const* label, uint32 swingCount, Unit* src, Unit* target, int32 attackType, uint16 skillID, uint16 skillLevel, int32 flag,
        std::function<void()> const& beforeSwing = nullptr)
    {
        ROWOWMod::BattleSimulationScope simulation; // MW-DEV4 36-X10: the evaluations read no per-cast latch (Elemental Balance, Lucky Strike)
        uint32 landed = 0, flee = 0, lucky = 0, otherMiss = 0, crit = 0, multi = 0;
        uint64 total = 0, normalTotal = 0, critTotal = 0;
        int64 normalMin = std::numeric_limits<int64>::max(), normalMax = 0, critMin = std::numeric_limits<int64>::max(), critMax = 0;
        int32 divMin = std::numeric_limits<int32>::max(), divMax = 0;
        for (uint32 swing = 0; swing < swingCount; swing++)
        {
            if (beforeSwing != nullptr)
                beforeSwing();
            ROWOWDamage d = ROWOW->BattleCalcAttack(attackType, src, target, skillID, skillLevel, flag);
            int64 damage = d.Damage + d.Damage2;
            if (d.DmgLv == ROWOW_ATK_LUCKY || d.Type == ROWOW_DMG_LUCY_DODGE)
            {
                lucky++;
                continue;
            }
            if (d.DmgLv == ROWOW_ATK_FLEE)
            {
                flee++;
                continue;
            }
            if (damage < 1)
            {
                otherMiss++;
                continue;
            }
            landed++;
            total += uint64(damage);
            divMin = std::min<int32>(divMin, std::abs(d.Div));
            divMax = std::max<int32>(divMax, std::abs(d.Div));
            if (d.Type == ROWOW_DMG_MULTI_HIT)
                multi++;
            if (d.Type == ROWOW_DMG_CRITICAL)
            {
                crit++;
                critTotal += uint64(damage);
                critMin = std::min(critMin, damage);
                critMax = std::max(critMax, damage);
            }
            else
            {
                normalTotal += uint64(damage);
                normalMin = std::min(normalMin, damage);
                normalMax = std::max(normalMax, damage);
            }
        }
        uint32 normalCount = landed - std::min(landed, crit);
        BattlePrint(handler, fmt::format("{} n={} landed={} flee={} lucky={} othermiss={} crit={} multi={} hit_pct={:.2f} crit_pct={:.2f} lucky_pct={:.2f} avg_landed={:.3f} div={}-{}",
            label, swingCount, landed, flee, lucky, otherMiss, crit, multi, 100.0 * landed / swingCount, 100.0 * crit / swingCount, 100.0 * lucky / swingCount,
            landed != 0 ? double(total) / landed : 0.0, landed != 0 ? divMin : 0, divMax));
        BattlePrint(handler, fmt::format("{}_normal count={} min={} max={} avg={:.3f} crit_count={} crit_min={} crit_max={} crit_avg={:.3f}", label, normalCount,
            normalCount != 0 ? normalMin : 0, normalMax, normalCount != 0 ? double(normalTotal) / normalCount : 0.0, crit, crit != 0 ? critMin : 0, critMax,
            crit != 0 ? double(critTotal) / crit : 0.0));
    }

    static bool HandleROBattleCommand(ChatHandler* handler, Optional<uint32> swings, Optional<std::string> skillName, Optional<uint32> skillLevel,
        Optional<std::string> mobStatusName)
    {
        // Works out RO attacks between the player and the selected RO monster without dealing them, and prints the totals the rAthena
        // oracle's @oracledmg prints (for comparing with it): normal attacks both ways, and with a skill (its skill_db name or id and level)
        // the skill's cast time, after-cast delay, SP and heal, and its hits on the monster.  With a status too, the skill's hits again with the
        // status started on the monster before each (one a hit uses up, Lex Aeterna: the oracle's @oracledmgsc).  The lines also go to the
        // server log
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        Creature* creature = handler->getSelectedCreature();
        if (player == nullptr || ROWOW->IsInROForm(player) == false || creature == nullptr || ROWOW->GetROStatus(creature) == nullptr)
        {
            handler->SendErrorMessage("Select an RO monster, in the Ragnarok Online world.");
            return false;
        }
        auto print = [handler](std::string_view format, auto&&... args)
        {
            BattlePrint(handler, fmt::format(fmt::runtime(format), std::forward<decltype(args)>(args)...));
        };
        uint16 skillID = 0;
        if (skillName.has_value() == true)
        {
            skillID = ROWOW->GetSkillIDByName(*skillName);
            if (skillID == 0 && std::all_of(skillName->begin(), skillName->end(), ::isdigit) == true)
                skillID = uint16(strtoul(skillName->c_str(), nullptr, 10));
            if (ROWOW->GetSkill(skillID) == nullptr)
            {
                print("No RO skill '{}'.", *skillName);
                return false;
            }
        }
        uint32 swingCount = std::clamp<uint32>(swings.value_or(1000), 1, 1000000);
        ROWOWStatus const& pcStatus = *ROWOW->GetROStatus(player);
        print("pc_status str={} agi={} vit={} int={} dex={} luk={} maxhp={} maxsp={}", pcStatus.Stats[0], pcStatus.Stats[1], pcStatus.Stats[2], pcStatus.Stats[3],
            pcStatus.Stats[4], pcStatus.Stats[5], pcStatus.MaxHP, pcStatus.MaxSP);
        print("pc_status_atk batk={} watk={} watk2={} lwatk={} lwatk2={} matk_min={} matk_max={} weapon_ele={} lweapon_ele={}", pcStatus.BaseAttack,
            pcStatus.WeaponAttack, pcStatus.WeaponRefineAttack, pcStatus.LeftWeaponAttack, pcStatus.LeftWeaponRefineAttack, pcStatus.MagicAttackMin,
            pcStatus.MagicAttackMax, pcStatus.WeaponElement, pcStatus.LeftWeaponElement);
        print("pc_status_def def={} def2={} mdef={} mdef2={} hit={} flee={} flee2={} cri={} def_ele={} ele_lv={}", pcStatus.Def, pcStatus.Def2, pcStatus.MDef,
            pcStatus.MDef2, pcStatus.Hit, pcStatus.Flee, pcStatus.Flee2, pcStatus.Critical, pcStatus.DefElement, pcStatus.ElementLevel);
        print("pc_status_speed amotion={} adelay={} dmotion={} aspd_rate={} speed={} aspd_display={}", pcStatus.AttackMotion, pcStatus.AttackDelay,
            pcStatus.DamageMotion, pcStatus.AspdRate, pcStatus.Speed, (2000 - pcStatus.AttackMotion) / 10);
        // The natural regen amounts and rates (the oracle's pc_regen: regen_data, its sregen and ssregen)
        print("pc_regen hp={} sp={} skill_hp={} skill_sp={} sit_hp={} sit_sp={} rate_hp={} rate_sp={} flag={}", pcStatus.RegenHP, pcStatus.RegenSP,
            pcStatus.SkillRegenHP, pcStatus.SkillRegenSP, pcStatus.SitSkillRegenHP, pcStatus.SitSkillRegenSP, pcStatus.RegenRateHP, pcStatus.RegenRateSP,
            uint32(pcStatus.RegenFlag));
        ROWOWStatus const& mobStatus = *ROWOW->GetROStatus(creature);
        print("mob {} lv={} str={} agi={} vit={} int={} dex={} luk={} maxhp={} watk={} watk2={} def={} def2={} mdef={} mdef2={} hit={} flee={} flee2={} "
            "cri={} def_ele={} ele_lv={} race={} size={} class={} amotion={} adelay={} dmotion={}", ROWOW->GetROMobID(creature), mobStatus.Level, mobStatus.Stats[0],
            mobStatus.Stats[1], mobStatus.Stats[2], mobStatus.Stats[3], mobStatus.Stats[4], mobStatus.Stats[5], mobStatus.MaxHP, mobStatus.WeaponAttack,
            mobStatus.WeaponRefineAttack, mobStatus.Def, mobStatus.Def2, mobStatus.MDef, mobStatus.MDef2, mobStatus.Hit, mobStatus.Flee, mobStatus.Flee2,
            mobStatus.Critical, mobStatus.DefElement, mobStatus.ElementLevel, mobStatus.Race, mobStatus.Size, mobStatus.Class, mobStatus.AttackMotion,
            mobStatus.AttackDelay, mobStatus.DamageMotion);
        print("mob_speed speed={} batk={} mode={}", mobStatus.Speed, mobStatus.BaseAttack, mobStatus.Mode);
        auto runSwings = [handler, swingCount](char const* label, Unit* src, Unit* target, int32 attackType, uint16 swingSkillID, uint16 swingSkillLevel,
            std::function<void()> const& beforeSwing = nullptr)
        {
            RunBattleSwings(handler, label, swingCount, src, target, attackType, swingSkillID, swingSkillLevel, 0, beforeSwing);
        };
        runSwings("pc2mob", player, creature, ROWOW_BF_WEAPON, 0, 0);
        runSwings("mob2pc", creature, player, ROWOW_BF_WEAPON, 0, 0);
        if (skillID != 0)
        {
            ROWOWSkill const* skill = ROWOW->GetSkill(skillID);
            uint16 level = uint16(std::clamp<uint32>(skillLevel.value_or(1), 1, skill->MaxLevel));
            int32 levelIndex = ROWOWSkill::GetLevelIndex(level);
            // req_sp: what skill_get_requirement asks of the player (a spirit link's or Kaina's change), as the oracle's skill line
            print("skill id={} lv={} type={} ele={} cast_ms={} delay_ms={} sp={} heal={} req_sp={}", skillID, level, skill->AttackType, skill->Element[levelIndex],
                ROWOW->SkillCastFix(player, skillID, level), ROWOW->SkillDelayFix(player, skillID, level), skill->SPCost[levelIndex],
                ROWOW->SkillCalcHeal(player, player, skillID, level, true), ROWOW->SkillGetRequirement(player, skillID, level).SP);
            if (skill->AttackType == ROWOW_BF_WEAPON || skill->AttackType == ROWOW_BF_MAGIC || skill->AttackType == ROWOW_BF_MISC)
            {
                runSwings("pcskill", player, creature, skill->AttackType, skillID, level);
                // A skill that hits its caster too (Grand Cross) on the player itself
                if (skill->Inf2[ROWOW_INF2_TARGETSELF] == true)
                    runSwings("pcself", player, player, skill->AttackType, skillID, level);
                // The monster's status started again before each hit
                int32 mobStatusType = mobStatusName.has_value() == true ? GetStatusTypeByName(*mobStatusName) : -1;
                if (mobStatusType >= 0)
                {
                    uint32 started = 0, ended = 0;
                    runSwings("pcskillsc", player, creature, skill->AttackType, skillID, level, [player, creature, mobStatusType, &started, &ended]()
                    {
                        // The previous hit's use of it is counted before it starts again
                        if (started != 0 && ROWOW->GetSCE(creature, mobStatusType) == nullptr)
                            ended++;
                        started += ROWOW->StatusChangeStart(player, creature, mobStatusType, 10000, 1, 0, 0, 0, 60000,
                            ROWOW_SCSTART_NOAVOID | ROWOW_SCSTART_NOTICKDEF | ROWOW_SCSTART_NORATEDEF) == true ? 1 : 0;
                    });
                    if (ROWOW->GetSCE(creature, mobStatusType) == nullptr)
                        ended++;
                    else
                        ROWOW->StatusChangeEnd(creature, mobStatusType);
                    print("mob_sc type={} started={} ended_by_hit={}", mobStatusType, started, ended);
                }
            }
        }
        return true;
    }

    // A status by its status.yml name (with or without SC_, any case) or number, or -1
    static int32 GetStatusTypeByName(std::string const& name)
    {
        std::string upperName = name;
        std::transform(upperName.begin(), upperName.end(), upperName.begin(), [](unsigned char c) { return char(toupper(c)); });
        if (upperName.rfind("SC_", 0) == 0)
            upperName = upperName.substr(3);
        for (auto const& statusName : ROWOWStatusNames)
            if (upperName == statusName.first)
                return statusName.second;
        if (upperName.empty() == false && std::all_of(upperName.begin(), upperName.end(), ::isdigit) == true)
            return ROWOW->GetStatusChangeDB(int32(strtol(upperName.c_str(), nullptr, 10))) != nullptr ? int32(strtol(upperName.c_str(), nullptr, 10)) : -1;
        return -1;
    }

    // The selected RO combatant (an RO monster or a player in the form), or the player
    static Unit* GetSelectedROCombatant(ChatHandler* handler)
    {
        Unit* unit = handler->getSelectedUnit();
        if (unit == nullptr && handler->GetSession() != nullptr)
            unit = handler->GetSession()->GetPlayer();
        if (unit == nullptr || ROWOW->IsROCombatant(unit) == false)
            return nullptr;
        return unit;
    }

    static bool HandleROStatusChangeCommand(ChatHandler* handler, std::string statusName, int32 val1, Optional<int32> duration, Optional<int32> val2, Optional<int32> val3,
        Optional<int32> val4)
    {
        // rAthena's @sc_start: starts a status on the selected RO combatant (or the player) at 100%, past its resistance and with the
        // duration as given (0 or none: the status's skill's Duration1 at val1, else a minute), the status working out its values from val1
        Unit* unit = GetSelectedROCombatant(handler);
        int32 type = GetStatusTypeByName(statusName);
        if (unit == nullptr || type < 0)
        {
            handler->SendErrorMessage(unit == nullptr ? "Select an RO combatant, in the Ragnarok Online world." : "No such RO status.");
            return false;
        }
        int64 tick = duration.value_or(0);
        if (tick == 0)
        {
            uint16 skillID = ROWOW->StatusDBGetSkill(type);
            tick = skillID != 0 ? ROWOW->SkillGetTime(skillID, uint16(std::max(1, val1))) : 0;
            if (tick == 0)
                tick = 60000;
        }
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        bool started = ROWOW->StatusChangeStart(player != nullptr ? static_cast<Unit*>(player) : unit, unit, type, 10000, val1, val2.value_or(0), val3.value_or(0), val4.value_or(0),
            tick, ROWOW_SCSTART_NOAVOID | ROWOW_SCSTART_NOTICKDEF | ROWOW_SCSTART_NORATEDEF);
        ROWOWStatusChangeEntry const* sce = ROWOW->GetSCE(unit, type);
        handler->PSendSysMessage("{} on {}: {} ({} ms), v1={} v2={} v3={} v4={}.", statusName, unit->GetName(), started == true ? "started" : "failed", tick,
            sce != nullptr ? sce->Val1 : 0, sce != nullptr ? sce->Val2 : 0, sce != nullptr ? sce->Val3 : 0, sce != nullptr ? sce->Val4 : 0);
        return true;
    }

    static bool HandleROSongCommand(ChatHandler* handler, std::string skillName, Optional<uint32> skillLevel)
    {
        // A song's or dance's effect on the player itself, with the values its units would give (skill_unitsetting with the player as the
        // performer, at its cell: the group's val1 and val2), as the oracle's @oraclesong does, for comparing the status it gives (.ro battle's
        // status lines, a skill's cast and delay).  The group goes at once (the player's dance with it); the status lasts a minute
        Player* player = GetFormPlayer(handler);
        if (player == nullptr)
            return false;
        uint16 skillID = ROWOW->GetSkillIDByName(skillName);
        if (skillID == 0 && std::all_of(skillName.begin(), skillName.end(), ::isdigit) == true)
            skillID = uint16(strtoul(skillName.c_str(), nullptr, 10));
        ROWOWSkill const* skill = ROWOW->GetSkill(skillID);
        if (skill == nullptr || skill->UnitTypeID == 0 || skill->StatusID == ROWOW_SC_NONE)
        {
            handler->SendErrorMessage("No RO song or dance of that name.");
            return false;
        }
        uint16 level = uint16(std::clamp<uint32>(skillLevel.value_or(1), 1, skill->MaxLevel));
        int32 x = 0, y = 0;
        ROWOW->GetUnitCell(player, x, y);
        ROWOW->GetSkillUnitData(player)->SkillZ = player->GetPositionZ();
        std::shared_ptr<ROWOWSkillUnitGroup> group = ROWOW->SkillUnitSetting(player, skillID, level, x, y, 0);
        if (group == nullptr)
        {
            handler->SendErrorMessage("The song's units couldn't be set here.");
            return false;
        }
        int32 val1 = group->Val1, val2 = group->Val2;
        ROWOW->SkillDelUnitGroup(player->GetMap(), group);
        ROWOW->SCStart4(player, player, skill->StatusID, 100, level, val1, val2, 0, 60000);
        ROWOWStatusChangeEntry const* sce = ROWOW->GetSCE(player, skill->StatusID);
        handler->PSendSysMessage("song {} lv={} group_val1={} group_val2={} sc v1={} v2={} v3={}", skill->Name, level, val1, val2, sce != nullptr ? sce->Val1 : 0,
            sce != nullptr ? sce->Val2 : 0, sce != nullptr ? sce->Val3 : 0);
        return true;
    }

    static bool HandleROStatusChangeEndCommand(ChatHandler* handler, std::string statusName)
    {
        // rAthena's @sc_end: ends a status on the selected RO combatant (or the player)
        Unit* unit = GetSelectedROCombatant(handler);
        int32 type = GetStatusTypeByName(statusName);
        if (unit == nullptr || type < 0)
        {
            handler->SendErrorMessage(unit == nullptr ? "Select an RO combatant, in the Ragnarok Online world." : "No such RO status.");
            return false;
        }
        bool ended = ROWOW->StatusChangeEnd(unit, type);
        handler->PSendSysMessage("{} on {}: {}.", statusName, unit->GetName(), ended == true ? "ended" : "not there");
        return true;
    }

    static bool HandleROStatusChangeListCommand(ChatHandler* handler)
    {
        // The statuses on the selected RO combatant (or the player): type, name, values and the time left, for checking what a cast gave
        // (R12 matrix).  The lines also go to the server log
        Unit* unit = GetSelectedROCombatant(handler);
        if (unit == nullptr)
        {
            handler->SendErrorMessage("Select an RO combatant, in the Ragnarok Online world.");
            return false;
        }
        ROWOWStatusChange const* sc = ROWOW->GetStatusChange(static_cast<Unit const*>(unit));
        uint64 now = ROWOWMod::GetTick();
        uint32 count = 0;
        if (sc != nullptr)
        {
            for (auto const& entryByType : sc->EntriesByType)
            {
                ROWOWStatusChangeDB const* db = ROWOW->GetStatusChangeDB(entryByType.first);
                ROWOWStatusChangeEntry const& sce = entryByType.second;
                std::string line = fmt::format("sclist unit={} type={} name={} v1={} v2={} v3={} v4={} left={}", unit->GetName(), entryByType.first,
                    db != nullptr ? db->Name : "?", sce.Val1, sce.Val2, sce.Val3, sce.Val4, sce.EndTime > now ? int64(sce.EndTime - now) : (sce.EndTime == 0 ? -1 : 0));
                handler->SendSysMessage(line);
                LOG_INFO("module.ROWOW", ".ro sclist: {}", line);
                count++;
            }
        }
        // MW-DEV chunk FLAG: holds= is what ROWOWHoldsUnitFlag answers (s silenced, p pacified, - neither) and flags= what the unit has on
        // (RO's or another module's, such as mod-everquest's Crouch)
        std::string holds = std::string(ROWOWHoldsUnitFlag(unit, UNIT_FLAG_SILENCED) == true ? "s" : "")
            + (ROWOWHoldsUnitFlag(unit, UNIT_FLAG_PACIFIED) == true ? "p" : "");
        std::string flags = std::string(unit->HasUnitFlag(UNIT_FLAG_SILENCED) == true ? "s" : "") + (unit->HasUnitFlag(UNIT_FLAG_PACIFIED) == true ? "p" : "");
        std::string line = fmt::format("sclist unit={} count={} option={} holds={} flags={}", unit->GetName(), count, sc != nullptr ? sc->Option : 0,
            holds.empty() == true ? "-" : holds, flags.empty() == true ? "-" : flags);
        handler->SendSysMessage(line);
        LOG_INFO("module.ROWOW", ".ro sclist: {}", line);
        return true;
    }

    static bool HandleROStatusChangeRateCommand(ChatHandler* handler, std::string statusName, int32 rate, int32 duration, Optional<uint32> runs,
        Optional<uint32> isOnPlayer)
    {
        // How often a status lands on the selected RO monster from the player (for comparing with the oracle's @oraclescrate): starts it runs
        // times at the rate (1/10000) and duration, through its resistances, ending it after each that landed, and prints the count and the
        // durations it got.  With 1 at the end the monster starts it on the player, through the player's resistances
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        Unit* monster = handler->getSelectedUnit();
        int32 type = GetStatusTypeByName(statusName);
        if (player == nullptr || monster == nullptr || monster == player || ROWOW->IsROCombatant(monster) == false || ROWOW->IsInROForm(player) == false || type < 0)
        {
            handler->SendErrorMessage(type < 0 ? "No such RO status." : "Select an RO monster, in the Ragnarok Online world.");
            return false;
        }
        Unit* source = isOnPlayer.value_or(0) != 0 ? monster : static_cast<Unit*>(player);
        Unit* unit = isOnPlayer.value_or(0) != 0 ? static_cast<Unit*>(player) : monster;
        uint32 runCount = std::clamp<uint32>(runs.value_or(1000), 1, 100000);
        uint32 landed = 0;
        int64 tickMin = std::numeric_limits<int64>::max(), tickMax = 0, tickTotal = 0;
        uint64 now = ROWOW->GetTick();
        for (uint32 run = 0; run < runCount; run++)
        {
            if (ROWOW->StatusChangeStart(source, unit, type, rate, 1, 0, 0, 0, duration, ROWOW_SCSTART_NONE) == false)
                continue;
            landed++;
            if (ROWOWStatusChangeEntry const* sce = ROWOW->GetSCE(unit, type))
            {
                int64 tick = sce->EndTime > now ? int64(sce->EndTime - now) : 0;
                tickMin = std::min(tickMin, tick);
                tickMax = std::max(tickMax, tick);
                tickTotal += tick;
            }
            ROWOW->StatusChangeEnd(unit, type);
        }
        std::string line = fmt::format("scrate type={} rate={} tick={} runs={} ok={} pct={:.2f} tick_min={} tick_max={} tick_avg={:.1f}", type, rate, duration, runCount, landed,
            100.0 * landed / runCount, landed != 0 ? tickMin : 0, tickMax, landed != 0 ? double(tickTotal) / landed : 0.0);
        handler->SendSysMessage(line);
        LOG_INFO("module.ROWOW", ".ro scrate: {}", line);
        return true;
    }

    static bool HandleROStripRateCommand(ChatHandler* handler, std::string skillName, uint32 skillLevel, Optional<uint32> runs)
    {
        // How often a strip skill (its skill_db name or id) strips the selected RO monster from the player (for comparing with the oracle's
        // @oraclestrip): skill_strip_equip runs times, the strip statuses ended after each, and the count and the time the first strip got
        Player* player = handler->GetSession() != nullptr ? handler->GetSession()->GetPlayer() : nullptr;
        Creature* creature = handler->getSelectedCreature();
        uint16 skillID = ROWOW->GetSkillIDByName(skillName);
        if (skillID == 0 && std::all_of(skillName.begin(), skillName.end(), ::isdigit) == true)
            skillID = uint16(strtoul(skillName.c_str(), nullptr, 10));
        if (player == nullptr || creature == nullptr || ROWOW->GetROStatus(creature) == nullptr || ROWOW->IsInROForm(player) == false || ROWOW->GetSkill(skillID) == nullptr)
        {
            handler->SendErrorMessage("Select an RO monster, in the Ragnarok Online world, and name a strip skill.");
            return false;
        }
        int32 const strips[4] = { ROWOW_SC_STRIPWEAPON, ROWOW_SC_STRIPSHIELD, ROWOW_SC_STRIPARMOR, ROWOW_SC_STRIPHELM };
        uint32 runCount = std::clamp<uint32>(runs.value_or(1000), 1, 100000);
        uint32 landed = 0;
        int64 tickMin = std::numeric_limits<int64>::max(), tickMax = 0, tickTotal = 0;
        uint64 now = ROWOW->GetTick();
        for (uint32 run = 0; run < runCount; run++)
        {
            if (ROWOW->SkillStripEquip(player, creature, skillID, uint16(skillLevel)) == false)
                continue;
            landed++;
            bool isTimed = false;
            for (int32 strip : strips)
            {
                ROWOWStatusChangeEntry const* sce = ROWOW->GetSCE(creature, strip);
                if (sce != nullptr && isTimed == false)
                {
                    int64 tick = sce->EndTime > now ? int64(sce->EndTime - now) : 0;
                    tickMin = std::min(tickMin, tick);
                    tickMax = std::max(tickMax, tick);
                    tickTotal += tick;
                    isTimed = true;
                }
                ROWOW->StatusChangeEnd(creature, strip);
            }
        }
        std::string line = fmt::format("striprate skill={} lv={} runs={} ok={} pct={:.2f} tick_min={} tick_max={} tick_avg={:.1f} pc_dex={} mob_dex={}", skillID, skillLevel,
            runCount, landed, 100.0 * landed / runCount, landed != 0 ? tickMin : 0, tickMax, landed != 0 ? double(tickTotal) / landed : 0.0,
            ROWOW->GetROStatus(player)->Stats[ROWOW_STAT_DEX], ROWOW->GetROStatus(creature)->Stats[ROWOW_STAT_DEX]);
        handler->SendSysMessage(line);
        LOG_INFO("module.ROWOW", ".ro striprate: {}", line);
        return true;
    }

    static bool HandleROZenyCommand(ChatHandler* handler, uint32 zeny)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (player == nullptr)
            return false;
        ROWOWIdentity* identity = ROWOW->GetIdentity(player);
        if (identity->Exists == false)
        {
            handler->SendErrorMessage("No identity yet.");
            return false;
        }
        if (identity->IsInForm == true)
            player->SetMoney(zeny);
        else
        {
            identity->Zeny = zeny;
            player->MarkCurrenciesChanged(); // MW-DEV 77: Midgard's currency row (in the form SetMoney marks it)
        }
        handler->PSendSysMessage("{} now has {} zeny.", player->GetName(), zeny);
        return true;
    }
};

// RO mail (Nathan 2026-11-13): a mail a player sends in the form is marked as the form's, so its money stays zeny.  A returned mail keeps its mark (the
// core's return paths); a COD payment can't come from the form (OnPlayerCanSendMail, HandleMailTake).  MW-DEV chunk W4 (D585): its money lands in the zeny
// purse wherever it is taken, and a mail's gold in the character's own money (HandleMailTake); its items cross into any world.  A GM's .send money (MAIL_NORMAL,
// the GM as the sender) sent while the GM is in the form is marked too, so its money is zeny, credited to the zeny row when taken out of the form (W4-DESIGN-CHECK
// S5, W4-BUILD Q3: the GM's choice, accepted; a console .send is gold)
class ROWOW_IdentityMailScript : public MailScript
{
public:
    ROWOW_IdentityMailScript() : MailScript("ROWOW_IdentityMailScript", { MAILHOOK_ON_BEFORE_MAIL_DRAFT_SEND_MAIL_TO }) {}

    void OnBeforeMailDraftSendMailTo(MailDraft* /*mailDraft*/, MailReceiver const& /*receiver*/, MailSender const& sender, MailCheckMask& checked,
        uint32& /*deliver_delay*/, uint32& /*custom_expiration*/, bool& /*deleteMailItemsFromDB*/, bool& /*sendMail*/) override
    {
        if (ROWOW->IsEnabled == false || sender.GetMailMessageType() != MAIL_NORMAL || (checked & MAIL_CHECK_MASK_RETURNED) != 0)
            return;
        Player* player = ObjectAccessor::FindPlayerByLowGUID(sender.GetSenderId());
        if (player != nullptr && ROWOW->IsInROForm(player) == true)
            checked = MailCheckMask(checked | MAIL_CHECK_MASK_MW_ZENY);
    }
};

// The equivalence sweep (GM .mwworld sweep, MW-DEV stage 1c).  The pre-rewrite bands, kept only for the sweep: how the module told an RO item
// template or spell by ID before the core knew worlds (ROWOW.h's converter bands)
static bool IsInPreRewriteROItemBand(uint32 itemTemplateID)
{
    return itemTemplateID >= ROWOW_ITEM_TEMPLATE_ENTRY_START && itemTemplateID <= ROWOW_ITEM_TEMPLATE_ENTRY_END;
}

static bool IsInPreRewriteROSpellBand(uint32 spellID)
{
    return spellID >= ROWOW_SPELL_ID_RO_START && spellID <= ROWOW_SPELL_ID_RO_END;
}

static void RegisterROWOWWorldSweepChecks()
{
    MWWorlds::SweepCheck itemCheck;
    itemCheck.Name = "mod-rowow ROWOW_ITEM_TEMPLATE_ENTRY_START-END";
    itemCheck.Kind = MW_WORLD_ID_KIND_ITEM_TEMPLATE;
    itemCheck.World = MW_WORLD_MIDGARD;
    itemCheck.OldTest = IsInPreRewriteROItemBand;
    MWWorlds::RegisterSweepCheck(itemCheck);

    MWWorlds::SweepCheck spellCheck;
    spellCheck.Name = "mod-rowow ROWOW_SPELL_ID_RO_START-END";
    spellCheck.Kind = MW_WORLD_ID_KIND_SPELL;
    spellCheck.World = MW_WORLD_MIDGARD;
    spellCheck.OldTest = IsInPreRewriteROSpellBand;
    MWWorlds::RegisterSweepCheck(spellCheck);
}

void AddROWOWIdentityScripts()
{
    RegisterROWOWWorldSweepChecks();
    new ROWOW_IdentityMailScript();
    new ROWOW_IdentityPlayerScript();
    new ROWOW_IdentityServerScript();
    new ROWOW_IdentityUnitScript();
    new ROWOW_IdentityAllSpellScript();
    RegisterSpellScript(ROWOW_WorldTravelSpellScript);
    new ROWOW_CommandScript();
}
