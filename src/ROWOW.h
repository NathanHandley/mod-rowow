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

#ifndef ROWOW_H
#define ROWOW_H

// MergedWorlds (Nathan 2026-11-22): a unit's own sex, never the sex of the look it shows.  getGender() follows the shown display, so an opposite
// sex look flipped every look picked after it (a sprite flipping back and forth, a job change or a guise coming back as the other sex), and RO's
// Sex, job change and partner checks read the look's.  MW-DEV chunk 18.6 (18.6-PLAN 2.3): a player's is its Midgard gender, the Ragnarok
// character's (Player::GetIdentityGender(MW_WORLD_MIDGARD): world 1's identity row, set at creation; the native gender with no row)
class Unit;
unsigned char ROWOWGetOwnGender(Unit const* unit);
// MW-DEV chunk 18.6-G0 (18.6-PLAN 2.3): a player's gender in one world (an MWWorld), for a reader that belongs to a world other than Midgard or
// Azeroth (an Azeroth reader reads Player::GetNativeGender directly).  MW-DEV chunk 18.6: Player::GetIdentityGender(world), which never fails (a
// world with no identity row, or world 0, gives the native gender).  A null player gives GENDER_NONE
class Player;
unsigned char ROWOWGetWorldGender(Player const* player, unsigned char world);
// MW-DEV chunk FLAG: whether RO's status engine holds a unit flag now.  UNIT_FLAG_SILENCED and UNIT_FLAG_PACIFIED are set and cleared by more than
// one module with no aura (RO's statuses here, mod-everquest's Crouch), so a module that clears one first asks the others whether they still hold
// it, and leaves it on if one does.  True while the unit is alive and RO holds the flag (SILENCED while a status keeps it from casting, PACIFIED
// while one keeps it from attacking); a flag with both bits is true when RO holds either.  False for a null or dead unit and for one with no RO
// status block.  It reads RO's own state, never the flag bit, has no side effects and creates nothing.  Ask one bit at a time.  mod-everquest's side is
// EverQuestHoldsUnitFlag (EVERQUEST_HAS_HOLDS_UNIT_FLAG); SHARED.md names the holders.  MW-DEV chunk FLAG-S2: a real WoW silence or pacify aura
// (MOD_SILENCE, MOD_PACIFY, MOD_PACIFY_SILENCE) also holds the flag, so RO's clears keep a bit while a matching aura is on (IsUnitFlagHeldElsewhere).
// The core's aura handlers ask no module, so RO re-asserts its own flag after such an aura ends (ReassertUnitFlagsAfterAuraRemove)
#include "Define.h"
bool ROWOWHoldsUnitFlag(Unit const* unit, uint32 flag);
#define ROWOW_HAS_HOLDS_UNIT_FLAG 1

#include "Common.h"
#include "DatabaseEnvFwd.h"
#include "MapWorlds.h"
#include "MoveSplineInitArgs.h"
#include "ObjectGuid.h"
#include "Optional.h"
#include "MWWorlds.h"
#include "MWMeta.h" // MW-DEV4 30-M5: the Meta stat ids the reads name (ROWOW_Meta.cpp)
#include "SharedDefines.h"

#include "DataMap.h"
#include "ROWOW_Npc.h"
#include "ROWOW_Skill.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <deque>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct MWClassStage; // MWClasses.h (MW-DEV chunk R1: ROWOWMod::GetBabyLineEndStep)
struct MWClassRecordRow; // MWClasses.h (MW-DEV4 Meta step 1: ROWOWMod::GetROClassMetaProgress)
struct MWClassBook; // MWClasses.h (MW-DEV 68b: ROWOWMod::FillClassBook)
struct MWStateSection; // MWCharacterService.h (MW-DEV 18.27b: ROWOWMod::AppendCharacterServiceState)
struct MWOldWorldClasses; // The same file (MW-DEV 18.27 old profiles: ROWOWMod::AppendCharacterServiceOldClasses)
class MWCharacterServiceStateHolder; // MWCharacterService.h (MW-DEV 18.27b)
struct MWCurrencyEntry; // MWCurrencies.h (MW-DEV 77: ROWOWMod::AppendMidgardCurrency)
struct MWProgressionSummary; // MWProgression.h (MW-DEV chunk 35-R1b: ROWOWMod::FillROProgressionSummary)
struct MWCreateBlock; // MWCreateBlock.h (MW-DEV chunk 18.6: the core create block, 18.4a; ROWOWMod::CheckCreateSections)
struct SummonPropertiesEntry; // DBCStructure.h (MW-DEV4 RO-QUEUE 21a: ROWOWMod::HomunculusProperties)
struct PlayerDumpIdMaps; // PlayerDump.h (MW-DEV4 chunk R8b-5: ROWOWMod::AppendWornMigrationDumpRemap)

class Aura;
class Corpse;
class ChatHandler;
class Creature;
class Field;
class GameObject;
class Group;
class Item;
class Map;
class Player;
class SpellInfo;
class Unit;
class WorldLocation;
class WorldSession; // MW-DEV chunk 35-R1b (ROWOWMod::NoteROPutAwayCommitDone)
struct CalcDamageInfo;
struct ItemTemplate;
struct Position;
struct ROWOWScript;
struct ROWOWScriptContext;
enum InventoryResult : uint8;

// Per creature template values from mod_rowow_creature_template
struct ROWOWCreatureTemplate
{
    uint32 AttackVisualSpellID = 0; // Visual-only spell cast on the target with each attack, 0 for none
};

// An RO illusion spell (from mod_rowow_illusion), with its display for each weapon and shield type (from mod_rowow_illusion_display).
// The displays share one sprite model, and differ in their weapon and shield textures
struct ROWOWIllusion
{
    uint32 SpellID = 0;
    uint32 FormCreatureTemplateID = 0;
    bool IsMale = true;
    bool IsRiding = false; // The job's body on its Peco (its job key ends in "_riding")
    std::unordered_map<uint32, uint32> DisplayIDsByKey; // See GetIllusionDisplayKey.  Weapon and shield type 0 are none
    std::unordered_map<uint32, uint32> WeaponTypeIDsByItemSubclass; // The RO weapon type shown for each WoW weapon subclass
    std::unordered_set<uint32> ShieldTypeIDs; // The RO shield types this job has

    static uint32 GetIllusionDisplayKey(uint32 weaponTypeID, uint32 shieldTypeID)
    {
        return ((weaponTypeID & 0xFFFF) << 16) | (shieldTypeID & 0xFFFF);
    }
};

// What an item draws on an RO illusion when worn (from mod_rowow_item_visual)
#define ROWOW_ITEM_VISUAL_TYPE_SHIELD               5

// RO shield types (an RO shield item's view, as the converter numbers them in mod_rowow_illusion_display)
#define ROWOW_RO_SHIELD_TYPE_GUARD                  1
#define ROWOW_RO_SHIELD_TYPE_BUCKLER                2
#define ROWOW_RO_SHIELD_TYPE_SHIELD                 3
#define ROWOW_RO_SHIELD_TYPE_MIRROR_SHIELD          4

#define ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_TOP         2
#define ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_MID         3
#define ROWOW_ITEM_VISUAL_TYPE_HEADGEAR_LOW         4
#define ROWOW_ITEM_VISUAL_TYPE_GARMENT              6 // Its view is the robe ID (only the post-renewal looks)
#define ROWOW_HAIR_STYLE_DEFAULT                    1 // The head shown for a hair style or color with no head (RO's first style, its own colors)
struct ROWOWItemVisual
{
    uint8 VisualType = 0;
    uint32 ViewID = 0; // RO headgear accessory ID, shield type or robe ID
    uint32 VisualSpellID = 0; // Aura that attaches the headgear model, 0 for none
};

// RO's directions from one cell to another (0 north, then counter-clockwise: rAthena's enum directions)
#define ROWOW_RO_DIRECTION_COUNT                    8
#define ROWOW_RO_DIRECTION_WEST                     2
#define ROWOW_RO_DIRECTION_CENTER                   -1 // DIR_CENTER
#define ROWOW_RO_DIRECTION_EAST                     6
#define ROWOW_SKILL_CELL_GROUND_SEARCH_HEIGHT       3.0f    // How far above a ground skill's spot the ground search for its units' cells starts
#define ROWOW_SKILL_CELL_GROUND_SEARCH_DISTANCE     10.0f   // How far down it looks
// A monster's floor on its cell (GetCellFloorZ).  RO has one ground a cell, the GAT's, so the floor is the collision surface nearest it: a search from
// higher up first hits the bushes and branches (M2s in the vmaps) of the trees that stand on walkable cells
#define ROWOW_GAT_GROUND_Z_LIFT                     0.5f    // The converter's RO_ZONE_POSITION_Z_LIFT, which the GAT heights of mod_rowow_map_grid include
#define ROWOW_CELL_FLOOR_SEARCH_ABOVE               1.0f    // How far over the cell's RO ground the search starts
#define ROWOW_CELL_FLOOR_SEARCH_BELOW               2.0f    // How far under it a floor may be; with none in between, the GAT's height itself
#define ROWOW_CELL_FLOOR_SEARCH_STEPS               4       // Surfaces looked at, from the top, for the one nearest the RO ground
#define ROWOW_JOB_NAMES_PER_MESSAGE                 20      // Jobs one ROWOWJOBNAMES message names (kept well under a chat message's length)
// MW-DEV chunk W4 (TODO T253, Lane Core LC-3): a mail result the client shows no text for (MergedWorldClient WoW/Source/Ui/MailInfo.cpp,
// Packet_SMSG_SEND_MAIL_RESULT: 20 clears the pending command and, for an item take, the auto-loot, and signals MAIL_FAILED; not a MailResponseResult).
// The module's mail refusals send it with their own line, so no "Internal mail database error." follows.  The packet's item guid and count are unread for it
#define ROWOW_MAIL_RESULT_SILENT                    20
// MW-DEV chunk W4 (TODO T253, Lane Core LC-5): an inventory result the client shows no text for (MergedWorldClient Bag_C.cpp maps 83 to ERR_MAX_VALUE; the
// core's InventoryResult marks 83 "no output", Item.h).  The module's own line says why; the client still lets go of the item
#define ROWOW_EQUIP_ERR_SILENT                      83
// RO's teleport looks (PlayTeleportLooks) and Safe Step (FindSafeStepSpot)
#define ROWOW_TELEPORT_LOOK_DELAY_IN_MS             300     // After the trigger (or the arrival) is there, so the clients around know it before its effect
#define ROWOW_TELEPORT_LOOK_TRIGGER_DURATION_IN_MS  3000    // The vanish effect's unseen trigger lasts past the effect's 1.5 seconds
#define ROWOW_SAFE_STEP_SEARCH_CELLS                20      // How far out (in cells, a square ring at a time) Safe Step looks for a spot
#define ROWOW_SAFE_STEP_FLOOR_TOLERANCE             1.5f    // How far a spot's floor may be from its cell's RO ground (GAT) to be a normal standing point
#define ROWOW_SAFE_STEP_HEADROOM                    2.0f    // Room above the floor a spot needs (nothing solid between its floor and this high)
#define ROWOW_SAFE_STEP_MIN_CELLS                   2       // A spot is at least this many cells from the player's own (never it or the ones next to it)
#define ROWOW_SAFE_STEP_OPEN_CELLS                  40      // Cells a walk from a spot must reach for it to count as open (not a floor shut in by walls)
#define ROWOW_SAFE_STEP_MAX_STEP_HEIGHT             1.5f    // Floor height two cells next to each other may differ by and still be walked between
#define ROWOW_SAFE_STEP_WALK_CHECK_HEIGHT           1.0f    // Height over the floors the way between two cells must be clear at (waist height)
#define ROWOW_SAFE_STEP_PICK_SPREAD                 1.5f    // Yards past the nearest good spot the others it picks from at random may be

// A cell of an RO map, as the server keeps its GAT (map_gat2cell's walkable and shootable), and what a path search stops at
#define ROWOW_CELL_WALL                             0       // Not walkable, and shots don't pass
#define ROWOW_CELL_WALKABLE                         1
#define ROWOW_CELL_WATER                            2       // Walkable water
#define ROWOW_CELL_GAP                              3       // Not walkable, but shots pass
#define ROWOW_CELL_CHKNOPASS                        0
#define ROWOW_CELL_CHKWALL                          1

// An RO map that's part of a bigger one (RoMapMerges.csv: the Prontera region in prt_fields): its name is an alias of the big map, and its
// cell x,y is the big map's x + CellOffsetX, y + CellOffsetY.  Its own size, and the map it was before (whose saved spots move onto the big map).
// It stays an RO map of its own inside the big one: its map flags, name and map-level script commands go by its map key, the map it was
struct ROWOWMapPart
{
    uint32 MapID = 0;
    int32 CellOffsetX = 0;
    int32 CellOffsetY = 0;
    int32 CellWidth = 0; // 0 when not known: then the whole big map stands for it
    int32 CellHeight = 0;
    uint32 FormerMapID = 0;
    std::string Name; // Its own RO name (its row that isn't an alias: prt_fild08, not rAthena's prt_fild08a; an older conversion's shortest name)

    bool HasArea() const { return CellWidth > 0 && CellHeight > 0; }
    bool HasCell(int32 cellX, int32 cellY) const
    {
        return HasArea() == true && cellX >= CellOffsetX && cellY >= CellOffsetY && cellX < CellOffsetX + CellWidth && cellY < CellOffsetY + CellHeight;
    }
    uint32 GetMapKey() const { return FormerMapID != 0 ? FormerMapID : MapID; } // The big map's own, when the map it was isn't known
};

// A rectangle of cells: its corner cell and its size
struct ROWOWCellRect
{
    int32 X = 0;
    int32 Y = 0;
    int32 Width = 0;
    int32 Height = 0;
};

// Which of a set of cell rectangles may hold a cell, by square blocks of cells, so a stitched map's parts (Midgard has a couple of hundred, side by
// side) aren't tried one by one for every cell looked up.  Each block lists, in their order, the rectangles that (grown by the margin given) reach
// into it; a cell off every block gets the nearest block's, which only lists rectangles it's outside of.  Built once at startup, then read-only
struct ROWOWCellRectIndex
{
    static constexpr int32 BLOCK_SHIFT = 6; // Blocks of 64 x 64 cells
    int32 MinBlockX = 0;
    int32 MinBlockY = 0;
    int32 BlocksX = 0;
    int32 BlocksY = 0;
    std::vector<uint32> BlockStarts; // Each block's first entry, and one past the last block's last
    std::vector<uint16> Entries; // Rectangle indexes

    void Build(std::vector<ROWOWCellRect> const& rects, int32 margin); // A rectangle with no size is never listed
    bool IsBuilt() const { return BlocksX > 0 && BlocksY > 0; }
    void GetCandidates(int32 cellX, int32 cellY, uint16 const*& beginOut, uint16 const*& endOut) const
    {
        int32 blockX = std::clamp((cellX >> BLOCK_SHIFT) - MinBlockX, 0, BlocksX - 1);
        int32 blockY = std::clamp((cellY >> BLOCK_SHIFT) - MinBlockY, 0, BlocksY - 1);
        size_t blockIndex = size_t(blockY) * size_t(BlocksX) + size_t(blockX);
        beginOut = Entries.data() + BlockStarts[blockIndex];
        endOut = Entries.data() + BlockStarts[blockIndex + 1];
    }
};

// A stitched map member's own cells in a stitched map's grid (mod_rowow_map_grid's row with its PartMapKey): its GAT at its offset there
struct ROWOWMapGridPart
{
    uint32 MapKey = 0; // The part's map key (ROWOWMapPart::GetMapKey)
    int32 OffsetX = 0;
    int32 OffsetY = 0;
    int32 Width = 0;
    int32 Height = 0;
    std::vector<uint8> Cells;
    std::vector<int16> GroundHeights; // The WoW height on the stitched map, tenths of a yard

    bool HasCell(int32 x, int32 y) const { return x >= OffsetX && y >= OffsetY && x < OffsetX + Width && y < OffsetY + Height; }
};

// The RO cell grid of an RO map (from mod_rowow_map_grid).  RO's x runs against WoW's Y, and RO's y along WoW's X.  A stitched map's is its members'
// own grids (Parts) at their offsets, its gaps walls: a whole grid of Midgard's size (a couple of hundred maps far apart) would be mostly gap
struct ROWOWMapGrid
{
    float OriginX = 0; // WoW position of the corner of cell 0,0
    float OriginY = 0;
    float CellSize = 1.05f; // Yards
    int32 Width = 0; // The GAT: its cells in x and y, two bits a cell (ROWOW_CELL_*), and the height of each cell's ground in tenths of a yard
    int32 Height = 0;
    std::vector<uint8> Cells;
    std::vector<int16> GroundHeights;
    std::vector<ROWOWMapGridPart> Parts; // A stitched map's (its own Cells are empty then)
    ROWOWCellRectIndex PartIndex;

    int32 GetCellX(float worldY) const { return int32(std::floor((OriginY - worldY) / CellSize)); }
    int32 GetCellY(float worldX) const { return int32(std::floor((worldX - OriginX) / CellSize)); }
    float GetCellCenterWorldX(int32 cellY) const { return OriginX + (float(cellY) + 0.5f) * CellSize; }
    float GetCellCenterWorldY(int32 cellX) const { return OriginY - (float(cellX) + 0.5f) * CellSize; }
    bool HasCells() const { return Cells.empty() == false || Parts.empty() == false; }
    bool IsCellOnMap(int32 x, int32 y) const { return x >= 0 && y >= 0 && x < Width && y < Height; }
    ROWOWMapGridPart const* GetPartAt(int32 x, int32 y) const // The member grid holding a stitched map's cell, nullptr in a gap
    {
        if (PartIndex.IsBuilt() == false)
            return nullptr;
        uint16 const* candidate = nullptr;
        uint16 const* candidateEnd = nullptr;
        PartIndex.GetCandidates(x, y, candidate, candidateEnd);
        for (; candidate != candidateEnd; ++candidate)
            if (Parts[*candidate].HasCell(x, y) == true)
                return &Parts[*candidate];
        return nullptr;
    }
    uint8 GetCell(int32 x, int32 y) const // ROWOW_CELL_WALL for one off the map (and in a stitched map's gaps)
    {
        if (IsCellOnMap(x, y) == false)
            return ROWOW_CELL_WALL;
        if (Parts.empty() == false)
        {
            ROWOWMapGridPart const* part = GetPartAt(x, y);
            if (part == nullptr)
                return ROWOW_CELL_WALL;
            int32 partCellIndex = (y - part->OffsetY) * part->Width + (x - part->OffsetX);
            return (part->Cells[partCellIndex / 4] >> ((partCellIndex % 4) * 2)) & 3;
        }
        if (Cells.empty() == true)
            return ROWOW_CELL_WALL;
        int32 cellIndex = y * Width + x;
        return (Cells[cellIndex / 4] >> ((cellIndex % 4) * 2)) & 3;
    }
    bool IsCellWalkable(int32 x, int32 y) const // CELL_CHKPASS and CELL_CHKREACH, but for what stands on the cell
    {
        uint8 cell = GetCell(x, y);
        return cell == ROWOW_CELL_WALKABLE || cell == ROWOW_CELL_WATER;
    }
    bool IsCellShootable(int32 x, int32 y) const { return GetCell(x, y) != ROWOW_CELL_WALL; } // !CELL_CHKWALL
    bool IsCellInGrid(int32 x, int32 y) const // On the map and, on a stitched map, on one of its parts (not in a gap): it has a GAT height
    {
        if (IsCellOnMap(x, y) == false)
            return false;
        return Parts.empty() == false ? GetPartAt(x, y) != nullptr : GroundHeights.empty() == false;
    }
    float GetCellGroundZ(int32 x, int32 y) const // The GAT's height of the cell's center
    {
        if (IsCellOnMap(x, y) == false)
            return 0;
        if (Parts.empty() == false)
        {
            ROWOWMapGridPart const* part = GetPartAt(x, y);
            if (part == nullptr)
                return 0;
            return float(part->GroundHeights[size_t(y - part->OffsetY) * size_t(part->Width) + size_t(x - part->OffsetX)]) * 0.1f;
        }
        if (GroundHeights.empty() == true)
            return 0;
        return float(GroundHeights[size_t(y) * size_t(Width) + size_t(x)]) * 0.1f;
    }
};

// A monster's steal state (mob_data's state.steal_flag and state.steal_coin_flag): the steal tries made on it, UCHAR_MAX once it can't be
// stolen from any more (one item per monster), and whether its zeny was stolen.  Kept on the creature as "ROWOWStealState" for one life;
// only its map's thread touches it
struct ROWOWStealState : public DataMap::Base
{
    uint8 StealFlag = 0;
    bool IsStealCoinFlag = false;
};

// A monster's Soul Exhale state (mob_data's state.soul_change_flag): a Professor already took its SP.  Kept on the creature as
// "ROWOWSoulChangeState" for one life; only its map's thread touches it
struct ROWOWSoulChangeState : public DataMap::Base
{
    bool IsSoulChangeFlag = false;
};

// A copy of one Ragnarok WorldData table, the rAthena pre-renewal data the RO rules read (from a mod_rowow_db_* table, which the converter
// replaces whole).  Rows are in rAthena's load order and every cell is text, empty for none.  A cell is a scalar, a map ("Key=Value,..."),
// a list of maps ("Key=Value,...;Key=Value,...;") or a list of scalars ("A;B;"), escaped as the converter's RoWorldDataTable does
struct ROWOWDataTable
{
    std::string TableName;
    std::vector<std::string> ColumnNames;
    std::unordered_map<std::string, int32> ColumnIndexByName;
    std::vector<std::vector<std::string>> Rows;

    // The column's index, or -1 when the table has no such column (rAthena never set that field)
    int32 GetColumnIndex(std::string const& columnName) const;
    std::string const& GetCell(size_t rowIndex, int32 columnIndex) const;
    int64 GetInt(size_t rowIndex, int32 columnIndex, int64 defaultValue) const;

    static std::string UnescapeText(std::string const& text);
    static std::vector<std::pair<std::string, std::string>> ParseMap(std::string const& cell);
    static std::vector<std::vector<std::pair<std::string, std::string>>> ParseMapList(std::string const& cell);
    static std::vector<std::string> ParseTextList(std::string const& cell);
};

#define ROWOW_DATA_TABLE_PREFIX                     "mod_rowow_db_"
#define ROWOW_DATA_TABLE_MOB                        "mod_rowow_db_mob"
#define ROWOW_DATA_TABLE_ITEM                       "mod_rowow_db_item"
#define ROWOW_DATA_TABLE_ITEM_RENEWAL               "mod_rowow_db_item_renewal"
#define ROWOW_DATA_TABLE_ITEM_GROUP                 "mod_rowow_db_item_group"
#define ROWOW_DATA_TABLE_ITEM_COMBO                 "mod_rowow_db_item_combo"
#define ROWOW_DATA_TABLE_REFINE                     "mod_rowow_db_refine"
#define ROWOW_DATA_TABLE_JOB                        "mod_rowow_db_job"
#define ROWOW_DATA_TABLE_STATPOINT                  "mod_rowow_db_statpoint"
#define ROWOW_DATA_TABLE_MAP_FLAG                   "mod_rowow_db_map_flag"
#define ROWOW_DATA_TABLE_BATTLE_CONFIG              "mod_rowow_db_battle_config"
#define ROWOW_DATA_TABLE_CHAR_CONFIG                "mod_rowow_db_char_config"
#define ROWOW_DATA_TABLE_ATTR_FIX                   "mod_rowow_db_attr_fix"
#define ROWOW_DATA_TABLE_SIZE_FIX                   "mod_rowow_db_size_fix"
#define ROWOW_DATA_TABLE_SKILL                      "mod_rowow_db_skill"
#define ROWOW_DATA_TABLE_SKILL_TREE                 "mod_rowow_db_skill_tree"
#define ROWOW_DATA_TABLE_STATUS                     "mod_rowow_db_status"

// clif_misceffect's types (e_notify_effect, ZC_NOTIFY_EFFECT): what the RO client plays on the unit
#define ROWOW_NOTIFYEFFECT_REFINE_FAILURE           2   // EF_REFINEFAIL
#define ROWOW_NOTIFYEFFECT_REFINE_SUCCESS           3   // EF_REFINEOK
#define ROWOW_NOTIFYEFFECT_PHARMACY_SUCCESS         5   // EF_PHARMACY_OK
#define ROWOW_NOTIFYEFFECT_PHARMACY_FAILURE         6   // EF_PHARMACY_FAIL

// The fixed RO spells (200000-200099, the converter's RO_SPELL_ID_* values)
#define ROWOW_SPELL_WORLD_TRAVEL                    200000  // Every character's 10 second cast into the RO world
#define ROWOW_SPELL_BASE_LEVEL_UP                   200001  // RO's base level up effect (the angel and levelup.wav)
#define ROWOW_SPELL_JOB_LEVEL_UP                    200002  // RO's job level up effect
#define ROWOW_SPELL_WEAPON_HIT_SOUND_START          200003  // RO's weapon hit sounds, 200003-200010 (see GetWeaponHitSoundSpellID)
#define ROWOW_SPELL_LIFE_STEAL                      20004   // Warcraft's "Life Steal": the name of the drain cards' heal in the combat log (T1328 point 4)
#define ROWOW_SPELL_USE_ITEM                        200011  // What every usable RO item casts when used, which runs the item's RO script
#define ROWOW_SPELL_TAME                            200012  // What a taming item casts: the use item spell with a target (RO's capture cursor)
#define ROWOW_SPELL_FOLLOWER_ORDER                  200013  // A spot on the ground for a homunculus or mercenary (RO's Alt and click)
#define ROWOW_SPELL_ARROW_ATTACK                    200014  // The arrow flying to the target of a bow attack (a visual-only missile)
#define ROWOW_SPELL_WORLD_RETURN                    200015  // World Return, the old way back: no character has it any more (T1317), its Spell.dbc row stays
#define ROWOW_SPELL_TRAVEL_AZEROTH                  86800   // The core's travel spells (MWWorldTeleport.h), the ways out of Midgard: Azeroth Travel
#define ROWOW_SPELL_TRAVEL_NORRATH                  86801   // Norrath Travel
#define ROWOW_SPELL_TRAVEL_ROGUE_ISLES              86802   // Primal Earth Travel, the villain side's
#define ROWOW_SPELL_TRAVEL_PARAGON_CITY             299900  // Primal Earth Travel, the hero side's (mod-cityofheroes')
#define ROWOW_WORLD_TRAVEL_REQUEST_TIME_IN_MS       15000   // How long the Ragnarok page's Enter button lets the world travel spell start and finish
#define ROWOW_FORM_ENTRY_RETRY_TIME_IN_MS           10000   // MW-DEV chunk R3 (R3-REVIEW S4): how often the session update tries a pending form entry again
// MW-DEV chunk 31-B23 (B23-PLAN 9; design check S3): GainLentExp's answer.
// The E6 rule (fix batch, B23-REVIEW-SERVER S3): only NOT_LOADED lets 37-E6 write the identity's row, and then only (1) relative SQL, `job_exp =
// job_exp + n` and `base_exp = base_exp + n` (never a value read first and written back, never an absolute value), (2) through CharacterDatabase's
// async queue (Execute or a transaction, never a synchronous write), so it lands after any lent commit already queued for that identity (a drop's
// UpdateLentIdentity commit, the swap's) and before the next lent read (L1, L2 and L3 flush the character's queue first; WorkerThreads = 1)
enum ROWOWLentExpResult : uint8
{
    ROWOW_LENT_EXP_CREDITED     = 0, // The body's lent part, made and attached: credited in memory (saved with the character)
    ROWOW_LENT_EXP_HELD         = 1, // The body's own ID, its lent part detached or not made, id 0, the module off or no player: nothing credited, and nothing may be written for it
    ROWOW_LENT_EXP_NOT_LOADED   = 2, // Neither: the identity is not in memory (37-E6 may write its row, by the E6 rule above only)
};
// MW-DEV4 chunk 37-E6 (research 37 spec 4.2, D1941; 37E6-PLAN 2.1): what a PCGainExp award was, for research 37's report to the core
// (Player::AwardBodyExperience; Lane RO feed50: the Secondary is fed a flat 50% of its base and job).  NONE gives the Secondary no share (a resurrection refund, the Mage's gift, a GM's .ro exp: D1941, X14).  KILL, PARTY
// and MVP report as XPSOURCE_MODULE_KILL, SCRIPT (an NPC's getexp) as XPSOURCE_MODULE_QUEST
enum ROWOWExpSource : uint8
{
    ROWOW_EXP_SOURCE_NONE   = 0,
    ROWOW_EXP_SOURCE_KILL   = 1, // A monster kill's own share (MobDead), the homunculus's damage share of its master included
    ROWOW_EXP_SOURCE_PARTY  = 2, // A party's even share (PartyExpShare), each member on its own split
    ROWOW_EXP_SOURCE_MVP    = 3, // The MVP's exp (MobDeadMVP)
    ROWOW_EXP_SOURCE_SCRIPT = 4, // An NPC script's getexp
};
// MW-DEV chunk 31-B23 (B23-PLAN 5.1): where UpdateLentIdentity runs.  The arrival and the swap only derive (the caller's own flow sends: no send inside
// a login or a swap, R7a); the session update refreshes the form and sends the trees.  The swap has flushed already
#define ROWOW_LENT_LOAD_ARRIVAL                     1       // L1: OnPlayerSendInitialPacketsBeforeAddToMap, before EnterROForm
#define ROWOW_LENT_LOAD_SWAP                        2       // L2: SwapIdentityInUse, after the body's rows are read
#define ROWOW_LENT_LOAD_SESSION                     3       // L3: UpdateClassIdentity
#define ROWOW_FORM_REFUSAL_LOG_TIME_IN_MS           60000   // MW-DEV chunk R3 (R3-REVIEW N2): EnterROForm's refusal for the empty or an unlinked identity, at most once per this
#define ROWOW_IDENTITY_NEW_HP_SP                    0x7FFFFFFF // A new identity's HP and SP, past any maximum: full on its first arrival
#define ROWOW_SPELL_ID_FIXED_END                    200099  // The fixed RO spells end here (generated ones follow)
#define ROWOW_SPELL_ID_RO_START                     200000  // RO spells are 200000-248999
#define ROWOW_SPELL_ID_RO_END                       248999
#define ROWOW_SPELL_AUTO_ATTACK                     6603    // WoW's Attack, which the RO form keeps for auto attack
#define ROWOW_SPELL_WARRIOR_BATTLE_STANCE           2457    // A Warrior's stance on leaving the form when the one it came in with isn't known

// The converter's RO item templates (RO_SQL_ITEM_TEMPLATE_ENTRY_START..END): the RO items, the companion carriers and the start bag.  The pre-rewrite
// band, kept only for the world sweep (.mwworld sweep): the module asks the core for an item's world (MWWorlds, MW_WORLD_MIDGARD)
#define ROWOW_ITEM_TEMPLATE_ENTRY_START             200000
#define ROWOW_ITEM_TEMPLATE_ENTRY_END               239999

// The general bags a new identity is given (Nathan 2026-11-02): four of the converter's 24 slot bag, close to RO's 100 inventory entries
#define ROWOW_START_BAG_COUNT                       4

// Which carried set (the backpack, bag slots and bags) a character with an identity had on it (mod_rowow_identity.carried_set).  MW-DEV chunk W3b
// (research 19 option B, D580): no carried set is swapped any more; the column is a record, written back as it was read (RecordedCarriedSet), and only
// the carried-set cut (ROWOW_CarriedSetCut.cpp) and the login's refusal of an identity it could not cut read it
#define ROWOW_CARRIED_SET_NONE                      0       // None set apart yet: an identity from before the sets were, its RO items mixed in
#define ROWOW_CARRIED_SET_WOW                       1       // The character's own, the form's put away
#define ROWOW_CARRIED_SET_RO                        2       // The RO form's, the character's own put away
// mod_rowow_identity_carried_migration.outcome: 1 cut whole, 2 cut with rows left out, 3 state 0 with put away rows copied (the cut, W3a), and
// MW-DEV chunk W3b (plan 5.2): 4 made after the cut (a new identity's marker, written with its first save; a reset's, W3b phase B)
#define ROWOW_CARRIED_CUT_OUTCOME_MADE_AFTER_CUT    4

// The items the skills make or use by ID (rAthena's ITEMID_*)
#define ROWOW_ITEMID_HOLY_WATER                     523
#define ROWOW_ITEMID_MERCENARY_RED_POTION           12184
#define ROWOW_ITEMID_MERCENARY_BLUE_POTION          12185
#define ROWOW_ITEMID_M_CENTER_POTION                12241
#define ROWOW_ITEMID_M_AWAKENING_POTION             12242
#define ROWOW_ITEMID_M_BERSERK_POTION               12243
#define ROWOW_ITEMID_EMPTY_BOTTLE                   713
#define ROWOW_ITEMID_STONE                          7049
#define ROWOW_ITEMID_FRAGMENT_OF_CRYSTAL            7321    // ITEMID_FRAGMENT_OF_CRYSTAL: what a Wizard's spirit link pays to get past Kaite
#define ROWOW_ITEMID_POISON_BOTTLE                  678     // ITEMID_POISON_BOTTLE: what Create Deadly Poison makes and Enchant Deadly Poison uses

// rAthena's job IDs (e_job in mmo.hpp)
#define ROWOW_JOB_NOVICE                            0
#define ROWOW_JOB_ACOLYTE                           4
#define ROWOW_JOB_THIEF                             6
#define ROWOW_JOB_MONK                              15
#define ROWOW_JOB_BARD                              19
#define ROWOW_JOB_DANCER                            20
#define ROWOW_JOB_SUPER_NOVICE                      23
#define ROWOW_JOB_GUNSLINGER                        24
#define ROWOW_JOB_NINJA                             25
#define ROWOW_JOB_NOVICE_HIGH                       4001
#define ROWOW_JOB_ACOLYTE_HIGH                      4005
#define ROWOW_JOB_CHAMPION                          4016
#define ROWOW_JOB_CLOWN                             4020
#define ROWOW_JOB_GYPSY                             4021
#define ROWOW_JOB_TAEKWON                           4046
#define ROWOW_JOB_STAR_GLADIATOR                    4047
#define ROWOW_JOB_SOUL_LINKER                       4049
#define ROWOW_JOB_UPPER_START                       4001    // Novice_High, the first transcendent job
#define ROWOW_JOB_UPPER_END                         4022    // Paladin2, the last
#define ROWOW_JOB_BABY                              4023    // The Baby Novice
#define ROWOW_JOB_BABY_ACOLYTE                      4027
#define ROWOW_JOB_BABY_MONK                         4038
#define ROWOW_JOB_BABY_BARD                         4042
#define ROWOW_JOB_BABY_DANCER                       4043
#define ROWOW_JOB_SUPER_BABY                        4045

// RO equipment positions (rAthena's EQP_* bits, which item_db's Locations and start_items_pre use)
#define ROWOW_EQUIP_POSITION_HEAD_LOW               0x0001
#define ROWOW_EQUIP_POSITION_HAND_R                 0x0002  // Weapon
#define ROWOW_EQUIP_POSITION_GARMENT                0x0004
#define ROWOW_EQUIP_POSITION_ACC_L                  0x0008
#define ROWOW_EQUIP_POSITION_ARMOR                  0x0010
#define ROWOW_EQUIP_POSITION_HAND_L                 0x0020  // Shield
#define ROWOW_EQUIP_POSITION_SHOES                  0x0040
#define ROWOW_EQUIP_POSITION_ACC_R                  0x0080
#define ROWOW_EQUIP_POSITION_HEAD_TOP               0x0100
#define ROWOW_EQUIP_POSITION_HEAD_MID               0x0200
#define ROWOW_EQUIP_POSITION_COSTUME_HEAD_TOP       0x0400  // The costume positions only change the look (renewal's, for the post-renewal looks)
#define ROWOW_EQUIP_POSITION_COSTUME_HEAD_MID       0x0800
#define ROWOW_EQUIP_POSITION_COSTUME_HEAD_LOW       0x1000
#define ROWOW_EQUIP_POSITION_COSTUME_GARMENT        0x2000
#define ROWOW_EQUIP_POSITION_AMMO                   0x8000
#define ROWOW_EQUIP_POSITION_ARMS                   (ROWOW_EQUIP_POSITION_HAND_R | ROWOW_EQUIP_POSITION_HAND_L)
#define ROWOW_EQUIP_POSITION_ACC                    (ROWOW_EQUIP_POSITION_ACC_L | ROWOW_EQUIP_POSITION_ACC_R)
#define ROWOW_EQUIP_POSITION_COSTUME                (ROWOW_EQUIP_POSITION_COSTUME_HEAD_TOP | ROWOW_EQUIP_POSITION_COSTUME_HEAD_MID | ROWOW_EQUIP_POSITION_COSTUME_HEAD_LOW | ROWOW_EQUIP_POSITION_COSTUME_GARMENT)
// The worn items' slots in world ROWOW_MAP_WORLD's equipment (ROWOW_WorldEquipment.cpp): slot n is position bit n
#define ROWOW_WORN_SLOT_COUNT                       16
// The client's container id for it (FrameXML WORLD_EQUIPMENT_CONTAINER_FIRST + world - 1), as the ROWOW* addon messages name a bag
#define ROWOW_CLIENT_BAG_WORN                       61
// MW-DEV4 chunk R8b-4 (R8b-PLAN 3.4): the client's name for the stock equipment slots in the card and refine lists (INVENTORY_SLOT_BAG_0; slot = inventory
// slot id, from 1); a class container's place is MW_CLASS_EQUIPMENT_LUA_CONTAINER + class slot, slot = group + 1
#define ROWOW_CLIENT_BAG_STOCK_EQUIPMENT            255
// MW-DEV4 chunk R8b-1 (R8b-PLAN section 2; R15e E1, D760, T810): a Ragnarok class's equipment groups (the core's stage 8 groups, Player.h
// MW_EQUIP_GROUP_*): Head 0, Neck 1, Shoulder 2, Chest 4, Feet 7, Trinket 1 and 2 (12, 13), Back 14, Main Hand 15, Off Hand 16 and Ammunition 21 (R8a's
// group, no stock slot: its item is in effect in the class's container, Player::GetClassContainerItemInEffect).  The same for every job (E4 is the job's
// rule).  ROWOWMod::GetROClassEquipmentGroupMask is what the world handler answers: 0 until R8a, and while it is 0 the worn index is built from world
// equipment as before.  MW-DEV4 chunk R8b-3 (E1): this mask from R8b-3 on (core lane/r8a 78e893809: groups, covered groups, group 21)
#define ROWOW_EQUIP_GROUP_MASK                      0x0021F097u
#define ROWOW_EQUIP_GROUP_AMMO                      21
#define ROWOW_EQUIP_GROUP_NONE                      0xFF
// PCUnequipItem's flags past rAthena's (1 recalculates the status, 2 sends nothing, 4 keeps the ammo): 8 the player asked (refused when the bags
// have no room, never mailed; MW-DEV4 chunk R8b-6: no sender left since .ro takeoff and the world-1 drag went, design check N2: its branches in
// PCUnequipItem are kept for a later cleanup), 16 the item stays in its slot for the caller (who destroys, mails or changes it)
#define ROWOW_UNEQUIP_ASKED                         8
#define ROWOW_UNEQUIP_IN_PLACE                      16

// What pc_isequip says of equipping an item (e_ITEM_EQUIP_ACK)
#define ROWOW_EQUIP_ACK_OK                          0
#define ROWOW_EQUIP_ACK_FAIL                        1
#define ROWOW_EQUIP_ACK_FAIL_LEVEL                  2
// MW-DEV4 chunk R8b-2 (R8b-PLAN 3.1): ROWOWMod::GetROWearRuleResult's own answer, never sent: the Super Novice spirit passes the item at once, before
// the level, gender, broken, ammo and job checks (pc_isequip's early return)
#define ROWOW_EQUIP_ACK_SPIRIT_PASS                 3

// MW-DEV4 chunk R8b-2 (R8b-PLAN 3.1, 3.5): while one is open for a player, the module's own equip/unequip gate (OnPlayerCanEquipItem,
// OnPlayerCanUnequipItem: ROWOWMod::CanEquipROItemFromCore, CanUnequipROItemFromCore) lets everything through, so the module's forced take-offs
// (strips, breaks, rebirth, what an equip displaces: PCUnequipItem without ROWOW_UNEQUIP_ASKED) are never refused by its own PCCantAct gate.  A depth
// (scopes nest: PCEquipItem's take-offs), in the player's own CustomData entry (not the identity, which a swap or a reset erases).  The player's thread
struct ROWOWForcedEquipState : public DataMap::Base
{
    uint32 Depth = 0;
};
class ROWOWForcedEquipScope
{
public:
    explicit ROWOWForcedEquipScope(Player* player);
    ~ROWOWForcedEquipScope();
    ROWOWForcedEquipScope(ROWOWForcedEquipScope const&) = delete;
    ROWOWForcedEquipScope& operator=(ROWOWForcedEquipScope const&) = delete;
    static bool IsOpen(Player const* player);
private:
    Player* _player;
};

// An RO item's own state (refine level, broken, unidentified) is in its permanent enchantment: the converter's fixed enchantments from
// 8000 (RO_DBCID_SPELLITEMENCHANTMENT_ITEM_STATE_*), 8000 plus the refine level, plus 16 when broken, plus 32 when unidentified
#define ROWOW_ITEM_STATE_ENCHANTMENT_START          8000
#define ROWOW_ITEM_STATE_REFINE_MASK                0x0F
#define ROWOW_ITEM_STATE_BROKEN                     16
#define ROWOW_ITEM_STATE_UNIDENTIFIED               32
#define ROWOW_ITEM_STATE_COUNT                      64

// A forged weapon (rAthena's card[0] CARD0_FORGE, card[1] (star crumbs * 5) << 8 | element) keeps its Star Crumbs and element stone in its
// first card slot's enchantment, the converter's fixed enchantments from 8064 (RO_DBCID_SPELLITEMENCHANTMENT_FORGE_*): 8064 plus five times
// the Star Crumbs (0-3) plus the stone (0 none, 1 Flame Heart, 2 Mystic Frozen, 3 Rough Wind, 4 Great Nature).  Its smith is the item's creator
#define ROWOW_ITEM_FORGE_ENCHANTMENT_START          8064
#define ROWOW_ITEM_FORGE_ELEMENT_COUNT              5
#define ROWOW_ITEM_FORGE_ENCHANTMENT_COUNT          20

// RO weapon types (rAthena's weapon_type in pc.hpp)
#define ROWOW_WEAPON_TYPE_FIST                      0
#define ROWOW_WEAPON_TYPE_DAGGER                    1
#define ROWOW_WEAPON_TYPE_1HSWORD                   2
#define ROWOW_WEAPON_TYPE_2HSWORD                   3
#define ROWOW_WEAPON_TYPE_1HSPEAR                   4
#define ROWOW_WEAPON_TYPE_2HSPEAR                   5
#define ROWOW_WEAPON_TYPE_1HAXE                     6
#define ROWOW_WEAPON_TYPE_2HAXE                     7
#define ROWOW_WEAPON_TYPE_MACE                      8
#define ROWOW_WEAPON_TYPE_2HMACE                    9
#define ROWOW_WEAPON_TYPE_STAFF                     10
#define ROWOW_WEAPON_TYPE_BOW                       11
#define ROWOW_WEAPON_TYPE_KNUCKLE                   12
#define ROWOW_WEAPON_TYPE_MUSICAL                   13
#define ROWOW_WEAPON_TYPE_WHIP                      14
#define ROWOW_WEAPON_TYPE_BOOK                      15
#define ROWOW_WEAPON_TYPE_KATAR                     16
#define ROWOW_WEAPON_TYPE_REVOLVER                  17
#define ROWOW_WEAPON_TYPE_RIFLE                     18
#define ROWOW_WEAPON_TYPE_GATLING                   19
#define ROWOW_WEAPON_TYPE_SHOTGUN                   20
#define ROWOW_WEAPON_TYPE_GRENADE                   21
#define ROWOW_WEAPON_TYPE_2HSTAFF                   23
#define ROWOW_WEAPON_TYPE_MAX                       24      // MAX_WEAPON_TYPE; the dual wield types follow
#define ROWOW_WEAPON_TYPE_DOUBLE_DD                 25      // Two daggers
#define ROWOW_WEAPON_TYPE_DOUBLE_SS                 26      // Two swords
#define ROWOW_WEAPON_TYPE_DOUBLE_AA                 27      // Two axes
#define ROWOW_WEAPON_TYPE_DOUBLE_DS                 28      // Dagger and sword
#define ROWOW_WEAPON_TYPE_DOUBLE_DA                 29      // Dagger and axe
#define ROWOW_WEAPON_TYPE_DOUBLE_SA                 30      // Sword and axe

// The six stats, in rAthena's order (PARAM_STR..PARAM_LUK)
#define ROWOW_STAT_STR                              0
#define ROWOW_STAT_AGI                              1
#define ROWOW_STAT_VIT                              2
#define ROWOW_STAT_INT                              3
#define ROWOW_STAT_DEX                              4
#define ROWOW_STAT_LUK                              5
#define ROWOW_STAT_COUNT                            6
#define ROWOW_STAT_MAX_RAISE                        99      // The most one raise asks for (the stat cap stops it sooner)
#define ROWOW_IDENTITY_ACTION_BUTTON_COUNT          144     // MAX_ACTION_BUTTONS
#define ROWOW_ATTACK_TYPE_COUNT                     3       // MAX_ATTACK (the main hand, off hand and ranged attack times)

// RO elements, sizes, races and monster classes (rAthena's e_element, e_size, e_race and e_classAE)
#define ROWOW_ELEMENT_NEUTRAL                       0
#define ROWOW_ELEMENT_WATER                         1
#define ROWOW_ELEMENT_EARTH                         2
#define ROWOW_ELEMENT_FIRE                          3
#define ROWOW_ELEMENT_WIND                          4
#define ROWOW_ELEMENT_POISON                        5
#define ROWOW_ELEMENT_HOLY                          6
#define ROWOW_ELEMENT_DARK                          7
#define ROWOW_ELEMENT_GHOST                         8
#define ROWOW_ELEMENT_UNDEAD                        9
#define ROWOW_ELEMENT_COUNT                         10      // ELE_ALL
#define ROWOW_ELEMENT_LEVEL_MAX                     4
#define ROWOW_SIZE_SMALL                            0
#define ROWOW_SIZE_MEDIUM                           1
#define ROWOW_SIZE_BIG                              2
#define ROWOW_SIZE_COUNT                            3
#define ROWOW_RACE_FORMLESS                         0
#define ROWOW_RACE_UNDEAD                           1
#define ROWOW_RACE_BRUTE                            2
#define ROWOW_RACE_PLANT                            3
#define ROWOW_RACE_INSECT                           4
#define ROWOW_RACE_FISH                             5
#define ROWOW_RACE_DEMON                            6
#define ROWOW_RACE_DEMIHUMAN                        7
#define ROWOW_RACE_ANGEL                            8
#define ROWOW_RACE_DRAGON                           9
#define ROWOW_RACE_PLAYER_HUMAN                     10
#define ROWOW_RACE_PLAYER_DORAM                     11
#define ROWOW_CLASS_NORMAL                          0
#define ROWOW_CLASS_BOSS                            1
#define ROWOW_CLASS_GUARDIAN                        2
#define ROWOW_CLASS_BATTLEFIELD                     3
#define ROWOW_CLASS_EVENT                           4
// The race groups (rAthena's e_race2, mob_db's RaceGroups) up to the last pre-renewal monsters use; RC2_NONE is 0
#define ROWOW_RACE2_MAX                             14
inline constexpr char const* Race2Names[ROWOW_RACE2_MAX] = { "None", "Goblin", "Kobold", "Orc", "Golem", "Guardian", "Ninja", "Gvg", "Battlefield",
    "Treasure", "Biolab", "Manuk", "Splendide", "Scaraba" };

// The "all" entries of the bonus tables, and the tables' sizes (RC_ALL/RC_MAX, ELE_ALL/ELE_MAX, SZ_ALL/SZ_MAX, CLASS_ALL/CLASS_MAX)
#define ROWOW_RACE_ALL                              12
#define ROWOW_RACE_MAX                              13
#define ROWOW_ELEMENT_ALL                           10
#define ROWOW_ELEMENT_MAX                           11
#define ROWOW_SIZE_ALL                              3
#define ROWOW_SIZE_MAX                              4
#define ROWOW_CLASS_ALL                             5
#define ROWOW_CLASS_MAX                             6

// Whose a bonus is while an item's script runs (rAthena's e_lr_flag): the right hand, a left-hand weapon, the ammo, or a shield
#define ROWOW_LR_FLAG_NONE                          0
#define ROWOW_LR_FLAG_WEAPON                        1
#define ROWOW_LR_FLAG_ARROW                         2
#define ROWOW_LR_FLAG_SHIELD                        3

#define ROWOW_MAX_REFINE                            10
#define ROWOW_MAX_SLOTS                             4       // Card slots on an item

// The monster modes (rAthena's e_mode bits)
#define ROWOW_MODE_CANMOVE                          0x0000001
#define ROWOW_MODE_LOOTER                           0x0000002
#define ROWOW_MODE_AGGRESSIVE                       0x0000004
#define ROWOW_MODE_ASSIST                           0x0000008
#define ROWOW_MODE_CASTSENSORIDLE                   0x0000010
#define ROWOW_MODE_NORANDOMWALK                     0x0000020
#define ROWOW_MODE_NOCAST                           0x0000040
#define ROWOW_MODE_CANATTACK                        0x0000080
#define ROWOW_MODE_CASTSENSORCHASE                  0x0000200
#define ROWOW_MODE_CHANGECHASE                      0x0000400
#define ROWOW_MODE_ANGRY                            0x0000800
#define ROWOW_MODE_CHANGETARGETMELEE                0x0001000
#define ROWOW_MODE_CHANGETARGETCHASE                0x0002000
#define ROWOW_MODE_TARGETWEAK                       0x0004000
#define ROWOW_MODE_RANDOMTARGET                     0x0008000
#define ROWOW_MODE_IGNORE_MELEE                     0x0010000
#define ROWOW_MODE_IGNORE_MAGIC                     0x0020000
#define ROWOW_MODE_IGNORE_RANGED                    0x0040000
#define ROWOW_MODE_MVP                              0x0080000
#define ROWOW_MODE_IGNORE_MISC                      0x0100000
#define ROWOW_MODE_KNOCKBACK_IMMUNE                 0x0200000
#define ROWOW_MODE_TELEPORTBLOCK                    0x0400000
#define ROWOW_MODE_FIXEDITEMDROP                    0x1000000
#define ROWOW_MODE_DETECTOR                         0x2000000
#define ROWOW_MODE_STATUS_IMMUNE                    0x4000000
#define ROWOW_MODE_SKILL_IMMUNE                     0x8000000
#define ROWOW_MODE_PC                               0x000B7FF // A player's modes: MD_MASK less the monster-only ones (status_calc_pc_)

// rAthena's object types (BL_*), as the battle config values name them
#define ROWOW_BL_PC                                 0x0001
#define ROWOW_BL_MOB                                0x0002
#define ROWOW_BL_HOM                                0x0008  // A homunculus
#define ROWOW_BL_MER                                0x0010  // A mercenary

// An attack's kind and reach (rAthena's e_battle_flag), how the client shows it (e_damage_type), and what came of it (damage_lv)
#define ROWOW_BF_WEAPON                             0x0001
#define ROWOW_BF_MAGIC                              0x0002
#define ROWOW_BF_MISC                               0x0004
#define ROWOW_BF_SHORT                              0x0010
#define ROWOW_BF_LONG                               0x0040
#define ROWOW_BF_SKILL                              0x0100
#define ROWOW_BF_NORMAL                             0x0200
#define ROWOW_BF_WEAPONMASK                         0x000F
#define ROWOW_BF_RANGEMASK                          0x00F0
#define ROWOW_BF_SKILLMASK                          0x0F00
#define ROWOW_DMG_NORMAL                            0
#define ROWOW_DMG_MULTI_HIT                         8
#define ROWOW_DMG_CRITICAL                          10
#define ROWOW_DMG_LUCY_DODGE                        11
#define ROWOW_ATK_NONE                              0       // No attack (no ammo)
#define ROWOW_ATK_LUCKY                             1       // Perfect dodge
#define ROWOW_ATK_FLEE                              2       // Missed (FLEE)
#define ROWOW_ATK_MISS                              3       // Hit for nothing
#define ROWOW_ATK_BLOCK                             4
#define ROWOW_ATK_DEF                               5       // Hit

// battle_calc_base_damage's flags (rAthena's e_base_damage_flag)
#define ROWOW_BDMG_NONE                             0x0000
#define ROWOW_BDMG_CRIT                             0x0001
#define ROWOW_BDMG_ARROW                            0x0002
#define ROWOW_BDMG_MAGIC                            0x0004
#define ROWOW_BDMG_NOSIZE                           0x0008


#define ROWOW_MAX_LEVEL_BASE_EXP                    99999999    // rAthena's MAX_LEVEL_BASE_EXP, the base exp kept at the max level
#define ROWOW_MAX_LEVEL_JOB_EXP                     999999999   // MAX_LEVEL_JOB_EXP
#define ROWOW_DAMAGE_LOG_SIZE                       20          // DAMAGELOG_SIZE, the attackers a monster remembers

// A pre-renewal job: its rAthena name and the values of rAthena's job database it has (from mod_rowow_db_job)
struct ROWOWJob
{
    uint16 JobID = 0;
    std::string Name; // rAthena's (like Swordman_High), the job database's key
    std::string IllusionJobKey; // The RO illusion of the job (mod_rowow_illusion JobKey, like swordman)
    bool IsUpper = false; // Transcendent (rAthena's JOBL_UPPER)
    bool IsBaby = false; // A Baby job (rAthena's JOBL_BABY)
    uint16 NormalJobID = 0; // A Baby job's job (its class_ less JOBL_BABY: Baby_Monk's Monk), the job itself for the others
    // MW-DEV T1291: the client's Meta page counts on 99 for every job of a Ragnarok class (its bar to the next Meta point: CLIMB_TOP in
    // Interface/FrameXML/MWProgressionMeta.lua), as no packet carries it.  Change this, or MaxBaseLevel in mod_rowow_db_job, only with it
    uint32 MaxBaseLevel = 99;
    uint32 MaxJobLevel = 10;
    std::vector<uint32> BaseHPByLevel; // Index is the base level less 1
    std::vector<uint32> BaseSPByLevel;
    std::vector<uint64> BaseExpByLevel; // The exp from each level to the next
    std::vector<uint64> JobExpByLevel;
    std::vector<std::array<int32, ROWOW_STAT_COUNT>> BonusStatsByJobLevel; // The job's stat bonus at each job level (index is the level less 1)
    int32 BaseASPDByWeaponType[ROWOW_WEAPON_TYPE_MAX]; // Attack motion with each weapon type, 2000 (no attacks) for those it can't use
    int32 ItemJobIndex = -1; // The item_db Jobs name it uses items as (ROWOWItemJobNames), -1 for none
    int32 FirstJobID = -1; // A second job's first job, as a normal job (rAthena's MAPID_FIRSTMASK of a JOBL_2 job), -1 for the others

    ROWOWJob() { std::fill(std::begin(BaseASPDByWeaponType), std::end(BaseASPDByWeaponType), 2000); }
};

// rAthena's item types (e_item_types)
#define ROWOW_ITEM_TYPE_HEALING                     0
#define ROWOW_ITEM_TYPE_USABLE                      2
#define ROWOW_ITEM_TYPE_ETC                         3
#define ROWOW_ITEM_TYPE_ARMOR                       4
#define ROWOW_ITEM_TYPE_WEAPON                      5
#define ROWOW_ITEM_TYPE_CARD                        6
#define ROWOW_ITEM_TYPE_PETEGG                      7
#define ROWOW_ITEM_TYPE_PETARMOR                    8
#define ROWOW_ITEM_TYPE_AMMO                        10
#define ROWOW_ITEM_TYPE_DELAYCONSUME                11
#define ROWOW_ITEM_TYPE_CASH                        18

// item_db's job classes (rAthena's e_item_job): which tiers of a job may use an item.  Pre-renewal has the normal and upper ones
#define ROWOW_ITEM_CLASS_NORMAL                     0x01
#define ROWOW_ITEM_CLASS_UPPER                      0x02
#define ROWOW_ITEM_CLASS_BABY                       0x04
#define ROWOW_ITEM_CLASS_ALL                        0xFF

// item_db's genders (rAthena's e_sex)
#define ROWOW_GENDER_FEMALE                         0
#define ROWOW_GENDER_MALE                           1
#define ROWOW_GENDER_BOTH                           2

// item_db's Jobs names, whose bit in an item's JobMask is their index here (the jobs a pre-renewal job counts as, ROWOWJob::ItemJobIndex)
#define ROWOW_ITEM_JOB_COUNT                        25
#define ROWOW_ITEM_JOB_ALL                          ((uint64(1) << ROWOW_ITEM_JOB_COUNT) - 1)
extern char const* const ROWOWItemJobNames[ROWOW_ITEM_JOB_COUNT];

// What an RO item is to the RO rules (from mod_rowow_db_item, and mod_rowow_db_item_renewal for the post-renewal looks)
#define ROWOW_AMMO_TYPE_NONE                        0
#define ROWOW_AMMO_TYPE_ARROW                       1       // rAthena's e_ammo_type
#define ROWOW_AMMO_TYPE_BULLET                      3
#define ROWOW_AMMO_TYPE_SHELL                       4
#define ROWOW_AMMO_TYPE_GRENADE                     5
struct ROWOWItem
{
    uint32 ItemID = 0; // item_db Id
    uint32 ItemTemplateID = 0;
    uint8 Type = ROWOW_ITEM_TYPE_ETC; // ROWOW_ITEM_TYPE_*
    bool IsWeapon = false;
    bool IsArmor = false;
    bool IsAmmo = false;
    bool IsRenewal = false; // A stat-less post-renewal look
    bool IsDelayConsume = false; // Used up by what its script does, not when used (the Magnifier)
    bool IsNoUseSitting = false; // Can't be used sitting (item_db's NoUse Sitting)
    bool IsContainer = false; // A box, which needs room in the bags (item_db's Container flag)
    bool IsDeadBranch = false;
    bool IsRefineable = false;
    uint64 JobMask = ROWOW_ITEM_JOB_ALL; // The item_db Jobs that may use it (bits by ROWOWItemJobNames)
    uint8 ClassMask = ROWOW_ITEM_CLASS_ALL; // ROWOW_ITEM_CLASS_*
    uint8 Gender = ROWOW_GENDER_BOTH;
    uint32 EquipLevelMin = 0;
    uint32 EquipLevelMax = 0;
    uint32 DelayDuration = 0; // How long after using it before another of it can be used, in milliseconds
    uint8 Slots = 0; // Card slots
    std::shared_ptr<ROWOWScript> UseScript; // A usable item's Script, compiled
    std::shared_ptr<ROWOWScript> BonusScript; // Worn equipment's, a card's or ammo's Script, run by every status calculation
    std::shared_ptr<ROWOWScript> EquipScript; // Run when it's put on, and UnEquipScript when it's taken off
    std::shared_ptr<ROWOWScript> UnEquipScript;
    uint32 CardEnchantmentID = 0; // A card's enchantment, which marks it compounded in an item's card slot
    uint8 WeaponType = ROWOW_WEAPON_TYPE_FIST;
    uint8 AmmoType = ROWOW_AMMO_TYPE_NONE;
    uint32 Locations = 0; // ROWOW_EQUIP_POSITION_* where it's worn
    int32 Attack = 0;
    int32 Defense = 0;
    int32 Range = 0;
    int32 WeaponLevel = 0;
    int32 Weight = 0; // In tenths
    int32 Buy = 0; // The NPC shops' price (zeny)
    bool IsNoTrade = false; // item_db's Trade restrictions read (itemdb_cantrade, itemdb_cansell, itemdb_cancartstore, itemdb_canstore, itemdb_canguildstore, itemdb_canmail, itemdb_canauction)
    bool IsBuyingStore = false; // flag.buyingstore: a buying store may ask for it
    bool IsNoSell = false;
    bool IsNoCart = false;
    bool IsNoStorage = false;
    bool IsNoGuildStorage = false;
    bool IsNoMail = false;
    bool IsNoAuction = false;
    std::vector<std::string> HatEffectNames; // The hat effects (HAT_EF_*, in upper case) it shows while worn (only the post-renewal looks have them)
};

// An item group (rAthena's item_group_db, by its name without IG_): its subgroups, each giving one item picked at random, or all of them
#define ROWOW_ITEM_GROUP_ALGORITHM_SHAREDPOOL       0       // item_group_db's Algorithm (e_group_algorithm_type)
#define ROWOW_ITEM_GROUP_ALGORITHM_ALL              1
#define ROWOW_ITEM_GROUP_ALGORITHM_RANDOM           2
#define ROWOW_ITEM_GROUP_ALGORITHM_DROP             3
struct ROWOWItemGroupEntry
{
    uint32 ItemID = 0;
    uint32 Rate = 0;
    uint32 Given = 0; // How often a shared pool has given it out since it last filled up
};
struct ROWOWItemSubGroup
{
    uint8 Algorithm = ROWOW_ITEM_GROUP_ALGORITHM_SHAREDPOOL;
    std::vector<ROWOWItemGroupEntry> Entries;
    uint32 TotalRate = 0;
    uint32 TotalGiven = 0;
};
struct ROWOWItemGroup
{
    std::map<uint32, ROWOWItemSubGroup> SubGroupsByID;
};

// An item combo (item_combos): worn together, the items give the combo's bonuses too
struct ROWOWItemCombo
{
    std::vector<uint32> ItemIDs;
    std::shared_ptr<ROWOWScript> Script;
};

// The refine bonuses (refine.yml) of armor (type 0) and each weapon level (1-4): the bonus and the random overrefine bonus, in hundredths
#define ROWOW_REFINE_TYPE_COUNT                     5
#define ROWOW_REFINE_COST_NORMAL                    0       // e_refine_cost_type: REFINE_COST_NORMAL, REFINE_COST_OVER10, REFINE_COST_ENRICHED
#define ROWOW_REFINE_COST_ENRICHED                  2
#define ROWOW_REFINE_COST_COUNT                     3
struct ROWOWRefineBonus
{
    int32 Bonus = 0;
    int32 RandomBonus = 0;
    int32 Chance = 0; // The normal refine's chance to reach this level, in 10000 (REFINE_COST_NORMAL's)
    bool HasCost[ROWOW_REFINE_COST_COUNT] = { }; // The refiners' costs by REFINE_COST_* (s_refine_cost): whether there's one, its chance in 10000,
    int32 CostChances[ROWOW_REFINE_COST_COUNT] = { }; // its zeny and its material (item_db Id)
    int32 CostPrices[ROWOW_REFINE_COST_COUNT] = { };
    uint32 CostMaterialIDs[ROWOW_REFINE_COST_COUNT] = { };
};

// A recipe of produce_db (s_skill_produce_db): what it makes, its item level (1-3 weapon levels, 11-20 cooking, 21 smelting, 22 brewing, 23
// Elemental Converters), the skill and level it needs, and its materials (an amount of 0 is a guide that must be held but isn't used up)
struct ROWOWProduce
{
    uint32 NameID = 0;
    int32 ItemLevel = 0;
    uint16 RequireSkillID = 0;
    int32 RequireSkillLevel = 0;
    std::vector<std::pair<uint32, int32>> Materials; // item_db Id, amount
};

// The rAthena battle config values (conf/battle) the RO rules use (from mod_rowow_db_battle_config), with rAthena's defaults
// The rates of a kind of item in drops.conf
struct ROWOWDropRateConfig
{
    int32 Rate = 100;
    int32 RateBoss = 100;
    int32 RateMvp = 100;
    int32 Min = 1;
    int32 Max = 10000;
};

struct ROWOWBattleConfig
{
    int32 BaseExpRate = 100;
    int32 JobExpRate = 100;
    bool MultiLevelUp = false;
    int32 MultiLevelUpBase = 0;
    int32 MultiLevelUpJob = 0;
    int32 MaxExpGainRate = 0;
    int32 ExpCalcType = 0;
    int32 ExpBonusAttacker = 25;
    int32 ExpBonusMaxAttacker = 12;
    int32 DeathPenaltyType = 1;
    int32 DeathPenaltyBase = 100;
    int32 DeathPenaltyJob = 100;
    int32 DeathPenaltyMaxLevel = 0;
    int32 HPRate = 100;
    int32 SPRate = 100;
    int32 RestartHPRate = 0;
    int32 RestartSPRate = 0;
    int32 ReviveOnWarp = 0;
    int32 MaxHPLevel99 = 330000;
    int32 MaxHPLevel150 = 660000;
    int32 MaxHP = 1100000;
    int32 MaxSP = 1000000;
    int32 MaxAspdAmotion = 200; // max_aspd as rAthena keeps it once loaded: the shortest attack delay (2000 - max_aspd * 10) * 2
    int32 MaxParameter = 99;
    int32 MaxTransParameter = 99;
    int32 MaxBabyParameter = 80;
    int32 TranscendentStatusPoints = 52; // transcendent_status_points: the status points a change to a transcendent job gives
    int32 DancingWeaponSwitchFix = 1;
    int32 MaxDef = 99;
    int32 OverDefBonus = 0;
    int32 WeaponDefenseType = 0;
    int32 MagicDefenseType = 0;
    int32 PCDamageDelayRate = 100;
    int32 NaturalHealHPInterval = 6000;
    int32 NaturalHealSPInterval = 8000;
    int32 EnableBaseAtk = ROWOW_BL_PC | ROWOW_BL_HOM; // monsters have no base attack
    int32 EnableCritical = ROWOW_BL_PC | ROWOW_BL_MER; // monsters don't crit
    int32 CriticalRate = 100;
    int32 EnablePerfectFlee = ROWOW_BL_PC;
    int32 MobCriticalRate = 100;
    int32 MinHitRate = 5;
    int32 MaxHitRate = 100;
    int32 AgiPenaltyType = 1;
    int32 AgiPenaltyTarget = ROWOW_BL_PC;
    int32 AgiPenaltyCount = 3;
    int32 AgiPenaltyNum = 10;
    int32 VitPenaltyType = 1;
    int32 VitPenaltyTarget = ROWOW_BL_PC;
    int32 VitPenaltyCount = 3;
    int32 VitPenaltyNum = 5;
    int32 AttackAttrNone = ROWOW_BL_MOB | 0x0004 | ROWOW_BL_HOM; // BL_MOB | BL_PET | BL_HOM: their normal attacks are non-elemental
    int32 AttrRecover = 1;
    int32 SkillMinDamage = 0;
    int32 ArrowDecrement = 1;
    int32 AmmoCheckWeapon = 1;
    bool LeftCardfixToRight = false; // left_cardfix_to_right: a left-hand weapon's card bonuses count for the right hand, not its own (the conf's yes)
    int32 MonsterHPRate = 100;
    int32 MvpHPRate = 100;
    int32 MonsterDamageDelayRate = 100;
    int32 MobAI = 0; // monster_ai
    int32 MobChaseRefresh = 32; // monster_chase_refresh
    int32 AssistRange = 11; // assist_range
    int32 LootRange = 12; // loot_range
    int32 ViewRangeRate = 100; // view_range_rate
    int32 ChaseRangeRate = 100; // chase_range_rate
    int32 MonsterActiveEnable = 1; // monster_active_enable
    int32 MobUnlockTime = 2000; // mob_unlock_time
    int32 MobRespawnTime = 1000; // mob_respawn_time
    int32 MobSkillRate = 100; // mob_skill_rate
    int32 MobSkillDelayRate = 100; // mob_skill_delay
    int32 MobMaxSkillLevel = 100; // mob_max_skilllvl
    int32 MobChangeTargetBySkill = 0; // mob_changetarget_byskill
    int32 SlavesInheritMode = 4; // slaves_inherit_mode
    int32 SlavesInheritSpeed = 3; // slaves_inherit_speed
    int32 SlaveStickWithMaster = 0; // slave_stick_with_master
    int32 MonsterClassChangeRecover = 1; // monster_class_change_full_recover
    int32 NpcEmotionBehavior = 0; // npc_emotion_behavior
    int32 MvpExpRate = 100; // mvp_exp_rate
    int32 MvpToLootPriority = 0; // mvp_to_loot_priority
    int32 ItemRateMvp = 100; // item_rate_mvp
    int32 ItemDropMvpMin = 1; // item_drop_mvp_min
    int32 ItemDropMvpMax = 10000; // item_drop_mvp_max
    int32 ItemDropMvpMode = 0; // item_drop_mvp_mode
    int32 MobSpawnVariance = 1; // mob_spawn_variance
    int32 MobSpawnDelay = 100; // mob_spawn_delay
    int32 PlantSpawnDelay = 100; // plant_spawn_delay
    int32 BossSpawnDelay = 100; // boss_spawn_delay
    int32 MobNoPCMoveRate = 100; // mob_nopc_move_rate
    int32 BossNoPCMoveRate = 100; // boss_nopc_move_rate
    int32 MobNoPCIdleSkillRate = 100; // mob_nopc_idleskill_rate
    int32 BossNoPCIdleSkillRate = 100; // boss_nopc_idleskill_rate
    int32 RetaliateToMaster = 1; // retaliate_to_master
    int32 WalkDelayRate = 100; // damage_walk_delay_rate
    int32 PCWalkDelayRate = 20; // pc_damage_walk_delay_rate
    int32 MultihitDelay = 200; // multihit_delay
    int32 MaxWalkPath = 17; // max_walk_path
    int32 MapEdgeSize = 15; // map_edge_size
    int32 SkillWallCheck = 1; // skill_wall_check
    int32 DamageWalkDelay = 0; // damage_walk_delay
    int32 SDelayAttackEnable = 0; // sdelay_attack_enable
    int32 AreaSize = 14; // The cells around a unit it sees (area_size)
    int32 ItemUseInterval = 100;
    int32 AmmoUnequip = 1;
    int32 SkillUpLimit = 1; // player_skillup_limit: a job's skills can't be raised until the jobs before it used their skill points (pc_calc_skilltree_normalize_job)
    int32 SkillFree = 0; // player_skillfree: no skill prerequisites
    int32 QuestSkillLearn = 0; // Quest skills can be learned with skill points
    int32 QuestSkillReset = 0; // A skill reset takes the quest skills away too (without points; with quest_skill_learn they're reset as any skill)
    int32 CastRate = 100; // casting_rate
    int32 CastrateDexScale = 150; // The DEX at which casting is instant
    int32 DelayRate = 100;
    int32 DelayDependOnDex = 0;
    int32 DelayDependOnAgi = 0;
    int32 MinSkillDelayLimit = 100;
    int32 NoSkillDelay = ROWOW_BL_MOB; // Who has no after-cast delay (min_skill_delay_limit instead)
    int32 MaxHeal = 9999;
    int32 MaxHealLv = 11; // From this skill level on, a heal heals max_heal
    int32 DelayBattleDamage = 1; // A hit lands its attack motion after the attack
    int32 KnockbackLeft = 1; // A knockback from the same cell goes east
    int32 SkillrangeByDistance = ROWOW_BL_MOB; // Whose skills are near or far by the distance to the target, not by the skill's range
    int32 SkillrangeFromWeapon = 0; // use_weapon_skill_range
    int32 SkillCasterCheck = 1;
    int32 CardfixMonsterPhysical = 1;
    int32 PathBlownHalt = 1;
    int32 ExpBonusNodamageAttacker = 0;
    int32 HealExp = 0;
    int32 SkillAddRange = 0;
    int32 PCScDefRate = 100; // pc_status_def_rate: how much of a player's status resistance counts
    int32 MobScDefRate = 100;
    int32 PCMaxScDef = 100; // pc_max_status_def: the most resistance there is, in percent
    int32 MobMaxScDef = 100;
    int32 ScCastCancel = 0; // status_cast_cancel: who a stopping status (stun, freeze) stops the cast of (BL_*)
    int32 MaxWalkSpeed = 300; // max_walk_speed: a player's fastest walk, in percent of the default walk speed
    int32 GtbScImmunity = 50; // gtb_sc_immunity: from how much bNoMagicDamage on magic skills stop statuses
    int32 PCCloakCheckType = 1; // player_cloak_check_type: 1 needs a wall, 2 attacking doesn't end it, 4 skills don't
    int32 MonsterCloakCheckType = 4;
    int32 InfiniteEndure = 0; // Whose kind always has endure (BL_*)
    int32 UndeadDetectType = 0; // 0: the undead element, 1: the undead race, 2: either
    int32 DebuffOnLogout = 0; // debuff_on_logout: 1 keeps the debuffs saved over a logout, 2 the buffs
    int32 AutoCounterType = 15; // auto_counter_type: whose Auto Counter is always critical (BL_*)
    int32 EquipNaturalBreakRate = 0;
    int32 EquipSelfBreakRate = 100;
    int32 EquipSkillBreakRate = 100;
    int32 BreakMobEquip = 0; // Whether monsters' "equipment" breaks (their ATK and DEF statuses)
    int32 StormgustKnockback = 1; // Storm Gust pushes back from its center (0: a random way)
    int32 CartRevoKnockback = 1; // Cart Revolution pushes west, as officially
    int32 ArrowShowerKnockback = 1; // Arrow Shower pushes away from where the arrows fall (0: away from the archer)
    int32 PCInvincibleTime = 3000; // player_invincible_time: ms a player can't be targeted after arriving on a map or reviving
    int32 PartyEvenShareBonus = 0; // party_even_share_bonus
    int32 PartyShareType = 0; // party_item_share_type: &1 only items with an owner, &2 round robin
    int32 PartyShowSharePicker = 1; // show_party_share_picker
    int32 ShowPickerItemType = 112; // show_picker.item_type
    int32 PetLegacyFormula = 0; // pet_legacy_formula
    int32 PetCatchRate = 100; // pet_catch_rate
    int32 PetDistanceCheck = 5; // pet_distance_check
    int32 PetHideCheck = 1; // pet_hide_check
    int32 PetRename = 0; // pet_rename
    int32 HomSetting = 0x3D; // hom_setting: ROWOW_HOMSET_*
    int32 HomRename = 0; // hom_rename
    int32 HomDelayResetVaporize = 1; // hom_delay_reset_vaporize (its pre-renewal default)
    int32 HomDelayResetWarp = 1; // hom_delay_reset_warp (its pre-renewal default)
    int32 HomunculusFriendlyRate = 100; // homunculus_friendly_rate
    int32 HomunculusEvoIntimacyNeed = 91100; // homunculus_evo_intimacy_need
    int32 HomunculusEvoIntimacyReset = 1000; // homunculus_evo_intimacy_reset
    int32 HvanExplosionIntimate = 45000; // hvan_explosion_intimate
    int32 HomunculusShowGrowth = 1; // homunculus_show_growth
    int32 HomunculusAutoVapor = 80; // homunculus_auto_vapor
    int32 HomMaxLevel = 99; // homunculus_max_level
    int32 HomunculusStarvingRate = 10; // homunculus_starving_rate
    int32 HomunculusStarvingDelay = 20000; // homunculus_starving_delay
    int32 FeatureHomunculusAutofeed = 1; // feature.homunculus_autofeed
    int32 FeatureHomunculusAutofeedRate = 30; // feature.homunculus_autofeed_rate
    int32 AmotionMinSkillDelay = 1; // amotion_min_skill_delay
    int32 PetFriendlyRate = 100; // pet_friendly_rate
    int32 PetHungryDelayRate = 100; // pet_hungry_delay_rate
    int32 PetUnequipDestroy = 1; // pet_unequip_destroy
    int32 PetWalkSpeed = 1; // pet_walk_speed
    int32 MaxCartWeight = 80000; // In tenths: max_cart_weight (8000) times 10
    int32 VendingMaxValue = 1000000000;
    int32 VendingOverMax = 1; // A sale may take the vendor past the zeny cap (what's over is lost)
    int32 VendingTax = 500; // In hundredths of a percent, on sales of vending_tax_min and up
    int32 VendingTaxMin = 100000000;
    int32 MinNpcVendChatDistance = 3; // No shop or room closer to an NPC
    int32 ChatWarpPortal = 0; // Warp Portals take a player out of a room
    int32 SGAngelSkillRatio = 10; // The chance in 10000 of /doridori's Angel of the Sun, Moon and Star
    int32 TaekwonRankerMinLv = 90;
    int32 FameTaekwonMission = 1;
    int32 FameRefineLv1 = 1;
    int32 FameRefineLv2 = 25;
    int32 FameRefineLv3 = 1000;
    int32 FameForge = 10;
    int32 BlacksmithFameRefineThreshold = 10;
    int32 FamePharmacy3 = 1;
    int32 FamePharmacy5 = 3;
    int32 FamePharmacy7 = 10;
    int32 FamePharmacy10 = 50;
    int32 ProduceItemNameInput = 0x03; // Whose products carry the maker's name: 0x1 forged, 0x2 brewed, 0x8 Holy Water, 0x10 poison bottles, 0x80 others
    int32 SkillStealMaxTries = 0; // How often a monster can be tried (0: until stolen from)
    int32 AutospellCheckRange = 0; // Autospells check their range to the target
    int32 AutospellStacking = 0; // Several autospells of one skill can go off on the same hit
    int32 SkipTeleportLv1Menu = 0; // Teleport level 1 goes without asking (the menu offers only "Random" then)
    int32 BasicSkillCheck = 1; // Basic Skill gates trading, emotions, sitting, parties and the storage
    int32 NaturalHealSkillInterval = 10000; // natural_heal_skill_interval: how often the regen skills heal (ms)
    int32 DevotionLevelDifference = 10; // devotion_level_difference: the base levels a Crusader and the one it devotes itself to may be apart
    int32 DevotionRDamage = 0; // devotion_rdamage: the chance (%) that damage reflected onto a devoted attacker goes to its Crusader
    int32 DevotionRDamageSkillOnly = 1; // devotion_rdamage_skill_only: an inherited Reflect Shield reflects only skills
    int32 DevotionStandupFix = 1; // devotion_standup_fix: a sitting devoted player (and its Crusader) stands up when hit
    int32 BowlingBashArea = 0; // bowling_bash_area: 0 the gutter lines (40x40 squares), 1 without the demi-gutter bug, else a square around the caster
    int32 GxAllHit = 0; // gx_allhit: Grand Cross hits every target in each cell (else each cell hits three times in all)
    int32 SkillEightpathSameCell = 1; // skill_eightpath_same_cell: a path skill (Brandish Spear) also hits on the caster's own cell
    int32 EqSingleTargetReflectable = 1; // eq_single_target_reflectable: Earthquake on one target can be reflected
    int32 MobSlaveKeepTarget = 1; // mob_slave_keep_target: a warped monster keeps its target
    int32 LandProtectorBehavior = 0; // land_protector_behavior: a magic unit fails on Land Protector by the unit's cell (0) or the target's (1)
    int32 DispelSong = 0; // dispel_song: Dispell also ends the songs on a target still in their area
    int32 ComboDelayRate = 100; // combo_delay_rate: the percent of 300 ms a combo's window lasts past its skill's after-cast delay
    int32 FingerOffensiveType = 0; // finger_offensive_type: 0 Throw Spirit Sphere's spheres hit as one attack, 1 one after another
    int32 PlayerSkillPartnerCheck = 1; // player_skill_partner_check: the skills that need partners (B.S. Sacramenti) look for them
    int32 ResurrectionExp = 0; // resurrection_exp: exp the reviver gets from a higher level player revived (in 10000)
    int32 ExpCostRedemptio = 1; // exp_cost_redemptio: the percent of a level's exp Redemptio needs and costs
    int32 ExpCostRedemptioLimit = 5; // exp_cost_redemptio_limit: the players it revives for the cost to be none
    int32 TrapsSetting = 0; // traps_setting: hidden traps (UF_HIDDENTRAP) are hidden nowhere (0), on the PvP maps (1) or everywhere (2)
    int32 MultiTriggerTrap = 0; // multi_trigger_trap: a trap that goes off hits everything on it before it's spent
    int32 SkillRemoveTrapType = 0; // skill_removetrap_type: Remove Trap gives back the trap (0) or every item it was made of (1)
    int32 RefreshSong = 0; // refresh_song: a song's effect on someone who stepped out is renewed on stepping back in, not by its timer
    int32 WeaponProduceRate = 100; // weapon_produce_rate (wp_rate): the percent of a forge's success chance that counts
    int32 PotionProduceRate = 100; // potion_produce_rate (pp_rate): ... of a brew's
    int32 OrideconResearchFix = 0; // oridecon_research_fix: Oridecon Research also helps forge level 3 weapons
    int32 LandSkillLimit = ROWOW_BL_PC | ROWOW_BL_HOM; // land_skill_limit: whose ground skills and summons are limited to their skill's count
    int32 AlchemistSummonSetting = 15; // alchemist_summon_setting: 1 players can hit the plants, 2 the Marine Spheres, 4 one plant kind at a time
    int32 AlchemistSummonReward = 1; // alchemist_summon_reward: 1 Marine Spheres drop their items, 2 the plants too
    int32 FirstAttackLootBonus = 30; // first_attack_loot_bonus: the percent of all the damage the first attacker adds for the loot priority
    int32 FlooritemLifetime = 60000; // flooritem_lifetime: how long an item stays on the ground (ms)
    int32 ItemFirstGetTime = 3000; // item_first_get_time: how long only the top damage dealer can take a drop, then the second too, then the third (ms)
    int32 ItemSecondGetTime = 2000; // item_second_get_time
    int32 ItemThirdGetTime = 2000; // item_third_get_time
    int32 MvpItemFirstGetTime = 10000; // mvp_item_first_get_time: the same for what a boss drops
    int32 MvpItemSecondGetTime = 10000; // mvp_item_second_get_time
    int32 MvpItemThirdGetTime = 2000; // mvp_item_third_get_time
    int32 ItemOnFloor = 1; // item_flooritem_check: an item that can't be dropped is destroyed rather than left on the ground
    int32 MonsterLootType = 0; // monster_loot_type: 1 a looter with 10 items stops looting, 0 it loses the first it took
    int32 MonsterLootSearchType = 1; // monster_loot_search_type: 1 the item first on the map, 0 the closest
    ROWOWDropRateConfig ItemDropCommon; // item_rate_common and friends (drops.conf): common items, in the ETC tab
    ROWOWDropRateConfig ItemDropHeal; // Items that restore HP or SP
    ROWOWDropRateConfig ItemDropUse; // Other usable items
    ROWOWDropRateConfig ItemDropEquip; // Equipment
    ROWOWDropRateConfig ItemDropCard;
    ROWOWDropRateConfig ItemDropTreasure; // Treasure Boxes' (only the plain rate)
    int32 ItemRateAddDrop = 100; // item_rate_adddrop: equip-granted drops
    int32 ItemDropAddDropMin = 1; // item_drop_add_min
    int32 ItemDropAddDropMax = 10000; // item_drop_add_max
    int32 ItemGroupRate = 100; // item_group_rate: items inside equip-granted item groups and Ore Discovery's
    int32 ItemGroupDropMin = 1; // item_group_drop_min
    int32 ItemGroupDropMax = 10000; // item_group_drop_max
    int32 LogarithmicDrops = 0; // item_logarithmic_drops
    int32 DropRate0Item = 0; // drop_rate0item: a rate can become 0
    int32 DropRateIncrease = 0; // drop_rateincrease: all items are increased by 0.01%
    int32 DropsByLuk = 0; // drops_by_luk
    int32 DropsByLuk2 = 0; // drops_by_luk2
    int32 DropRateCap = 9000; // drop_rate_cap
    int32 SkillAddHealRate = 487; // skill_add_heal_rate: the heal skills bHealPower raises (1 Heal, 2 Sanctuary, 4 Aid Potion, 8 Slim Potion Pitcher, 16 Apple of Idun...)
    int32 BackstabBowPenalty = 1; // backstab_bow_penalty: Back Stab with a bow does half its damage
    int32 SwitchRemoveEdp = 2; // switch_remove_edp: (pre-renewal &1) taking off the weapon ends Enchant Deadly Poison, which bare hands can't cast
    int32 AllowEsMagicPC = 0; // allow_es_magic_player: the Soul Linker's Es spells work on players
    int32 AllowSkillWithoutDay = 0; // allow_skill_without_day: the Star Gladiator's sun, moon and star skills work on any day
    int32 SgMiracleSkillRatio = 1; // sg_miracle_skill_ratio: Miracle of the Sun, Moon and Stars' chance on a hit, in 20000 (lower with AGI over 46)
    int32 SgMiracleSkillDuration = 3600000; // sg_miracle_skill_duration
    int32 TaekwonMissionMobname = 0; // taekwon_mission_mobname: also count monsters of the mission's race (1, goblins...) or name (2)
};

// A skill of a job's skill tree (skill_tree.yml's s_skill_tree_entry)
struct ROWOWSkillTreeEntry
{
    uint16 SkillID = 0;
    uint16 MaxLevel = 0;
    uint32 BaseLevel = 0;
    uint32 JobLevel = 0;
    std::vector<std::pair<uint16, uint16>> Needs; // The skills and levels it needs first
    bool IsExcludedFromInherit = false; // A job inheriting the tree doesn't get it
};

// A job's skill tree, its own skills and those of the jobs it inherits from (s_skill_tree once loadingFinished merged them)
struct ROWOWSkillTree
{
    std::vector<uint16> InheritJobIDs;
    std::map<uint16, ROWOWSkillTreeEntry> SkillsByID;
};

// One weapon hand's bonuses (rAthena's weapon_data): what its cards and scripts add against races, elements, sizes and classes
struct ROWOWWeaponBonus
{
    int32 AddRace[ROWOW_RACE_MAX] = { };
    int32 AddEle[ROWOW_ELEMENT_MAX] = { };
    int32 AddSize[ROWOW_SIZE_MAX] = { };
    int32 AddClass[ROWOW_CLASS_MAX] = { };
    int32 AddRace2[ROWOW_RACE2_MAX] = { }; // addrace2: percent more damage to a race group
    int32 HPDrainRate = 0; // hp_drain_rate (bHPDrainRate): the chance in tenths of a percent (over 1000 always) ...
    int32 HPDrainPer = 0; // ... and the percent of the damage the attacker heals
    int32 SPDrainRate = 0; // sp_drain_rate (bSPDrainRate), the same for SP
    int32 SPDrainPer = 0;
    int32 HPDrainClass[ROWOW_CLASS_MAX] = { }; // hp_drain_class: HP per hit on a monster class (bHPDrainValue gives normal and boss)
    int32 SPDrainClass[ROWOW_CLASS_MAX] = { }; // sp_drain_class (bSPDrainValue): negative takes SP away
    int32 HPDrainRace[ROWOW_RACE_MAX] = { }; // hp_drain_race (bHPDrainValueRace)
    int32 SPDrainRace[ROWOW_RACE_MAX] = { }; // sp_drain_race (bSPDrainValueRace)
    uint32 IgnoreDefEle = 0; // Bit masks (of elements, races, classes) whose DEF it ignores
    uint32 IgnoreDefRace = 0;
    uint32 IgnoreDefClass = 0;
    uint32 DefRatioAtkEle = 0; // ... whose DEF raises its damage instead (Ice Pick)
    uint32 DefRatioAtkRace = 0;
    uint32 DefRatioAtkClass = 0;
    int32 Overrefine = 0; // The random bonus past the safe refine
    int32 Star = 0; // star: a forged weapon's Star Crumbs' ATK (5 each, 40 for three)
    std::vector<std::pair<uint32, int32>> AddDamageClass; // add_dmg: percent more damage to a monster (mob_db Id)
};

// A bonus of a system still to come (skills, magic, statuses, drops, autospells), kept by name so that system can read it
struct ROWOWDeferredBonus
{
    std::string Type; // Like bAutoSpell
    std::vector<int64> Values;
    uint8 LRFlag = ROWOW_LR_FLAG_NONE;
};

// A gain or loss of HP or SP every so often from a worn item (bHPRegenRate, bSPRegenRate, bHPLossRate, bSPLossRate: rAthena's s_regen)
struct ROWOWTimedBonus
{
    bool IsLoss = false;
    bool IsSP = false;
    int32 Value = 0;
    uint32 Interval = 0; // ms
    uint32 Timer = 0; // Time since the last one
};

// A player's bonuses from the worn items, their cards and the item combos (rAthena's bonus, indexed_bonus, special_state and the rates of
// map_session_data), rebuilt by every status calculation.  Monsters have none
struct ROWOWBonus
{
    int32 ParamBonus[ROWOW_STAT_COUNT] = { };
    int32 ParamEquip[ROWOW_STAT_COUNT] = { }; // The part of the stats that came from equipment (more HP and SP, as rAthena gives)
    ROWOWWeaponBonus RightWeapon;
    ROWOWWeaponBonus LeftWeapon;
    int32 ArrowAddRace[ROWOW_RACE_MAX] = { };
    int32 ArrowAddEle[ROWOW_ELEMENT_MAX] = { };
    int32 ArrowAddSize[ROWOW_SIZE_MAX] = { };
    int32 ArrowAddClass[ROWOW_CLASS_MAX] = { };
    int32 SubEle[ROWOW_ELEMENT_MAX] = { }; // subele_script: percent less damage from each element
    int32 SubRace[ROWOW_RACE_MAX] = { };
    int32 SubSize[ROWOW_SIZE_MAX] = { };
    int32 SubClass[ROWOW_CLASS_MAX] = { };
    int32 SubRace2[ROWOW_RACE2_MAX] = { }; // subrace2: percent less damage from a race group
    int32 CriticalAddRace[ROWOW_RACE_MAX] = { }; // In tenths
    int32 IgnoreDefByRace[ROWOW_RACE_MAX] = { }; // Percent of the target's DEF ignored
    int32 IgnoreDefByClass[ROWOW_CLASS_MAX] = { };
    int32 ExpAddRace[ROWOW_RACE_MAX] = { };
    int32 ExpAddClass[ROWOW_CLASS_MAX] = { };
    int32 WeaponAtk[ROWOW_WEAPON_TYPE_MAX] = { };
    int32 WeaponDamageRate[ROWOW_WEAPON_TYPE_MAX] = { };
    std::vector<std::pair<uint32, int32>> AddDefMonster; // add_def: percent less damage from a monster (mob_db Id)
    int32 HP = 0;
    int32 SP = 0;
    int32 HPRate = 100;
    int32 SPRate = 100;
    int32 HPRecovRate = 100;
    int32 SPRecovRate = 100;
    int32 UseSPRate = 100; // dsprate
    int32 CastRate = 100;
    int32 MatkRate = 100;
    int32 CriticalRate = 100;
    int32 HitRate = 100;
    int32 FleeRate = 100;
    int32 Flee2Rate = 100;
    int32 DefRate = 100;
    int32 Def2Rate = 100;
    int32 MdefRate = 100;
    int32 Mdef2Rate = 100;
    int32 AspdAdd = 0; // In tenths of a second of delay, negative is faster
    int32 ArrowHit = 0;
    int32 ArrowCri = 0;
    int32 CriticalRangeAtk = 0; // More critical for ranged attacks, in tenths
    int32 CriticalDef = 0;
    int32 NearAttackDefRate = 0;
    int32 LongAttackDefRate = 0;
    int32 MagicDefRate = 0;
    int32 MiscDefRate = 0;
    int32 DoubleRate = 0;
    int32 DoubleAddRate = 0;
    int32 PerfectHit = 0;
    int32 PerfectHitAdd = 0;
    int32 CritAtkRate = 0;
    int32 LongAttackAtkRate = 0;
    int32 ShortAttackAtkRate = 0;
    int32 SplashRange = 0;
    int32 SplashAddRange = 0;
    bool NoSizeFix = false;
    std::vector<ROWOWAddEffect> AddEff; // addeff: statuses its attacks may give
    std::vector<ROWOWAddEffect> AddEffAtked; // addeff_atked: statuses being hit may give the attacker
    std::vector<ROWOWAddEffectOnSkill> AddEffOnSkill; // addeff_onskill
    std::vector<ROWOWAutoSpell> AutoSpell; // autospell: bAutoSpell, cast as it attacks
    std::vector<ROWOWAutoSpell> AutoSpell2; // autospell2: bAutoSpellWhenHit, as it's hit
    std::vector<ROWOWAutoSpell> AutoSpell3; // autospell3: bAutoSpellOnSkill, as it uses a skill
    std::vector<ROWOWAutoBonus> AutoBonus; // autobonus, autobonus2 and autobonus3: scripts run for a while on the same triggers
    std::vector<ROWOWAutoBonus> AutoBonus2;
    std::vector<ROWOWAutoBonus> AutoBonus3;
    std::unordered_map<int32, int32> ResEff; // reseff: resistance to statuses, in hundredths of a percent, by ROWOW_SC_*
    std::vector<ROWOWDeferredBonus> Deferred;
};

// What natural regen gives (regen_data's flag): HP and SP, and the regen skills' (sregen, ssregen)
#define ROWOW_RGN_HP                                0x01
#define ROWOW_RGN_SP                                0x02
#define ROWOW_RGN_SHP                               0x04
#define ROWOW_RGN_SSP                               0x08

// An RO combatant's status (rAthena's status_data): a player's from status_calc_pc_sub, the stats with their bonuses and what follows
// from them, or a monster's from its mob_db row.  Gear scripts and cards (R5), skills (R6) and statuses come in with their milestones
struct ROWOWStatus
{
    bool IsPlayer = true; // A player's (BL_PC), or a monster's (BL_MOB)
    int32 FollowerType = 0; // ROWOW_BL_HOM or ROWOW_BL_MER for a homunculus's or a mercenary's, which IsPlayer doesn't tell from a monster's
    int32 HomBaseASPD = 0; // homunculusDB->baseASPD: a homunculus's ASPD works out from it
    uint32 Level = 1;
    int32 Stats[ROWOW_STAT_COUNT] = { };
    int32 JobBonusStats[ROWOW_STAT_COUNT] = { }; // The part of the stats that's the job bonus
    uint32 MaxHP = 1;
    uint32 MaxSP = 1;
    int32 BaseAttack = 0; // batk
    int32 WeaponAttack = 0; // rhw.atk (a monster's lowest ATK)
    int32 WeaponRefineAttack = 0; // rhw.atk2: a player's refine bonus, a monster's highest ATK
    int32 LeftWeaponAttack = 0; // lhw.atk
    int32 LeftWeaponRefineAttack = 0;
    uint8 WeaponElement = ROWOW_ELEMENT_NEUTRAL; // rhw.ele
    uint8 LeftWeaponElement = ROWOW_ELEMENT_NEUTRAL; // lhw.ele
    int32 WeaponLevel = 0; // The right hand weapon's level, 0 for none
    int32 LeftWeaponLevel = 0;
    int32 WeaponSizeMods[ROWOW_SIZE_COUNT] = { 100, 100, 100 }; // right_weapon.atkmods, the weapon type's damage against each size
    int32 LeftWeaponSizeMods[ROWOW_SIZE_COUNT] = { 100, 100, 100 };
    bool IsArrowAttack = false; // state.arrow_atk: a bow or a gun, whose normal attack shoots the ammo
    int32 ArrowAttack = 0; // bonus.arrow_atk, the ammo's ATK
    int32 ArrowElement = ROWOW_ELEMENT_NEUTRAL; // bonus.arrow_ele, the ammo's element on a weapon that isn't a bow or gun (neutral for none)
    uint8 AmmoType = ROWOW_AMMO_TYPE_NONE; // The worn ammo's type
    uint8 Race = ROWOW_RACE_PLAYER_HUMAN;
    uint32 Race2Mask = 0; // A monster's race groups as bits (1 << RC2_*: mob_db RaceGroups, status_get_race2); none for a player
    uint8 Size = ROWOW_SIZE_MEDIUM;
    uint8 DefElement = ROWOW_ELEMENT_NEUTRAL; // def_ele
    uint8 ElementLevel = 1; // ele_lv
    uint8 Class = ROWOW_CLASS_NORMAL; // class_
    uint32 Mode = 0; // ROWOW_MODE_*
    int32 DamageTaken = 100; // A monster's damagetaken: the percent of the damage dealt to it that it takes
    int32 MagicAttackMin = 0;
    int32 MagicAttackMax = 0;
    int32 Def = 0; // Hard DEF (gear)
    int32 Def2 = 0; // Soft DEF (VIT)
    int32 MDef = 0;
    int32 MDef2 = 0;
    int32 Hit = 0;
    int32 Flee = 0;
    int32 Flee2 = 0; // Perfect dodge, in tenths
    int32 Critical = 0; // In tenths
    int32 AttackMotion = 2000; // amotion, in milliseconds
    int32 AttackDelay = 4000; // adelay, the time between attacks
    int32 DamageMotion = 800;
    int32 AspdRate = 1000;
    int32 Range = 1; // Attack range in cells
    int32 Range2 = 0; // A monster's view range in cells (mob_db's SkillRange, range2)
    int32 Range3 = 0; // A monster's chase range in cells (ChaseRange, range3)
    uint8 WeaponType = ROWOW_WEAPON_TYPE_FIST; // status.weapon, which is a dual wield type when two weapons are held
    uint8 RightWeaponType = ROWOW_WEAPON_TYPE_FIST; // weapontype1
    uint8 LeftWeaponType = ROWOW_WEAPON_TYPE_FIST; // weapontype2
    int32 RegenHP = 1; // HP and SP each natural regen tick (status_calc_regen)
    int32 RegenSP = 1;
    uint8 RegenFlag = ROWOW_RGN_HP | ROWOW_RGN_SP; // What regenerates (regen_data's flag, from status_calc_regen_rate)
    int32 RegenRateHP = 100; // The regen speeds in percent (regen_data's rate), from statuses
    int32 RegenRateSP = 100;
    int32 SkillRegenHP = 0; // The regen skills' HP and SP every natural_heal_skill_interval (sregen: Increase HP and SP Recovery)
    int32 SkillRegenSP = 0;
    int32 SitSkillRegenHP = 0; // ... only while sitting (ssregen: Spiritual Cadence, and a Taekwon's Peaceful and Happy Break at rest)
    int32 SitSkillRegenSP = 0;
    bool IsRegenWalk = false; // regen_data's state.walk: HP regenerates while walking (Moving HP-Recovery), at half speed
    int32 Speed = ROWOW_DEFAULT_WALK_SPEED; // Walk speed, ms per cell
    ROWOWBonus Bonus; // A player's, from its gear
};

// A monster's own status while statuses change it (its battle status; the mob_db one stays its base status), kept on the creature as
// "ROWOWMobStatus" from its first status change.  Only the creature's map thread touches it
struct ROWOWMobStatus : public DataMap::Base
{
    ROWOWStatus Status;
};

// md->base_status: a slave's own base status, the master's speed in it (status_calc_mob's flag 8), kept on the creature as "ROWOWMobBaseStatus"
struct ROWOWMobBaseStatus : public DataMap::Base
{
    ROWOWStatus Status;
};

// One attack's result (rAthena's struct Damage)
struct ROWOWDamage
{
    int64 Damage = 0; // The right hand's
    int64 Damage2 = 0; // The left hand's
    int64 BaseDamage = 0; // What a normal attack would deal
    int16 Div = 1; // div_, the hits
    int32 AMotion = 0;
    int32 DMotion = 0;
    uint8 Type = ROWOW_DMG_NORMAL; // ROWOW_DMG_*
    uint8 DmgLv = ROWOW_ATK_DEF; // ROWOW_ATK_*
    int32 Flag = 0; // ROWOW_BF_*
    int32 MiscFlag = 0;
    int32 BlewCount = 0; // blewcount: the cells a skill hit knocks the target back
};

// The attackers an RO monster remembers (rAthena's dmglog), for sharing its exp
struct ROWOWDamageLogEntry
{
    ObjectGuid PlayerGUID;
    int32 Flag = 0; // flag: ROWOW_MDLF_*, a homunculus's damage logged apart from its master's
    uint64 Damage = 0;
    uint64 DamageTanked = 0; // dmg_tanked: what the monster dealt to the player, which counts for the MVP
};
struct ROWOWDamageLog : public DataMap::Base
{
    std::deque<ROWOWDamageLogEntry> Entries; // Oldest first
};

// What a monster is doing (rAthena's MobSkillState, mob_data's state.skillstate)
#define ROWOW_MSS_IDLE                              0
#define ROWOW_MSS_WALK                              1
#define ROWOW_MSS_LOOT                              2
#define ROWOW_MSS_DEAD                              3
#define ROWOW_MSS_BERSERK                           4       // Aggressive mob attacking
#define ROWOW_MSS_ANGRY                             5       // Mob retaliating from being attacked.
#define ROWOW_MSS_RUSH                              6       // Mob following a player after being attacked.
#define ROWOW_MSS_FOLLOW                            7       // Mob following a player without being attacked.

// An attack that connected, waiting out the walk delay before the monster answers it (the mob_attacked and mob_norm_attacked timers)
struct ROWOWMobAttackedEvent
{
    uint64 Tick = 0;
    ObjectGuid SrcGUID;
    bool IsNormAttacked = false;
};

// An RO monster's AI (mob_data and its unit_data, under rAthena's names), kept on the creature as "ROWOWMobData".  Only its map's thread touches it
// mob.hpp's MobSkillState's two that aren't states of a monster, for a skill row
#define ROWOW_MSS_ANY                               -1      // All states except Dead
#define ROWOW_MSS_ANYTARGET                         8       // Berserk+Angry+Rush+Follow

// e_mob_skill_target
enum ROWOWMobSkillTarget
{
    ROWOW_MST_TARGET = 0,
    ROWOW_MST_RANDOM, // Random Target!
    ROWOW_MST_SELF,
    ROWOW_MST_FRIEND,
    ROWOW_MST_MASTER,
    ROWOW_MST_AROUND5,
    ROWOW_MST_AROUND6,
    ROWOW_MST_AROUND7,
    ROWOW_MST_AROUND8,
    ROWOW_MST_AROUND1,
    ROWOW_MST_AROUND2,
    ROWOW_MST_AROUND3,
    ROWOW_MST_AROUND4,
    ROWOW_MST_AROUND = ROWOW_MST_AROUND4
};

// e_mob_skill_condition
enum ROWOWMobSkillCondition
{
    ROWOW_MSC_ALWAYS = 0,
    ROWOW_MSC_MYHPLTMAXRATE,
    ROWOW_MSC_MYHPINRATE,
    ROWOW_MSC_FRIENDHPLTMAXRATE,
    ROWOW_MSC_FRIENDHPINRATE,
    ROWOW_MSC_MYSTATUSON,
    ROWOW_MSC_MYSTATUSOFF,
    ROWOW_MSC_FRIENDSTATUSON,
    ROWOW_MSC_FRIENDSTATUSOFF,
    ROWOW_MSC_ATTACKPCGT,
    ROWOW_MSC_ATTACKPCGE,
    ROWOW_MSC_SLAVELT,
    ROWOW_MSC_SLAVELE,
    ROWOW_MSC_CLOSEDATTACKED,
    ROWOW_MSC_LONGRANGEATTACKED,
    ROWOW_MSC_AFTERSKILL,
    ROWOW_MSC_SKILLUSED,
    ROWOW_MSC_CASTTARGETED,
    ROWOW_MSC_RUDEATTACKED,
    ROWOW_MSC_MASTERHPLTMAXRATE,
    ROWOW_MSC_MASTERATTACKED,
    ROWOW_MSC_ALCHEMIST,
    ROWOW_MSC_SPAWN,
    ROWOW_MSC_MOBNEARBYGT,
    ROWOW_MSC_GROUNDATTACKED,
    ROWOW_MSC_DAMAGEDGT,
    ROWOW_MSC_TRICKCASTING
};

#define ROWOW_MAX_MOBSKILL                          50      // MAX_MOBSKILL
#define ROWOW_MOB_MAX_DELAY                         (24 * 3600 * 1000) // MOB_MAX_DELAY
#define ROWOW_MOB_SLAVEDISTANCE                     2       // MOB_SLAVEDISTANCE

// One row of a monster's skills as mob_parse_row_mobskilldb leaves it (s_mob_skill).  Loaded at startup, read only after
struct ROWOWMobSkill
{
    int32 State = ROWOW_MSS_ANY;
    uint16 SkillID = 0;
    uint16 SkillLevel = 1;
    int32 Permillage = 0;
    int32 CastTime = 0;
    int32 Delay = 0;
    bool IsCancel = false;
    uint8 Target = ROWOW_MST_TARGET;
    int32 Cond1 = -1;
    int64 Cond2 = 0;
    int32 Val[5] = { 0, 0, 0, 0, 0 };
    int32 Emotion = -1;
    uint16 MsgID = 0;
};

// mob_chat_db: what a monster says with a skill (s_mob_chat)
struct ROWOWMobChat
{
    uint32 Color = 0xFFFFFF;
    std::string Message;
};

// An item as it falls (s_item_drop) and lies on the ground, and what a looter keeps of it (s_mob_lootitem): RO's items, and the converter's companion carriers
struct ROWOWDropItem
{
    uint32 ItemTemplateID = 0;
    uint32 Amount = 1;
    bool IsIdentified = true;
    uint32 MobID = 0; // The monster it dropped from, for the longer protection of a boss's drops, 0 for none
};

struct ROWOWMobData : public DataMap::Base
{
    ObjectGuid TargetID; // target_id
    ObjectGuid AttackedID; // attacked_id
    ObjectGuid NormAttackedID; // norm_attacked_id
    ObjectGuid ProvokeFlag; // state.provoke_flag
    bool IsCharmBerserk = false; // T1314 (Meta 72 Puppetmaster): berserk after a charm, as its last AI pass saw it
    ObjectGuid MasterID; // master_id: the monster a slave follows (R10.2), not a summon's player (ROWOWMobSummon)
    uint8 SkillState = ROWOW_MSS_IDLE; // state.skillstate
    bool IsAggressive = false; // state.aggressive: the Angry state, which the first hit ends
    uint8 AttackedCount = 0; // state.attacked_count: for rude attacked
    uint64 NextThinkTime = 0; // next_thinktime
    uint64 NextWalkTime = 0; // next_walktime
    uint64 LastLinkTime = 0; // last_linktime
    uint64 LastCanMove = 0; // last_canmove
    uint64 LastSkillCheck = 0; // last_skillcheck
    uint64 LastPCNearTime = 0; // last_pcneartime
    std::vector<ObjectGuid> SpottedLog; // spotted_log: the players that came near it
    std::vector<ROWOWMobAttackedEvent> AttackedEvents;
    uint32 ThinkTimer = 0; // To the next think (MIN_MOBTHINKTIME)
    uint32 LazyTimer = 0; // To the next lazy think, away from players
    uint64 SpawnTime = 0; // spawn_timer: when it comes back, 0 when not waiting to
    uint64 DeadTime = 0; // When it last died
    uint32 LastSpawnDelay = 0; // How long it was gone the last time, and what that time was to be, for `.ro mob`
    uint32 LastSpawnTime = 0;
    int32 SkillIdx = -1; // skill_idx: the row of its skill list being used, -1 for none (a script's or a GM's cast)
    std::vector<uint64> SkillDelays; // skilldelay: per row of its skill list, grown as needed
    uint16 AfterSkillID = 0; // ud.skill_id kept after a cast: the condition afterskill
    bool IsSpawnSkillPending = false; // mob_spawn's and mob_revive's MSC_SPAWN, which needs the monster in the world
    bool IsRebirth = false; // state.rebirth
    uint64 TrickCasting = 0; // trickcasting: the fake cast bar of NPC_RANDOMMOVE's walk
    bool IsCanEscape = false; // state.can_escape: a hit doesn't stop its walk (NPC_RUN, NPC_RANDOMMOVE)
    std::vector<ObjectGuid> SlaveGUIDs; // Its slaves on the map (what mob_countslave's map search finds)
    ObjectGuid LootTargetID; // target_id when that's a floor item, which isn't a Unit (empty while TargetID is set)
    ObjectGuid LootWalkID; // ud.target: the floor item it's walking to
    std::vector<ROWOWDropItem> LootItems; // lootitems: what a looter picked up, which it drops when it dies
    bool IsNoRewards = false; // mob_dead's type 1 and 2: killed by status_kill, so no exp and no drops
    ROWOWMobSkill FollowerSkill; // A homunculus's or mercenary's cast as a monster's skill row: its level, cast time and cancel.  SkillID 0 for none

    // unit_data
    uint64 CanMoveTime = 0; // canmove_tick
    bool IsWalking = false; // walktimer: its path is being walked
    uint64 WalkStartTime = 0; // When the path started
    uint32 WalkPathTime = 0; // unit_get_walkpath_time of the path
    uint32 WalkPathLength = 0; // walkpath.path_len
    std::vector<uint8> WalkPath; // walkpath.path, and the cell it starts on
    int32 WalkPathX = 0;
    int32 WalkPathY = 0;
    ObjectGuid TargetToID; // target_to: who it's walking to
    int32 ChaseRange = 0; // chaserange
    bool IsAttackContinue = false; // state.attack_continue
    ObjectGuid AttackTargetID; // target, with attacktimer: who it's swinging at, empty when not

    // MergedWorlds astral twin of Midgard (its chase is the core's navmesh path; the physical map's RO cells only screen targets there): the
    // targets that path just failed to reach, and until when (GetTick) each isn't path-searched again or taken as a target.  Never filled anywhere else
    std::vector<std::pair<ObjectGuid, uint64>> AstralUnreachable;
};

#define ROWOW_LOOTITEM_SIZE                         10 // LOOTITEM_SIZE: what a looter can hold

// map_addflooritem's flags
#define ROWOW_FLOORITEM_MVP                         1 // &1 MVP item
#define ROWOW_FLOORITEM_WIDE_SEARCH                 2 // &2 search free cell in 5x5 area instead of 3x3
#define ROWOW_FLOORITEM_NO_DROP_CHECK               4 // &4 bypass droppable check

// An item on the ground (flooritem_data).  Its gameobject (a temporary one, of the item's look) is what the clients see; this is kept in the map's ROWOWMapFloorItems
struct ROWOWFloorItem
{
    ObjectGuid GUID; // Its gameobject
    uint64 ID = 0; // bl.id, in the order they fell: the first looters go for
    ROWOWDropItem Item;
    int32 X = 0; // Its cell
    int32 Y = 0;
    ObjectGuid FirstGetCharID; // first_get_charid: empty for no owner
    ObjectGuid SecondGetCharID;
    ObjectGuid ThirdGetCharID;
    uint64 FirstGetTick = 0;
    uint64 SecondGetTick = 0;
    uint64 ThirdGetTick = 0;
};

// The floor items of a map, kept in its CustomData as "ROWOWMapFloorItems".  Only that map's thread touches them
struct ROWOWMapFloorItems : public DataMap::Base
{
    std::unordered_map<ObjectGuid, ROWOWFloorItem> ItemsByGUID;
    std::deque<std::pair<uint64, ObjectGuid>> ClearQueue; // When each goes (cleartimer), soonest first: every item stays as long
    uint64 LastID = 0;
};

// The gameobject template an item lies on the ground as (mod_rowow_ground_item)
struct ROWOWGroundItem
{
    uint32 GameObjectEntry = 0;
    uint32 UnidentifiedGameObjectEntry = 0; // 0 if it never comes unidentified
};

// A drop of a monster (s_mob_drop) as mob_drop_ratio_adjust leaves it.  A companion carrier has no RO ItemID
struct ROWOWMobDrop
{
    uint32 ItemID = 0;
    uint32 ItemTemplateID = 0;
    int32 Rate = 0; // In 10000
};

// An equip-granted drop (s_add_drop): for race or class, an item or a group.  The race can be a monster, as -its ID
#define ROWOW_ADD_DROP_RACE_NONE                    -1 // RC_NONE_
#define ROWOW_ADD_DROP_CLASS_NONE                   -1 // CLASS_NONE
struct ROWOWAddDrop
{
    uint32 ItemID = 0;
    std::string Group;
    int32 Race = ROWOW_ADD_DROP_RACE_NONE;
    int32 Class = ROWOW_CLASS_ALL;
    int32 Rate = 0;
};

// Who has the priority on what a monster leaves (mob_dead's first_sd, second_sd and third_sd)
struct ROWOWLootPriority
{
    Player* FirstSD = nullptr;
    Player* SecondSD = nullptr;
    Player* ThirdSD = nullptr;
};

// One line of the monster spawns, as npc_parse_mob leaves it (from mod_rowow_db_mob_spawn)
struct ROWOWMobSpawnLine
{
    int32 X = 0;
    int32 Y = 0;
    int32 XS = 0;
    int32 YS = 0;
    uint32 Delay1 = 5000;
    uint32 Delay2 = 0;
    bool IsBoss = false; // state.boss: a boss_monster line
    std::string Name; // The line's own name when it isn't mob_db's (npc_parse_mob: the job tests' "Orange Mushroom"), shown by MobSpawnReset
    int32 AreaX = 0; // A line of a map stitched into a bigger one: its part is its map, "anywhere" and the edges (AreaWidth 0 for the whole map)
    int32 AreaY = 0;
    int32 AreaWidth = 0;
    int32 AreaHeight = 0;
};

// A monster of a spawn line and its center (mob_data's spawn, centerX and centerY), from mod_rowow_creature_spawn.  -1 is anywhere on the map
struct ROWOWCreatureSpawn
{
    ROWOWMobSpawnLine const* Line = nullptr;
    int32 CenterX = 0;
    int32 CenterY = 0;
};

// A position in the world (an RO identity's save point, last RO position and WoW return position)
struct ROWOWPosition
{
    bool IsSet = false;
    uint32 MapID = 0;
    float X = 0;
    float Y = 0;
    float Z = 0;
    float O = 0;
};

// An item in the identity's cart (rAthena's items_cart entry), kept as what makes the RO item: its template, count and enchantments (its
// refine, broken and unidentified state, and its cards), since a cart item isn't an item in the bags
#define ROWOW_MAX_CART                              100     // MAX_CART
#define ROWOW_MAX_CARTS                             5       // MAX_CARTS: the cart looks (pre-renewal's five)
#define ROWOW_ITEM_ENCHANTMENT_SLOT_COUNT           12      // MAX_ENCHANTMENT_SLOT, the WoW item's enchantment slots
struct ROWOWCartItem
{
    uint32 ItemTemplateID = 0; // 0 for an empty slot
    uint32 Count = 0;
    std::array<uint32, ROWOW_ITEM_ENCHANTMENT_SLOT_COUNT> Enchantments = { };
    ObjectGuid::LowType CreatorGUID = 0; // Who made it (card[2] and card[3]: the item's ITEM_FIELD_CREATOR)
};

// A shop a Merchant opened from its cart (rAthena's s_vending): the cart slot, how many and the price of each item for sale
#define ROWOW_MAX_VENDING                           12      // MAX_VENDING
struct ROWOWVendingItem
{
    uint16 CartSlot = 0;
    uint32 Amount = 0;
    uint32 Value = 0; // Zeny each
};

// An item that's to go into a player's bags (CanStoreROItems): what, how many, and its maker, 0 for none
struct ROWOWStoreItem
{
    uint32 ItemTemplateID = 0;
    uint32 Amount = 0;
    ObjectGuid::LowType CreatorGUID = 0;
};

// e_addskill_type, skill's flag
#define ROWOW_ADDSKILL_PERMANENT                    0
#define ROWOW_ADDSKILL_TEMP                         1
#define ROWOW_ADDSKILL_TEMP_ADDLEVEL                2
#define ROWOW_ADDSKILL_PERMANENT_GRANTED            3
constexpr char const* GrantedSkillVariableFormat = "granted_skill_{}"; // SKILL_FLAG_PERM_GRANTED: the skill keeps off the job's tree (a character variable)

// The fame rankings (rAthena's e_rank), and one ranked character (s_fame_list)
#define ROWOW_FAME_BLACKSMITH                       0
#define ROWOW_FAME_ALCHEMIST                        1
#define ROWOW_FAME_TAEKWON                          2
#define ROWOW_FAME_COUNT                            3
#define ROWOW_MAPID_UPPERMASK                       0x0FFF  // MAPID_UPPERMASK
#define ROWOW_MAPID_TAEKWON                         0x7     // MAPID_TAEKWON
#define ROWOW_MAPID_STAR_GLADIATOR                  0x107   // MAPID_STAR_GLADIATOR
#define ROWOW_MAPID_SOUL_LINKER                     0x207   // MAPID_SOUL_LINKER
#define ROWOW_MAPID_SUPER_NOVICE                    0x0100  // MAPID_SUPER_NOVICE
#define ROWOW_MAX_FAME_LIST                         10      // MAX_FAME_LIST
struct ROWOWFameEntry
{
    ObjectGuid::LowType CharacterGUID = 0;
    int32 Fame = 0;
    std::string Name;
};

// A buying store (rAthena's s_buyingstore, buyingstore.cpp): what it buys, and the zeny it may still spend
#define ROWOW_MAX_BUYINGSTORE_SLOTS                 5       // MAX_BUYINGSTORE_SLOTS
struct ROWOWBuyingStoreItem
{
    uint32 ItemTemplateID = 0;
    uint32 Amount = 0;
    uint32 Price = 0;
};
struct ROWOWBuyingStore
{
    uint32 BuyerID = 0; // buyer_id: one store's id, so a sale can't reach the next store
    int64 ZenyLimit = 0;
    std::string Title;
    std::vector<ROWOWBuyingStoreItem> Items;
};

// A memorized Warp Portal destination (rAthena's s_point_str memo_point)
#define ROWOW_MAX_MEMOPOINTS                        3       // MAX_MEMOPOINTS
struct ROWOWMemoPoint
{
    uint32 MapID = 0; // 0 for none
    int32 CellX = 0;
    int32 CellY = 0;
};

// What opening the guild storage gives (e_guild_storage_open, storage.hpp)
enum ROWOWGuildStorageOpen : int32
{
    ROWOW_GSTORAGE_OPEN = 0,
    ROWOW_GSTORAGE_STORAGE_ALREADY_OPEN = 1,
    ROWOW_GSTORAGE_ALREADY_OPEN = 2,
    ROWOW_GSTORAGE_NO_GUILD = 3,
    ROWOW_GSTORAGE_NO_STORAGE = 4, // Here: the guild has no bank tab
    ROWOW_GSTORAGE_NO_PERMISSION = 5,
};

// The quest log (ROWOW_Quest.cpp, R8): rAthena's quest_db (the converter's mod_rowow_db_quest, from RoQuests.csv) and a character's quests
#define ROWOW_MAX_QUEST_OBJECTIVES                  3       // MAX_QUEST_OBJECTIVES

enum ROWOWQuestState : uint8
{
    ROWOW_QUEST_STATE_INACTIVE = 0, // Q_INACTIVE: the player turned it off in the quest window
    ROWOW_QUEST_STATE_ACTIVE = 1,   // Q_ACTIVE
    ROWOW_QUEST_STATE_COMPLETE = 2, // Q_COMPLETE: kept (checkquest still finds it), but no longer in the window
};

enum ROWOWQuestCheckType : uint8
{
    ROWOW_QUEST_CHECK_HAVEQUEST = 0, // HAVEQUEST: the quest's state
    ROWOW_QUEST_CHECK_PLAYTIME = 1,  // PLAYTIME: 2 when its time is up, 1 when complete, else 0
    ROWOW_QUEST_CHECK_HUNTING = 2,   // HUNTING: 2 when its hunting is done, 1 when its time is up, else 0
};

// A hunting target of a quest (s_quest_objective): kills of the monster to make
struct ROWOWQuestObjective
{
    uint32 MobID = 0;
    int32 Count = 0;
};

// A quest of quest_db (s_quest_db)
struct ROWOWQuestData
{
    uint32 ID = 0;
    std::string Title;
    int64 Time = 0; // Seconds it lasts (TimeLimit "+1d2h"), or the time of day it ends at with IsTimeAt; 0 for no limit
    bool IsTimeAt = false;
    int32 TimeWeek = -1; // The day of the week a time of day is on, -1 for any
    std::vector<ROWOWQuestObjective> Objectives;
};

// A quest in a character's quest log (rAthena's struct quest, mod_rowow_identity_quest)
struct ROWOWQuestEntry
{
    uint32 QuestID = 0;
    uint32 Time = 0; // When it runs out (Unix time), 0 for no limit
    uint8 State = ROWOW_QUEST_STATE_ACTIVE;
    int32 Counts[ROWOW_MAX_QUEST_OBJECTIVES] = { 0, 0, 0 }; // The kills made of each objective
};

// RO's parties (ROWOW_Party.cpp, R11).  A WoW group is the party; this is what RO keeps beside it, under ROWOWMod::PartyMutex
#define ROWOW_PARTY_SHARE_LEVEL                     15u     // party_share_level (inter_athena.conf): the base levels even share spans

// How the party shares items, from the group's WoW loot method (ROWOWMod::GetPartyItemShare).  Any but Each Take is RO's party.item 3: the members
// share the loot priority, and what's picked up goes to the one this picks
#define ROWOW_PARTY_ITEM_EACH_TAKE                  0       // Free for all: RO's default, the loot priority then anyone
#define ROWOW_PARTY_ITEM_ROUND_ROBIN                1       // Round robin: RO's round robin (party_item_share_type &2)
#define ROWOW_PARTY_ITEM_RANDOM                     2       // Group loot, need before greed: a random member
#define ROWOW_PARTY_ITEM_MASTER                     3       // Master loot: the master looter

// A member in the RO world, as the char server's party data has it
struct ROWOWPartyMember
{
    uint32 BaseLevel = 1;
    uint16 JobID = ROWOW_JOB_NOVICE;
};

struct ROWOWParty
{
    uint32 ItemTurn = 0; // itemc: whose turn party_item_share_type's round robin is
    std::unordered_map<uint32, ROWOWPartyMember> MembersByGUID; // By character GUID: the members online to the party
};

// RO's taming pets (ROWOW_Pet.cpp, R11)
#define ROWOW_PET_INTIMATE_NONE                     0       // e_pet_intimate_level
#define ROWOW_PET_INTIMATE_AWKWARD                  1
#define ROWOW_PET_INTIMATE_SHY                      100
#define ROWOW_PET_INTIMATE_NEUTRAL                  250
#define ROWOW_PET_INTIMATE_CORDIAL                  750
#define ROWOW_PET_INTIMATE_LOYAL                    910
#define ROWOW_PET_INTIMATE_MAX                      1000
#define ROWOW_PET_HUNGRY_NONE                       0       // e_pet_hungry
#define ROWOW_PET_HUNGRY_VERY_HUNGRY                10
#define ROWOW_PET_HUNGRY_HUNGRY                     25
#define ROWOW_PET_HUNGRY_NEUTRAL                    75
#define ROWOW_PET_HUNGRY_SATISFIED                  90
#define ROWOW_PET_HUNGRY_STUFFED                    100
#define ROWOW_PET_CATCH_NORMAL                      0       // e_pet_catch_flag
#define ROWOW_PET_CATCH_UNIVERSAL_NO_BOSS           1
#define ROWOW_PET_CATCH_UNIVERSAL_ALL               2
#define ROWOW_PET_NAME_LENGTH                       23      // NAME_LENGTH
// A player-chosen name (homunculus, pet) as an addon line's field (TODO T710): cut to 23 bytes on a UTF-8 boundary, control bytes and DEL made
// spaces, so a saved row's name (read as it is; a rename refuses such bytes) never splits or cuts the line (ROWOW_Homunculus.cpp)
std::string GetROAddonNameText(std::string text);
#define ROWOW_ITEM_PET_ENCHANTMENT_SLOT             PROP_ENCHANTMENT_SLOT_0 // Where an egg names its pet, a slot the RO item code doesn't use
#define ROWOW_ROLLOVER_ID_BLOCK                        100000u     // IDs left to the old release's process in a rollover window (identity slots, pets)
#define ROWOW_ITEM_PET_ENCHANTMENT_START            0x40000000u // An egg's enchantment ID is this + the pet's ID: past any SpellItemEnchantment row, so it shows nothing and does nothing

// s_pet_db, a row of pet_db
struct ROWOWPetDB
{
    uint32 MobID = 0; // class_
    uint32 ItemID = 0; // itemID, the taming item
    uint32 EggID = 0;
    uint32 AcceID = 0;
    uint32 FoodID = 0;
    int32 Fullness = 0; // What hunger drops by each HungryDelay
    int32 HungryDelay = 60000; // ms
    int32 HungerIncrease = 20; // pet_db's default: no pre-renewal row sets it
    int32 RHungry = 50; // IntimacyFed
    int32 RFull = -100; // IntimacyOverfed
    int32 Intimate = 250; // IntimacyStart
    int32 Die = -20; // IntimacyOwnerDie
    int32 HungryIntimacyDec = -5; // pet_db's default: no pre-renewal row sets it
    int32 Capture = 0; // CaptureRate, in 10000
    bool IsSpecialPerformance = true; // s_perfor
    std::shared_ptr<ROWOWScript> BonusScript; // pet_bonus_script
};

// s_pet, a row of mod_rowow_pet
struct ROWOWPet
{
    uint32 PetID = 0;
    uint32 OwnerGUID = 0; // char_id
    uint32 MobID = 0; // class_
    std::string Name;
    uint32 Level = 1;
    uint32 EggID = 0; // egg_id
    uint32 EquipID = 0; // equip: the accessory it wears (item_db Id)
    int32 Intimate = 0;
    int32 Hungry = 0;
    bool IsRenamed = false; // rename_flag
    bool IsIncubate = true; // incubate: in its egg
};

// pet_data: the pet that's out, on its master's identity.  Its master's thread is the only one that touches it
struct ROWOWPetData
{
    ROWOWPet Pet;
    ROWOWPetDB const* DB = nullptr;
    ObjectGuid CreatureGUID; // The creature that shows it, on the master's map
    uint32 HungryTimer = 0; // ms to the next pet_hungry
    uint32 ThinkTimer = 0;
    uint64 LastThinkTime = 0;
    uint64 NextWalkTime = 0; // next_walktime
    int32 MoveFailCount = 0; // move_fail_count
    int32 Speed = 0; // status.speed
    int32 Range2 = 10; // db->range2 and range3, what it sees and how far from its master it may be
    int32 Range3 = 12;
    int32 ToX = 0; // ud.to_x, ud.to_y: where it's walking
    int32 ToY = 0;
    uint64 TeleportTime = 0; // masterteleport_timer: when it's put beside its master, 0 for no timer
    uint64 CanActTime = 0; // canact_tick: no picking up before it
    int32 LootMax = 0; // loot->max: 0 for no loot (petloot)
    std::vector<ROWOWDropItem> LootItems; // loot->item
    ObjectGuid LootTargetID; // target_id, a floor item
};

// On a pet's creature: its master, which the click on it asks for
struct ROWOWPetOwner : public DataMap::Base
{
    ObjectGuid OwnerGUID;
};

// RO's homunculi and mercenaries (ROWOW_Follower.cpp, ROWOW_Homunculus.cpp and ROWOW_Mercenary.cpp, R11)
#define ROWOW_HM_CLASS_BASE                         6001    // HM_CLASS_BASE
// MW-DEV4 RO-QUEUE 21a: the homunculus's module guardian row (the converter's RO_DBCID_SUMMONPROPERTIES_HOMUNCULUS, SummonProperties.dbc; E:\MW\SHARED.md
// section 11 "Module guardians"), registered for world 1 with MW_MODULE_GUARDIAN_KEEP_ON_OWNER_DEATH
#define ROWOW_SUMMONPROPERTIES_HOMUNCULUS           6991
#define ROWOW_HOMUNCULUS_BAR_SKILL_COUNT            4       // The pet bar's spell buttons (ACTION_BAR_INDEX_PET_SPELL_START to _END)
#define ROWOW_HM_CLASS_MAX                          6016    // The last class that's pre-renewal's (HM_CLASS_MAX is the Homunculus S's)
#define ROWOW_MERID_MER_ARCHER01                    6017
#define ROWOW_MERID_MER_ARCHER10                    6026
#define ROWOW_MERID_MER_LANCER01                    6027
#define ROWOW_MERID_MER_LANCER10                    6036
#define ROWOW_MERID_MER_SWORDMAN01                  6037
#define ROWOW_MERID_MER_SWORDMAN10                  6046
#define ROWOW_HOM_ST_ACTIVE                         0       // e_homun_state2: homunculus.vaporize
#define ROWOW_HOM_ST_REST                           1
#define ROWOW_HOM_ST_MORPH                          2
#define ROWOW_HOMSET_NO_SUPPORT_SKILL               0x01    // e_hom_setting
#define ROWOW_HOMSET_NO_INSTANT_LAND_SKILL          0x02
#define ROWOW_HOMSET_FIRST_TARGET                   0x04
#define ROWOW_HOMSET_COPY_SPEED                     0x08
#define ROWOW_HOMSET_DISPLAY_LUK                    0x10
#define ROWOW_HOMSET_SAME_MATK                      0x20
#define ROWOW_HOMGRADE_HATE_WITH_PASSION            0       // e_homun_grade
#define ROWOW_HOMGRADE_HATE                         1
#define ROWOW_HOMGRADE_AWKWARD                      2
#define ROWOW_HOMGRADE_SHY                          3
#define ROWOW_HOMGRADE_NEUTRAL                      4
#define ROWOW_HOMGRADE_CORDIAL                      5
#define ROWOW_HOMGRADE_LOYAL                        6
#define ROWOW_MDLF_NORMAL                           0       // e_mob_damagelog_flag
#define ROWOW_MDLF_HOMUN                            1
#define ROWOW_MAX_MER_DISTANCE                      15      // MAX_MER_DISTANCE
#define ROWOW_MIN_DELAY_SLAVE                       200     // MIN_DELAY_SLAVE: the delay of what a client commands
#define ROWOW_FOLLOWER_CORPSE_TIME_IN_MS            2000    // How long its dying frames show before it's taken off the map
#define ROWOW_LOGIN_DEATH_TIME_IN_MS                3000    // After a login, how long before an identity that logged out dead dies again: the client has the form by then
#define ROWOW_EMOTION_DELIGHT                       2       // emotion_type
#define ROWOW_EMOTION_SWEAT                         4
#define ROWOW_EMOTION_FRET                          6
#define ROWOW_EMOTION_THINK                         9
#define ROWOW_EMOTION_KEK                           16
#define ROWOW_EMOTION_PROFUSELY_SWEAT               19
#define ROWOW_EMOTION_SCRATCH                       20
#define ROWOW_EMOTION_OK                            33

// The AI each client runs for its homunculus or mercenary (data\ai\ai.lua, MyState)
enum ROWOWFollowerState : uint8
{
    ROWOW_AI_IDLE_ST,
    ROWOW_AI_FOLLOW_ST,
    ROWOW_AI_CHASE_ST,
    ROWOW_AI_ATTACK_ST,
    ROWOW_AI_MOVE_CMD_ST,
    ROWOW_AI_HOLD_CMD_ST,
    ROWOW_AI_SKILL_AREA_CMD_ST,
    ROWOW_AI_FOLLOW_CMD_ST
};

// s_hom_stats: a homunculus class's base, its growth per level and what evolving adds.  Stats are whole numbers here (the db's), hom.str and the like are in tenths
struct ROWOWHomStats
{
    int32 HP = 0;
    int32 SP = 0;
    int32 Stats[ROWOW_STAT_COUNT] = { };
};

// s_homun_skill_tree_entry
struct ROWOWHomSkillTreeEntry
{
    uint16 SkillID = 0;
    uint16 Max = 0;
    uint16 NeedLevel = 0;
    uint32 Intimacy = 0; // In homunculus.intimacy's units
    bool IsEvolution = false;
    std::vector<std::pair<uint16, uint16>> Need; // Skill and level
};

// s_homunculus_db
struct ROWOWHomunculusDB
{
    uint32 BaseClass = 0;
    uint32 EvoClass = 0;
    std::string Name;
    uint32 FoodID = 0; // item_db Id
    int32 HungryDelay = 60000;
    uint8 Race = ROWOW_RACE_DEMIHUMAN;
    uint8 Element = ROWOW_ELEMENT_NEUTRAL;
    uint8 BaseSize = ROWOW_SIZE_SMALL;
    uint8 EvoSize = ROWOW_SIZE_MEDIUM;
    int32 BaseASPD = 700;
    ROWOWHomStats Base;
    ROWOWHomStats GrowthMin;
    ROWOWHomStats GrowthMax;
    ROWOWHomStats EvolutionMin;
    ROWOWHomStats EvolutionMax;
    std::vector<ROWOWHomSkillTreeEntry> SkillTree;
};

// s_mercenary_db
struct ROWOWMercenaryDB
{
    uint32 ClassID = 0;
    std::string Name;
    uint32 Level = 1;
    ROWOWStatus Status; // Its stats, as they stand before status_calc_misc
    std::vector<std::pair<uint16, uint16>> Skills; // Skill and level
};

// What a homunculus and a mercenary share: the creature that shows it, walked from its master's update, and the AI each client runs for it.  On the master's identity,
// so its master's thread is the only one that touches it
struct ROWOWFollower
{
    uint32 ClassID = 0;
    int32 FollowerType = ROWOW_BL_HOM;
    ObjectGuid CreatureGUID; // The creature, on the master's map
    ROWOWStatus BaseStatus; // base_status
    uint32 HP = 0; // What it has while its creature isn't out; the creature's own HP and SP go by otherwise
    uint32 SP = 0;
    uint64 TeleportTime = 0; // masterteleport_timer: when it's put beside its master, 0 for no timer
    uint64 NextThinkTime = 0; // The AI runs each MIN_FOLLOWERTHINKTIME
    uint64 NextSearchTime = 0; // ... and looks around less often
    uint8 State = ROWOW_AI_IDLE_ST; // MyState
    ObjectGuid Enemy; // MyEnemy
    int32 DestX = 0; // MyDestX, MyDestY
    int32 DestY = 0;
    float DestZ = 0; // The ground of a ground skill's spot
    uint16 Skill = 0; // MySkill, MySkillLevel
    uint16 SkillLevel = 0;
    std::vector<std::pair<int32, int32>> ReservedMoves; // ResCmdList: the rest of a long move
    uint64 RegenHPTime = 0; // regen.tick
    uint64 RegenSPTime = 0;
    uint32 SentHP = 0; // What its window last heard of, for clif_hom_info and clif_mercenary_updatestatus on a change
    uint32 SentSP = 0;
    uint64 NextInfoTime = 0;
    std::unordered_map<uint16, uint64> SkillBlocks; // scd: when each skill can be used again
};

// s_homunculus and homun_data
struct ROWOWHomunData : public ROWOWFollower
{
    ROWOWHomunculusDB const* DB = nullptr; // homunculusDB
    uint32 PrevClass = 0;
    std::string Name;
    uint32 MaxHP = 0;
    uint32 MaxSP = 0;
    uint32 Intimacy = 0;
    int32 Hunger = 0;
    int32 SkillPoints = 0;
    int32 Level = 1;
    uint64 Exp = 0;
    uint64 ExpNext = 0; // exp_next
    bool IsRenamed = false; // rename_flag
    int32 Vaporize = ROWOW_HOM_ST_ACTIVE;
    int32 Stats[ROWOW_STAT_COUNT] = { }; // In tenths (hom.str, ...)
    bool IsAutoFeed = false;
    std::unordered_map<uint16, uint16> Skills; // hskill: known skills, by level (0 known, no point spent)
    uint32 HungryTimer = 0; // ms to the next hom_hungry
    // MW-DEV4 RO-QUEUE 21a: the stock pet frame and bar of its module guardian (memory only: the stance resets at login)
    int16 Stance = -1; // The bar's stance (REACT_PASSIVE, REACT_DEFENSIVE, REACT_AGGRESSIVE); -1 until one is picked: the class's own (HomGetStance)
    std::array<uint32, ROWOW_HOMUNCULUS_BAR_SKILL_COUNT> BarSpellIDs = { }; // The skill buttons of the last bar built (HomGetBarSpellIDs): its signature
    ObjectGuid LastSeenHolderGUID; // The master's pet frame holder at the last bar poll
    ObjectGuid LastSeenCharmGUID; // The master's charm at the last bar poll (21a fix batch, review N-4: a charm's end empties the bar)
    bool IsBarDirty = false; // A class pet was put away (StowCharacterPet): its removal sent an empty bar after the hand-over
    uint64 NextBarCheckTime = 0; // The bar poll's beat (HomUpdatePetBar)
};

// s_mercenary and s_mercenary_data
struct ROWOWMercData : public ROWOWFollower
{
    ROWOWMercenaryDB const* DB = nullptr;
    uint32 KillCount = 0;
    int64 LifeTime = 0; // ms of its contract left, which only run while its master is in the RO world (life_time, contract_timer)
    bool IsDevotion = false; // devotion_flag: it's devoted to its master
};

// A mercenary guild's standing with a character (mercenary_owner)
struct ROWOWMercenaryOwner
{
    int32 ArchFaith = 0;
    int32 ArchCalls = 0;
    int32 SpearFaith = 0;
    int32 SpearCalls = 0;
    int32 SwordFaith = 0;
    int32 SwordCalls = 0;
};

// On a homunculus's or mercenary's creature: its master
struct ROWOWFollowerOwner : public DataMap::Base
{
    ObjectGuid OwnerGUID;
    int32 FollowerType = 0;
    ObjectGuid::LowType IdentityID = 0; // MW-DEV4 RO-QUEUE 21a (Lane Core C-1): the master's identity at the summon, the key of its mod_rowow_homunculus row (HomOnCoreDespawn)
};

// An item a new RO identity starts with (rAthena's start_items_pre)
struct ROWOWStartItem
{
    uint32 ItemTemplateID = 0;
    uint32 Amount = 1;
    uint32 EquipPosition = 0; // ROWOW_EQUIP_POSITION_*, 0 for none
};

// A character's RO identity save slots (Nathan 2026-11-09): three RO characters per WoW character, one of them in use (mod_rowow_identity_slot,
// and mod_rowow_identity_character for the one picked and the zeny they share).  Each identity's rows in the identity tables are keyed by its own ID
// (rAthena's char_id): the character's GUID for the first slot, so the identities from before the slots are its first, and from
// ROWOW_IDENTITY_ID_SLOT_START up for the others, past any character GUID.  The identities share only the zeny and the account's Ragnarok bank
// MW-DEV chunk R3 (research 15e V.6, 2.2-2.4, D531): the save-slot picker is gone (no .ro slot, .ro slotname, ROWOWSLOTS, no slot in memory).  The slot
// tables (mod_rowow_identity_slot, mod_rowow_identity_character.slot) are a read-only record: read at login into the summaries' record
// (ROWOWIdentitySummaries::RecordedSlotIdentityIDs, RecordedPick), never written; only the character delete removes a deleted character's rows.
// ROWOW_IDENTITY_SLOT_COUNT stays for the record (and the carried-set cut's reading of what an old binary had in use)
#define ROWOW_IDENTITY_SLOT_COUNT                   3
#define ROWOW_IDENTITY_ID_SLOT_START                0x80000000u

// The Midgard achievements (Nathan 2026-11-09): earned on the WoW character by what any of its identities reached (the converter's Ragnarok
// AchievementData.csv has the rows, in Other Worlds > Ragnarok; they have no criteria, so only GrantMidgardAchievements gives them).  They have no
// effect since 18.24c (D622, D747: what they unlocked is free or closed for every character); HasMidgardPathfinder, HasMidgardWayfarer and
// HasMidgardWorldwalker stay as plain queries (Wayfarer is the Ragnarok Secondary lock from 18.24a)
#define ROWOW_ACHIEVEMENT_MIDGARD_PATHFINDER              5300 // Base level 10
#define ROWOW_ACHIEVEMENT_MIDGARD_WAYFARER                5301 // Base level 50 (Nathan 2026-12-09 Q1: "granted at base level 50 achieved on a Ragnarok Job")
#define ROWOW_ACHIEVEMENT_MIDGARD_WORLDWALKER             5302 // A Transcendent second job at Job level 70
#define ROWOW_ACHIEVEMENT_MIDGARD_PATHFINDER_BASE_LEVEL   10
#define ROWOW_ACHIEVEMENT_MIDGARD_WAYFARER_BASE_LEVEL     50 // MW-DEV4 GC1 (T280): was 30, the converter's text says Base level 50; the lock it was for is dropped (D10)
// Midgard Worldwalker is no Base level's (Nathan 2026-11-11, was Base level 90): a Transcendent second job (Lord Knight .. Gypsy, their Peco forms
// too) at its max Job level, 70 (IsMidgardWorldwalkerJob)

// Identity per world (Nathan 2026-11-09; ROWOW_WorldIdentity.cpp): the worlds, the identities a character can show in each, and why one can't be
// picked (the lock letters the client is sent in ROWOWIDENT).  Primal Earth and the City of Heroes identity (Nathan 2026-11-16, COHWOW) exist only
// with mod-cityofheroes (ROWOW_WorldIdentityCityOfHeroes.cpp): without it the client is told the first three of each, as before
enum ROWOWWorld : uint8
{
    ROWOW_WORLD_AZEROTH = 0, // The core's map world 0 (MAP_WORLD_AZEROTH): every map no module registered
    ROWOW_WORLD_NORRATH = 1, // mod-everquest's maps (its map world EVERQUEST_MAP_WORLD)
    ROWOW_WORLD_MIDGARD = 2, // The RO maps (map world ROWOW_MAP_WORLD)
    ROWOW_WORLD_PRIMAL_EARTH = 3, // City of Heroes' maps (map world ROWOW_COH_MAP_WORLD, mod-cityofheroes')
    ROWOW_WORLD_COUNT   = 4,
    ROWOW_WORLD_NONE    = 4  // Another game's map (Meridian 59's, ...): no identity is shown there, and none can be picked for it
};
#define ROWOW_WORLD_COUNT_WITHOUT_COH               3       // The worlds a server without mod-cityofheroes tells the client of

// The RO maps' world id in the core's map worlds (MapWorlds.h; E:\MW\SHARED.md sections 1 and 8), and Norrath's (mod-everquest's
// EVERQUEST_MAP_WORLD, named here too so mod-rowow builds without mod-everquest): the core's world numbering (MWWorlds.h)
#define ROWOW_MAP_WORLD                             MW_WORLD_MIDGARD
#define ROWOW_NORRATH_MAP_WORLD                     MW_WORLD_NORRATH
#define ROWOW_COH_MAP_WORLD                         MW_WORLD_PRIMAL_EARTH   // City of Heroes' (mod-cityofheroes' COH_MAP_WORLD)
enum ROWOWWorldIdentityType : uint8
{
    ROWOW_WORLD_IDENTITY_WARCRAFT  = 0,
    ROWOW_WORLD_IDENTITY_EVERQUEST = 1,
    ROWOW_WORLD_IDENTITY_RAGNAROK  = 2,
    ROWOW_WORLD_IDENTITY_CITY_OF_HEROES = 3, // The character's City of Heroes hero in its costume (mod-cityofheroes)
    ROWOW_WORLD_IDENTITY_COUNT     = 4
};
#define ROWOW_WORLD_IDENTITY_COUNT_WITHOUT_COH      3       // The identities a server without mod-cityofheroes tells the client of
#define ROWOW_WORLD_IDENTITY_LOCK_NONE              '0'
// 'P' (Midgard Pathfinder) and 'W' (Midgard Wayfarer) are retired since 18.24c (D747) and never reused: an older client still holds their texts
#define ROWOW_WORLD_IDENTITY_LOCK_NO_RO_CHARACTER   'C'     // No made Ragnarok Online character (MW-DEV R2: any identity, in a save slot or not)
#define ROWOW_WORLD_IDENTITY_LOCK_NO_EVERQUEST      'E'     // The character has no EverQuest look
#define ROWOW_WORLD_IDENTITY_LOCK_BATTLEGROUND      'B'     // In a battleground or arena: the Warcraft identity is shown there, and can't be changed
#define ROWOW_WORLD_IDENTITY_LOCK_COMBAT            'F'     // In combat (since 18.32 an RO fight too: IsInWorldIdentityCombat): no identity can be changed
#define ROWOW_WORLD_IDENTITY_LOCK_NO_COH_HERO       'H'     // The character has made no City of Heroes hero yet
// MW-DEV chunk 18.32 (D747): any identity may show in any world.  'O' is kept only for the Warcraft identity in Primal Earth, while mod-cityofheroes
// has no form body call (COH_IDENTITY_FORM_BODY_API: HasCityOfHeroesFormBodyCall); it is retired once that call is there, and never reused
#define ROWOW_WORLD_IDENTITY_LOCK_PRIMAL_EARTH      'O'     // Warcraft in Primal Earth, only while mod-cityofheroes has no form body call
// MW-DEV chunk G3 (Nathan's descope, 2026-12-15: "Leaving ends it. Things stay in their worlds."): the Ragnarok identity is Midgard's own and is never
// shown out of it.  It takes the place of 'C' out of Midgard (in Midgard nothing locks it, as before)
#define ROWOW_WORLD_IDENTITY_LOCK_MIDGARD_ONLY      'R'     // Ragnarok out of Midgard
// 'M' (the City of Heroes identity in Midgard) is retired since 18.32 (D747) and never reused: an older client still holds its text
#define ROWOW_WORLD_IDENTITY_CHECK_TIME_IN_MS       1000    // How often a character's look is checked against its identity (UpdateWorldIdentity)
// MW-DEV chunk 18.32 (research 18 R4.6, D748): the identity override's mode, one per character (mod_rowow_world_identity_mode; no row is Always).  Only
// out of combat: in combat the world's own identity is shown in place of the pick, which is kept (the pick itself never changes)
enum ROWOWWorldIdentityMode : uint8
{
    ROWOW_WORLD_IDENTITY_MODE_ALWAYS        = 0,    // The pick shows in combat too (no row)
    ROWOW_WORLD_IDENTITY_MODE_OUT_OF_COMBAT = 1,    // The pick shows only out of combat (a row with mode 1)
    ROWOW_WORLD_IDENTITY_MODE_COUNT         = 2
};
// MW-DEV chunk 18.32 (1832-PLAN Q1, 1832-DESIGN-CHECK S1): the one window of the override's combat, so it can be changed in one place.  An RO fight
// doesn't put the character in Warcraft's combat, so an RO hit taken or dealt in the RO form counts as combat this long (lock F, every character);
// and the look of combat (mode 1) is held this long after the last moment of combat, so a slow fighter's look doesn't flap between hits
#define ROWOW_WORLD_IDENTITY_FIGHT_WINDOW_IN_MS     5000
// The mount display of a character shown riding its Peco in place of its WoW mount (RefreshWorldIdentityMount): a display no client or server has, so
// it stays mounted for both (the field isn't 0) with no mount model made
#define ROWOW_MOUNT_DISPLAY_ID_NONE                 0x7FFFFFF0
// MW-DEV4 chunk 18.32b (D37 addendum, Nathan 2026-12-18: "For now, no gear"): a viewer that hides other worlds' identities sees a hidden hero as its
// plain race body with no worn items drawn.  The one switch for that: true draws the race body in its Azeroth appearances instead (the same branch
// writes Player::GetWorldLookEntry(MW_WORLD_AZEROTH, ...) in place of nothing: ROWOW_ContentUnitScript::PatchHiddenIdentity)
#define ROWOW_HIDE_OTHERS_RACE_BODY_SHOWS_GEAR      false
// What a hiding viewer is shown in place of another player's outside-world identity (ROWOWMod::GetHiddenIdentityLook)
enum ROWOWHiddenLook : uint8
{
    ROWOW_HIDDEN_LOOK_NONE      = 0, // Nothing hidden: the subject as it shows itself
    ROWOW_HIDDEN_LOOK_RACE_BODY = 1, // Azeroth, Norrath: a City of Heroes hero drawn as its race's body (display and native display), no mirror bit
    ROWOW_HIDDEN_LOOK_HERO      = 2, // Primal Earth: an EverQuest look over the hero drawn as the hero (the display back to the native display), no mirror bit
    ROWOW_HIDDEN_LOOK_SPRITE    = 3  // MW-DEV4 T1284: Midgard: another world's identity in the RO form drawn as the job sprite (KeptLookSpriteDisplayID), no mirror bit
};

// A character's identity for each world (mod_rowow_world_identity), kept on the player while logged in, apart from its RO identity (which is its
// save slot's).  Only the player's own thread touches it
struct ROWOWWorldIdentityState : public DataMap::Base
{
    bool IsLoaded = false;
    uint8 Chosen[ROWOW_WORLD_COUNT] = { ROWOW_WORLD_IDENTITY_WARCRAFT, ROWOW_WORLD_IDENTITY_EVERQUEST, ROWOW_WORLD_IDENTITY_RAGNAROK, ROWOW_WORLD_IDENTITY_CITY_OF_HEROES }; // What was picked (the world's own until then)
    uint32 CheckTimer = ROWOW_WORLD_IDENTITY_CHECK_TIME_IN_MS; // Starts due
    std::string SentMessage; // The last ROWOWIDENT the client was sent: sent again only when it changes
    bool IsOnMount = false; // Was on a WoW mount at the last update: the look is made right at once when it changes (UpdateWorldIdentity)
    uint32 MountSpellID = 0; // ... and the spell of that mount's aura (one mount cast over another never leaves the character off a mount)
    uint32 HiddenMountDisplayID = 0; // The mount's own display while the Peco is shown in its place (RefreshWorldIdentityMount): put back when it no longer is
    uint32 LookIllusionSpellID = 0; // The looks the character had on at the last refresh (0 for none): one that has gone since (a profile swap, a
    uint32 LookEverQuestSpellID = 0; // dispel) is put back at once, not at the next check (UpdateWorldIdentity)
    bool HasByHandLook = false; // A look put on by hand was over the identity's at the last refresh: the identity's is made right as soon as it ends
    bool IsArrivalCheckPending = false; // The character arrived on a map wearing its look (RefreshWorldIdentityLook's isArriving): checked again in its first update there
    uint32 LookSpellIDBeingAdded = 0; // The look AddWorldIdentityAura is putting on right now: its aura isn't client hidden yet while the core applies it
    uint8 Mode = ROWOW_WORLD_IDENTITY_MODE_ALWAYS; // MW-DEV chunk 18.32 (D748): ROWOW_WORLD_IDENTITY_MODE_*, the character's (read with the picks, at its first use)
    // MW-DEV chunk 18.32: the combat flip (mode 1).  Times are GameTime ms, 0 for never (1832-DESIGN-CHECK S4)
    uint64 LastROHitMS = 0; // The last RO hit taken or dealt in the RO form, by the character or its homunculus or mercenary (OnDamage; every character: lock F)
    uint64 LastFightMS = 0; // Mode 1 only: the last update in Warcraft's combat or attacking a living victim in the RO form (the look's hold)
    bool WasCombatLookShown = false; // Mode 1 only: the look of combat was due at the last update (UpdateWorldIdentity: a change makes the check due)
    // 1832-DESIGN-CHECK S0: what RefreshWorldIdentityLook last showed, for readers on any thread of the map (GetShownWorldIdentity: no create, no query)
    uint8 ShownWorld = ROWOW_WORLD_NONE;
    uint8 ShownIdentity = ROWOW_WORLD_IDENTITY_WARCRAFT;
    // MW-DEV4 29-L O1 (D1222, PLAN-C8 Rev 1): the identity shown in the pick's place for an Ability Link's trigger (ROWOW_WORLD_IDENTITY_COUNT: none), and
    // when it ends by itself should the core never end it (GameTime ms).  Memory only: the pick is neither changed nor saved, nor is the client told
    uint8 AssumedIdentity = ROWOW_WORLD_IDENTITY_COUNT;
    uint64 AssumedUntilMS = 0;
    // MW-DEV4 T1316 B3: the Midgard class a character service picked (0 none), read once, only while the core holds picks to land (HasPendingServicePicks)
    bool IsServicePickRead = false;
    uint16 ServicePickClassID = 0;
    // MW-DEV4 chunk 18.32b (D749, D37): the viewer setting "Hide other worlds' identities" (mod_rowow_world_identity_hide; no row is off), read with
    // the picks.  Read by OnPatchValuesUpdate on the map thread for the viewer, which is on the wearer's map; written only by .identity hideothers
    // (the world thread, the maps idle)
    bool HideOthers = false;
    // MW-DEV4 T1284 (PLAN-T1284 design K, K2): in Midgard in the RO form with another world's identity shown (no look put on by hand, no shapeshift form
    // with its own model), the display the job sprite's illusion would set (GetIllusionDisplayIDForPlayer), else 0.  While it is set the sprite's look
    // auras stay on the unit (GetKeptLookIllusion) and only hiding viewers get them (KeptLookSubjects).  Written by RefreshIllusionDisplay (the player's
    // own thread); read by OnPatchValuesUpdate for the viewers on its map
    uint32 KeptLookSpriteDisplayID = 0;
    // The last "world identity:" DEBUG line's facts (mode 1 only; INFO before the 18.32 fix batch): a new line only when one of them changes (1832-DESIGN-CHECK N2, S9)
    struct LoggedLookFacts
    {
        uint8 World = ROWOW_WORLD_NONE;
        uint8 Shown = ROWOW_WORLD_IDENTITY_WARCRAFT;
        uint8 Pick = ROWOW_WORLD_IDENTITY_WARCRAFT;
        bool IsCombatLook = false;
        uint32 DisplayID = 0;
        uint32 NativeDisplayID = 0;
        uint32 TransformSpellID = 0;
        bool operator==(LoggedLookFacts const& other) const
        {
            return World == other.World && Shown == other.Shown && Pick == other.Pick && IsCombatLook == other.IsCombatLook && DisplayID == other.DisplayID
                && NativeDisplayID == other.NativeDisplayID && TransformSpellID == other.TransformSpellID;
        }
    };
    bool HasLoggedLook = false;
    LoggedLookFacts LoggedLook;
};

// Optional content (ROWOW_Content.cpp): a player may leave Ragnarok Online's content off its client (the launcher's checklist).  The client tells
// in CMSG_AUTH_SESSION, in the high byte of its client data version (the client's MWContent::GetContentFlags)
#define ROWOW_CONTENT_FLAG_RAGNAROK                 0x01    // The client has Ragnarok Online's content (its patches)
#define ROWOW_CONTENT_FLAG_REPORTED                 0x80    // The client reports its content: one that doesn't (older) has all of it
#define ROWOW_CONTENT_FLAGS_SHIFT                   24
#define ROWOW_CONTENT_OVERRIDE_AUTO                 -1      // .ro content: what the client says (no override)
#define ROWOW_CONTENT_OVERRIDE_OFF                  0       // ... treated as without Ragnarok Online's content, whatever it says
#define ROWOW_CONTENT_OVERRIDE_ON                   1       // ... treated as with it
#define ROWOW_RO_SPELL_ID_FIRST                     200000  // The converter's Ragnarok Online spells (as the client's Unit_C.cpp RO_SPELL_ID_FIRST/LAST)
#define ROWOW_RO_SPELL_ID_LAST                      248999
#define ROWOW_RO_LOOK_SPELL_ICON_ID                 497     // ConfigurationRagnarok.ILLUSION_RO_SPELL_ICON_ID: the illusions and the auras of their looks

// What the player's client has of the optional content, as it logged in (or as .ro content overrides it).  Written on the world thread (the login,
// .ro content) while no map updates; read by the map thread the player is on (what it is sent)
struct ROWOWContentState : public DataMap::Base
{
    bool HasRagnarok = true;
    bool WasLoginRelocated = false; // Logged in on an RO map without the content: put at its way out (GetContentWayOut) before it was placed on a map
    ROWOWPosition RelocatedFrom; // Where it logged out in the RO world (its identity's way back in once it has the content)
    bool IsWayOutPending = false; // On an RO map without the content as it arrived (a login onto the character still in the world): taken out at its next update
};

// A player's RO identity (mod_rowow_identity and the tables beside it), kept on the player while logged in.  Only the player's own
// thread (its session's and map's updates) touches it
struct ROWOWIdentity : public DataMap::Base
{
    ObjectGuid::LowType CharacterGUID = 0; // The WoW character's GUID (fame's lists and forged items name the character)
    // status.char_id: the key of the identity's rows.  MW-DEV chunk R3 (research 15e D531): 0 is the empty identity, in use while no Ragnarok class is
    // active (the Primary's, else the Secondary's link is in use otherwise): nothing of it is made, it holds only what the identities share (the zeny,
    // the head, the options, the job history, the account's variables), and no row is ever keyed by 0 (SaveIdentity, EnterROForm, CreateIdentity, the
    // reset and every identity-keyed writer refuse it: K1)
    ObjectGuid::LowType IdentityID = 0;
    // MW-DEV stage 10 chunk 10.3 (ROWOW_ClassHandler.cpp): the Ragnarok class (mw_class.class_id of world 1) this identity belongs to
    // (mod_rowow_class_identity), 0 for an unaligned identity, which plays as before
    uint16 ClassID = 0;
    bool IsZenyShared = false; // Zeny holds the slots' shared zeny (one of them has had an identity), which a new identity keeps rather than start with its own
    bool IsLoaded = false; // Set by GetIdentity BEFORE the slots and rows load (a re-entrant GetIdentity returns this object): not "its values are read"
    // MW-DEV chunk R1 batch 2 (Lane Core's TODO row from R1-REVIEW N4, T277): its own rows are read (LoadIdentityRows finished; or it is a new identity
    // after .ro identity reset, with no rows).  Until then Exists, the job, the levels, the memo and ClassID mean nothing: GetFirstClassFor,
    // CanSeatROClassOnMap, IsInUseIdentityOpenForClass and LinkClassIdentity test it (the login's repair runs before it, SelectActiveClassIdentityAtLoad)
    bool AreRowsLoaded = false;
    bool Exists = false; // Made on the first entry into the RO world
    uint16 JobID = ROWOW_JOB_NOVICE;
    uint32 BaseLevel = 1;
    uint32 BaseExp = 0;
    uint32 JobLevel = 1;
    uint32 JobExp = 0;
    uint32 StatusPoints = 0;
    uint32 SkillPoints = 0;
    uint32 Stats[ROWOW_STAT_COUNT] = { 1, 1, 1, 1, 1, 1 };
    uint32 HP = 0;
    uint32 SP = 0;
    uint32 Zeny = 0;
    ROWOWPosition SavePoint;
    ROWOWPosition LastPosition; // Where the identity last left the RO world, which the world travel spell goes back to
    ROWOWPosition ReturnPosition; // Where the character entered the RO world from: its world's travel spell is the way out on the form's bars, and GetContentWayOut goes there
    // The return tether (Nathan 2026-11-10, ROWOW_ReturnTether.cpp; mod_rowow_identity_tether): where the last return-to-save teleport left from, for
    // ReturnTetherRemainingMS more, which counts down only while this identity is played in the RO world (Nathan 2026-11-11).  Clicking its aura off goes back there
    ROWOWPosition ReturnTetherOrigin;
    uint32 ReturnTetherRemainingMS = 0;
    bool IsReturnTetherUsePending = false; // Its aura was clicked off: the player's next update takes it back (UseReturnTether)
    std::string ReturnTetherPlaceName; // The origin's place, as the save point's is named ("Mt. Mjolnir"): empty until it's looked up (not saved)
    ROWOWPosition SentSavePlacePoint; // The save point the client was last told the place of (ROWOWSAVE; world thread)
    bool IsSavePlaceSent = false;
    uint8 HairStyle = 1;
    uint8 HairColor = 0;
    // The character's look, shared by its identities (Nathan 2026-11-09; mod_rowow_identity_character and mod_rowow_identity_job_history, kept through
    // a change of the identity in use and an identity reset).  One head: HairStyle and HairColor above are the character's once one of its identities is made
    // (IsHairShared; before that they're what a new identity starts with), and the job sprite shown is the job of the identity in use, or one picked from
    // the jobs the character's identities are or have been (see GetIdentityLookJob)
    bool IsHairShared = false;
    std::set<uint16> JobHistoryJobIDs; // Every job reached in any slot, with the jobs leading to it (RecordJobHistory)
    int32 SpriteJobID = -1; // The job whose sprite is shown (Options > Interface > Ragnarok, .ro spritejob): -1 the job of the slot in use
    bool IsPecoMountLookEnabled = true; // Out of Midgard, on a ground mount, a Peco rider's sprite shows its Peco in the mount's place (Options > Interface > Ragnarok, .ro pecomount; IsPecoShownForMount)
    bool IsAutolootEnabled = false; // A monster's drops the character has the loot priority on go into its bags when they fit (Options > Interface > Ragnarok, .ro autoloot; MobDropAutoloot)
    bool IsWarcraftHPRegen = true; // HP Regen Type (Options > Interface > Ragnarok, .ro hpregen; UpdateNaturalRegen): Warcraft's out of combat regen, or RO's natural regen
    bool IsFiveSecondRuleSPRegen = true; // The five second rule SP regen on top of RO's (Options > Interface > Ragnarok, .ro spregen; UpdateNaturalRegen)
    std::map<uint8, uint32> ActionsByButton; // The RO form's own action bars (packed action and type, as SMSG_ACTION_BUTTONS sends them)
    bool AreActionsChanged = false;
    // The RO equipment worn, in world equipment's container (ROWOW_WorldEquipment.cpp): its index.  MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16):
    // with the class's equipment, the items worn by every group's choice (any class slot's); each entry's wearing class is its group's choice
    // (GetWornItemClassSlot)
    std::map<uint32, ObjectGuid::LowType> ItemGUIDsByEquipPosition;
    bool IsEquipmentChanged = false;
    // MW-DEV4 chunk R8b-2 (R8b-PLAN 3.3): an RO item went on or came off a stock slot or a class container (OnPlayerEquip, OnPlayerUnequip mark it
    // only, never at a load); the next update rebuilds the index from the class's groups (R8b-3).  Never set while GetROClassEquipmentGroupMask() is 0
    bool IsWornIndexDirty = false;
    // MW-DEV4 chunk R8b-3 (R8b-PLAN 3.3): the chosen RO groups' items (MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): every group's choice
    // and item, whichever class chose it) as of the last build (GetWornIndexSignature), so OnPlayerUpdate
    // rebuilds after a change no hook reported (a choice change, a seat change, a destroy, a sale, a mail); IsWornIndexBuilt: built once
    uint64 WornIndexSignature = 0;
    bool IsWornIndexBuilt = false;
    std::map<uint32, ObjectGuid::LowType> LegacyEquipmentRows; // mod_rowow_identity_equipment's, from before world equipment: moved in once (ActivateIdentityEquipment)
    bool IsLegacyEquipmentDeletePending = false; // Those rows go with the next save of the inventory, in which the moved items' rows are written
    bool IsWorldEquipmentActivationPending = false; // Loaded before the core's world equipment: put in use by the player's own update (ROWOW_ItemScripts.cpp)
    std::string SentCardsMessage; // What the client's RO interface was last told of the cards in the bags' items
    uint32 EquipmentCheckTimer = 0;
    uint32 CanUseItemTime = 0; // canuseitem_tick: when the next item can be used (game time, milliseconds)
    uint64 CanEquipTick = 0; // canequip_tick: no equipment goes on before it (Desperado), in the skill engine's ticks
    std::unordered_map<uint32, uint32> ItemDelayEndTimes; // By item_db Id: when each item with a reuse delay can be used again
    bool IsIdentifyMenuOpen = false; // A Magnifier's list of items to appraise is up (menuskill_id MC_IDENTIFY)
    uint8 StorageFlag = 0; // state.storage_flag: a Kafra opened its storage (1, the bank window) on this map, until it leaves the map
    uint32 StorageZenyShown = 0; // The zeny last sent for the Ragnarok tab's corner
    std::map<uint16, uint16> SkillLevelsByID; // The skills learned (mod_rowow_identity_skill), and their levels
    bool AreSkillsChanged = false;
    std::set<uint16> TreeSkillIDs; // The skills of the tree it may use and raise now, learned or not (pc_calc_skilltree sets their id)
    uint16 CloneSkillID = 0; // cloneskill_idx: the skill Plagiarism copied (SKILL_FLAG_PLAGIARIZED, from CLONE_SKILL while it knows Plagiarism)
    uint16 CloneSkillLevel = 0; // ... and its level (CLONE_SKILL_LV, at most Plagiarism's)
    std::vector<uint32> SkillSpellIDs; // The learned skills' spells, which the character knows while in the form
    // MW-DEV 75d (PLAN-75d 2, Lane Core M1): the two shares of SkillSpellIDs, sorted, empty out of the form: the body's own (its tree, its temporary,
    // item and Plagiarism skills) and the attached lent part's (31-B23).  A spell in both is in both.  0x560 owners (GetSeatedAbilities) read them
    std::vector<uint32> OwnSkillSpellIDs;
    std::vector<uint32> LentSkillSpellIDs;
    std::string SentSkillsMessage; // What the client's RO interface was last told of the skills
    ROWOWScriptVariables Variables; // Its character variables (rAthena's char_reg_num and char_reg_str, mod_rowow_identity_variable), like
                                    // jobchange_level and the NPC scripts' quest variables; saved when ChangedElements has any
    ROWOWScriptVariables AccountVariables; // Its account's (#name and ##name, mod_rowow_account_variable), loaded and saved with it
    // MW-DEV chunk RO-H1b fix batch (H1B-REVIEW Q1): its account is being deleted (OnBeforeAccountDelete, the world thread, before the kick):
    // AccountVariables are never written again (SaveIdentityScriptVariables), even one a logout script sets during the kick.  Dies with the player
    bool IsAccountDeleted = false;
    ROWOWScriptVariables PlayerVariables; // @name: the NPC scripts' variables until logout
    std::unique_ptr<ROWOWScriptContext> NpcRun; // The NPC script run talking with it (one at a time), waiting for its answer
    std::deque<ROWOWNpcEvent> QueuedNpcEvents; // eventqueue: events for it that came during its run, run after it (npc_event_dequeue)
    uint32 NpcTouchMapID = 0; // The cell its OnTouch areas were last checked on (they're checked when it moves to another)
    int32 NpcTouchX = -1;
    int32 NpcTouchY = -1;
    std::vector<uint32> AreaNpcIDs; // areanpc: the NPCs whose OnTouch (or click) it set off and whose area it's still on
    std::vector<uint32> OnTouchNpcIDs; // npc_ontouch_: the NPCs whose OnTouch_ it set off and whose area it's still on
    uint32 NpcRangeCheckTimer = 0;
    uint32 WaitingRoomCheckTimer = 0;
    std::string SentWaitingRoomMessage; // What its client was last told of the rooms and shop signs in sight (cleared to send them again)
    uint32 ChatRoomID = 0; // chatID: the room it's in, which keeps it from moving (pc_cant_act).  Its own thread or the world update's
    int64 KillerRID = 0; // killerrid, killedrid and killedgid: who last killed it, and what it last killed (the die and kill events read them)
    int64 KilledRID = 0;
    int64 KilledGID = 0;
    std::vector<ROWOWQuestEntry> Quests; // quest_log: the quest log, the active and inactive quests first, then the completed ones
    bool AreQuestsChanged = false;
    std::array<ROWOWCartItem, ROWOW_MAX_CART> CartItems; // Its cart's items (mod_rowow_identity_cart), by cart slot
    int32 CartNum = 0; // cart_num: the slots in use
    int32 CartWeight = 0; // cart_weight and cart_weight_max, in tenths (item_db's Weight)
    int32 CartWeightMax = 0;
    bool AreCartItemsChanged = false;
    std::string SentCartMessage; // What the client's RO interface was last told of the cart
    std::array<ROWOWMemoPoint, ROWOW_MAX_MEMOPOINTS> MemoPoints; // memo_point (mod_rowow_identity_memo)
    bool AreMemoPointsChanged = false;
    uint16 MenuSkillID = 0; // menuskill_id and menuskill_val: a skill's menu is open (the Warp Portal or Teleport destinations, the Pushcart's
    int32 MenuSkillValue = 0; // shop setup), and what it was cast with (Warp Portal's cell, x << 16 | y)
    int32 MenuSkillValue2 = 0; // menuskill_val2: Weapon Repair's level
    ObjectGuid MenuSkillTargetGUID; // menuskill_val as a unit: whose items Weapon Repair's list shows
    float MenuSkillZ = 0; // The ground height of a Warp Portal's cell
    bool IsVending = false; // state.vending: its shop is open
    std::unique_ptr<ROWOWBuyingStore> BuyingStore; // state.buyingstore: its buying store is open
    uint8 BuyingStoreSlots = 0; // buyingstore.slots: the setup window is open, for that many items
    uint32 VendingID = 0; // vender_id: a shop's own, which a purchase names
    std::string VendingTitle; // message
    std::vector<ROWOWVendingItem> VendingItems; // vending (vend_num items)
    uint8 VendSkillLevel = 0; // vend_skill_lv
    std::vector<ROWOWActiveAutoBonus> ActiveAutoBonuses; // The autobonuses going (their active timers)
    uint64 InvincibleEndTime = 0; // invincible_timer: no monster or skill targets it until then (after arriving on a map or reviving), 0 for none
    float InvinciblePositionX = 0; // Where it stood when it got it, which moving away from ends it
    float InvinciblePositionY = 0;
    bool IsSitting = false; // pc_issit as skill_sit last saw it (sitting down and standing up, from the player's update)
    bool IsGangsterParadise = false; // state.gangsterparadise: sitting by another sitting Rogue, monsters leave it alone
    bool IsTaekwonRest = false; // state.rest: a Taekwon sitting with another (Peaceful Break, Happy Break's regen)
    std::map<uint16, uint16> TempSkillLevelsByID; // SKILL_FLAG_TEMPORARY: skills it has for now, unsaved and not raised (a spirit link's, a Bard's or
                                                  // Dancer's linked songs), worked out by pc_calc_skilltree
    std::map<uint16, uint16> ItemSkillLevelsByID; // ADDSKILL_TEMP and ADDSKILL_TEMP_ADDLEVEL: the skills its equipment's scripts grant, and their levels with them
                                                  // (StatusCalcPCItems redoes them on each status calculation), which overrule the learned level
    std::map<uint16, uint16> SentItemSkillLevelsByID; // ... as its spells and skill window last had them
    bool IsFamousPotion = false; // potion_flag 2: the potion used now is a Fame Top 10 Alchemist's
    bool IsDoriDori = false; // state.doridori: /doridori doubles the next skill SP regen
    int32 Fame = 0; // status.fame
    int32 PotionSuccessCounter = 0; // potion_success_counter: condensed potions brewed in a row
    uint8 SuperNoviceCallFlag = 0; // state.snovice_call_flag: how far a Super Novice is in the Guardian Angel prayer (its lines said)
    uint16 SpiritSkillID = 0; // The spirit linking it (its SC_SPIRIT's val2), which pc_calc_skilltree reads for the spirit skills
    bool IsSuperNoviceDeadFlag = false; // state.snovice_dead_flag: its angel saved it from death, until its next base level
    bool IsNoSaveLoginPending = false; // Logged in on a nosave map: the save point is next (CheckNoSaveArrival)
    bool IsFollowerHeld = false; // UpdateFollowers holds a follower: a delete waits for it (FollowerDeletePending)
    bool IsHomunculusDeletePending = false; // HomDelete, waiting
    int32 MercenaryDeleteReply = -1; // MercenaryDelete's reply, waiting, -1 for none
    uint32 Option = 0; // status.option: the options kept with the identity (a Knight's or Crusader's Peco, ROWOW_OPTION_RIDING), saved with it
    std::unique_ptr<ROWOWPetData> Pet; // pd and status.pet_id: the pet that's out (mod_rowow_pet, with IsIncubate 0), null for none
    std::unique_ptr<ROWOWHomunData> Homunculus; // hd and status.hom_id: the character's homunculus (mod_rowow_homunculus), whether or not it's out, null for none
    std::unique_ptr<ROWOWMercData> Mercenary; // md and status.mer_id: the mercenary under contract (mod_rowow_mercenary), null for none
    ROWOWMercenaryOwner MercenaryOwner; // arch_faith and the like (mod_rowow_mercenary_owner)
    int32 FollowerOrderType = ROWOW_BL_HOM; // Whose ground order the next ROWOW_SPELL_FOLLOWER_ORDER is
    ObjectGuid PetCatchTargetGUID; // What the taming item's spell picked, for pet_catch_process_start
    uint32 PartyUpdateTimer = 0; // Time since UpdateParty last looked at its group
    uint32 PartyGroupGUID = 0; // The party it's in the member table of (ROWOWParty), 0 for none
    uint32 PartyBaseLevel = 0; // ... and the level and job that has of it
    uint16 PartyJobID = 0;
    std::array<ObjectGuid, ROWOW_MAX_DEVOTION> DevotionGUIDs; // devotion: the players its Devotion protects, by slot (a slot holds while that
                                                              // player's SC_DEVOTION names this one and the slot)

    bool WasInFormAtLoad = false; // Saved in the form: logged out in the RO world, or the server stopped with the character in it

    // MW-DEV chunk W3a (research 19 section 3.4; ROWOW_CarriedSetCut.cpp): the identity has a row in mod_rowow_identity_carried_migration, so its
    // carried_set column and put away rows are a record, never read again; its Ragnarok set waits in mod_rowow_identity_carried_pending for its class
    // inventory.  MW-DEV chunk W3b (research 19 option B): no identity swaps a carried set any more, marked or not.  RecordedCarriedSet is the column as
    // the load read it, for EVERY identity (W3b review M4: a save writes it back unchanged, so an identity the cut skipped keeps its state for the next
    // start's cut); a new identity's is NONE, and a reset's new identity keeps the old one's
    bool IsCarriedSetCut = false;
    uint8 RecordedCarriedSet = ROWOW_CARRIED_SET_NONE;
    // MW-DEV chunk W3b (plan 5.2, review S1): a new identity (InitNewIdentity) is made after the cut: its marker (outcome 4) goes into the transaction of
    // its saves (SaveIdentity: INSERT IGNORE, so a reused ID's marker stays as it is) for the rest of the session, beside its row's REPLACE
    bool IsCarriedSetCutMarkerPending = false;

    ROWOWStatus BaseStatus; // base_status: from the job, stats, gear and skills (status_calc_pc_sub)
    ROWOWStatus Status; // battle_status: the base status with the statuses' changes (status_calc_bl_main); what the RO rules read
    // MW-DEV chunk R7a (R7a-DESIGN-CHECK S7): when SendROStatusToClient last worked the status out OUT of the form (GetTick, 0 for never or since the
    // form's own send).  A request (.ro status, .ro sync) within a second of it sends Status as it is; a change site always works it out again.  Memory only
    uint64 OutOfFormStatusComputedAt = 0;
    bool IsOutOfFormStatusComputing = false; // MW-DEV chunk R7a: SendROStatusToClient's out-of-form compute is running (a script's send inside it sends nothing)
    std::vector<ROWOWSavedStatusChange> SavedStatusChanges; // The statuses kept while out of the form (sc_data), and as last saved
    bool AreStatusChangesChanged = false;
    uint32 RegenHPTimer = 0; // Time since the last natural HP and SP regen tick
    std::vector<ROWOWTimedBonus> TimedBonuses; // The worn items' HP and SP gains and losses every so often (UpdateTimedBonuses)
    uint32 DruidFormPowerTimer = 0; // Time since a Cat or Bear Form's energy or rage last changed (UpdateDruidForm)
    bool WasInDruidForm = false; // A Druid form was on at the last update (UpdateDruidForm puts the attack delay back when it goes)
    uint32 RegenSPTimer = 0;
    uint32 SkillRegenHPTimer = 0; // The regen skills' ticks (sregen and ssregen's tick), in ms scaled by the regen rate
    uint32 SkillRegenSPTimer = 0;
    uint32 SitSkillRegenHPTimer = 0;
    uint32 SitSkillRegenSPTimer = 0;
    uint32 RestingHPTimer = 0; // Resting Restoration (HP) and (SP): time sat still out of combat with Basic Skill 8, scaled by the regen rate (UpdateRestingRestoration)
    uint32 RestingSPTimer = 0;
    uint32 SinceSPUseTime = 5000; // The five second rule SP regen (IsFiveSecondRuleSPRegen): time since a skill last spent SP, up to 5000 ms
    float MergedSPRegenRemainder = 0.f; // ... the SP owed but not yet given (under a point)
    std::string SentSkillSPCosts; // The skills' SP costs as last sent (ROWOWSPCOST, UpdateSkillSPCosts), and the time since they were last worked out
    bool IsSkillSPCostsSent = false;
    uint32 SkillSPCostTimer = 0;
    // MW-DEV4 30-M5 (Lane RO), memory only: the Meta regen tick (11 HealthRegenPct, 12 PowerRegenPct; ROWOWMod::UpdateMetaRegen): its 1 s timer, the
    // fraction owed and not yet given per pool, and what it gave since the login (GM .ro meta).  MetaBonusRefreshes: the status recalcs
    // OnPlayerMetaBonusChanged made in the form (the PERF row)
    uint32 MetaRegenTimer = 0;
    double MetaRegenHPCarry = 0.0;
    double MetaRegenSPCarry = 0.0;
    uint64 MetaRegenHPGiven = 0;
    uint64 MetaRegenSPGiven = 0;
    uint32 MetaBonusRefreshes = 0;
    // MW-DEV4 30-M5, memory only: the last BattleCalcAttack of a follower of this player (Meta 17): its damage before and after the factor, which
    // follower (ROWOW_BL_HOM, ROWOW_BL_MER) and how many such attacks since the login (GM .ro meta)
    int64 MetaLastPetDamagePre = 0;
    int64 MetaLastPetDamagePost = 0;
    int32 MetaLastPetFollowerType = 0;
    uint32 MetaPetAttacks = 0;
    // MW-DEV4 30-M5, memory only: the last SP-restoring skill this player cast or item it used (Meta 40, MetaSPRestore): its SP before
    // and after the factor, and how many
    int32 MetaLastSPRestorePre = 0;
    int32 MetaLastSPRestorePost = 0;
    uint32 MetaSPRestores = 0;
    // MW-DEV4 36-X10, memory only: the per-cast latches (MetaMechOnCastEnd), one per skill (a ground skill's units hit on while other skills are
    // cast; Lane Two's review F2): Elemental Balance's percent for its hits (20) and Lucky Strike's state (26).  A recast of the skill replaces its
    // latch; one is read only for META_MECH_LATCH_MS after its cast, and never by an autospell's hits (SkillAutoCast: no cast end of its own)
    struct MetaCastLatch
    {
        uint64 Tick = 0;
        int32 ElementalPct = 0;
        bool LuckyReady = false; // 26: the ready buff was up at the cast end and the skill can crit: its first hit that wouldn't crit spends it
        bool CritForced = false; // 26: spent on this cast: every later hit of the cast crits too
    };
    std::unordered_map<uint16, MetaCastLatch> MetaCastLatches;
    int32 MetaMechSPCarry = 0; // 28: the hundredths of an SP the landed autoattacks' 1% left over (a 40 SP pool earns 0.4 a hit)

    // A form change made before the character was in the world (arriving on a map), finished once it's in the world
    bool IsFormArrivalPending = false;
    bool IsFormDeparturePending = false;
    bool IsNewIdentityPending = false; // The first entry, whose start items are given once in the world
    // MW-DEV chunk W3b phase B (O-162, PHASEB-PLAN 15.1 and 15.2): made again after .ro identity reset (its marker kept, its row gone: IsCarriedSetCut
    // with Exists false, read before InitNewIdentity marks every new identity cut).  Such an identity keeps its bags, items, worn set, cart and family,
    // gets no start items and no start bags (MakeNewIdentity, GiveNewIdentityStartItems).  IsCartKeptByReset: the reset copied the cart into this
    // object in the same session (the cart in memory IS the cart: nothing is read, its rows are not rewritten); after a relog it is false and the
    // creation reads the kept cart rows (LoadIdentityCart)
    bool IsRemadeByReset = false;
    bool IsCartKeptByReset = false;
    // MW-DEV chunk W3b phase B fix batch (review S2, B-2): made again after a reset, and not saved since (MakeNewIdentity).  Its first save deletes the
    // old script variables, homunculus and mercenary rows in its own transaction (SaveIdentity): the reset's commit is not waited, and those three are
    // written only when something is there, so a failed reset commit would bring them back
    bool IsResetCleanupPending = false;
    // MW-DEV chunk W3b phase B (delta 1, PHASEB-PLAN 6): the start store of a new identity (its Adventurer's Bags and the start items not worn), done by the
    // session update once its class's set is adopted and its inventory loaded (RunStartStore); else mailed (no class, 30 s, a logout, the identity in use
    // changing first).  StartStoreItems: (entry, amount) still owed; StartStoreWaitStartMS: when the 30 s wait for the inventory began (0: not yet).
    // MW-DEV4 chunk R8b-4 (R8b-PLAN 3.5): with the class's equipment (IsWornIndexFromClass) the start items to be worn are owed here too, with their
    // equip position: RunStartStore stores each in the class inventory, then wears it (PCEquipItem); a refused wear leaves it in the bags
    bool IsStartStorePending = false;
    uint32 StartStoreWaitStartMS = 0;
    std::vector<ROWOWStartItem> StartStoreItems;
    // MW-DEV stage 10 chunk 10.11's fix batch (N4): the pet and the followers were put away for a far teleport (OnPlayerBeforeTeleport) on this map and
    // instance.  A teleport refused after that hook (its delayed re-entry refused by the core or another hook, a map's refusal) brings them back at the
    // next update on the same map (ROWOW_IdentityPlayerScript::OnPlayerUpdate); an arrival on a map forgets it (CompleteROFormChange)
    bool AreCompanionsAwayForTeleport = false;
    uint32 CompanionsAwayMapID = 0;
    uint32 CompanionsAwayInstanceID = 0;
    uint64 WorldTravelRequestTick = 0; // When the Ragnarok page's Enter button asked for the world travel spell (.ro enter): a busy test (IsWorldTravelRequested)
    // MW-DEV chunk R3 (R3-REVIEW N2): when EnterROForm last logged its refusal for the empty or an unlinked identity (0: never).  Once per
    // ROWOW_FORM_REFUSAL_LOG_TIME_IN_MS: a character with no seatable class is refused at every CompleteROFormChange.  A swap makes the object again,
    // so a new identity in use logs again at once
    uint64 FormRefusalLogTick = 0;
    bool IsLeavingForReset = false; // .ro identity reset takes the form off, on an RO map too, where CompleteROFormChange would put it back on
    bool IsArrivalFloorCheckPending = false; // Arrived on an RO map: the next update checks it isn't left in the air (CheckArrivalFloor)
    bool IsTeleportEntryLookPending = false; // An RO teleport (CLR_TELEPORT) is under way: its entry effect plays once it has landed (UpdateTeleportEntryLook)
    bool IsMidgardAchievementCheckPending = false; // A Midgard achievement was due while it couldn't be earned (GM mode, loading): UpdateMidgardAchievementCheck
    uint32 MapKey = 0; // The map key it was last on (GetMapKey), 0 for none yet: a change on the same WoW map is RO's map change (UpdateMapKey)
    uint32 LoginDeathTimer = 0; // Logged in after logging out dead: dies again where it lies when this runs out (UpdateLoginDeath)

    // While in the form: the character's own attack times and stance, put back on leaving.  Its own level, experience, money, health, powers and
    // power type are the core's (MW-DEV stage 10 chunk 10.2: Player::BeginGameForm takes them, Player::GetGameFormOwnValues gives them back, and
    // the character's saves write them)
    bool IsInForm = false;
    bool IsIntravisionSet = false; // The stealth detection of bIntravision (Maya Purple) is on the player
    uint32 WoWAttackTimes[ROWOW_ATTACK_TYPE_COUNT] = { };
    uint32 WoWShapeshiftSpellID = 0; // The stance or form the character came in with (the arrival takes it off), 0 for none or not known
    std::vector<uint32> HiddenSpellIDs; // The character's spells the client was told to forget for the form
    std::vector<uint32> SuspendedPassiveSpellIDs; // The passive auras of those, taken off for the form and cast again on leaving it
    uint32 StowedPetNumber = 0; // The character's pet put away for the form (its temporarily unsummoned pet number, taken so nothing summons it in the form)

    // MW-DEV chunk 31-B23 (B23-PLAN Revision 1 section 2; core 31-B22 Player::IsClassLent): a Ragnarok Primary and a Ragnarok Secondary are one
    // Ragnarok character.  The identity in use (the Primary's link) is the body; the Secondary's link is loaded beside it as Lent, a narrow object
    // (LoadLentIdentity: job, base and job levels and exp, status and skill points, its skill rows and its tree's variables only) that lends its job
    // tree, its learned levels and its free skill points.  Only a member of the body: nothing generic finds it (CustomData holds the body), and it dies
    // with the body (SwapIdentityInUse and .ro identity reset erase the body after the save that writes it: AppendLentIdentityRows).  Its own flags:
    // IsLent on the lent object; IsLentJobChanged (job level, job exp, skill points) and IsLentBaseChanged (base level, base exp, status points) pick
    // its narrow UPDATEs, AreSkillsChanged its skill rows; IsLentDetached: the core said the class is no longer lent (OnClassLentChanged false), so it
    // lends nothing from now on and waits for the session update's drop (or the swap's).  LentSkillLevelsByID: on the body, the lent tree's usable
    // levels (RefreshLentSkills, derived, never saved), read by the merged PCCheckSkill only while Lent is attached
    bool IsLent = false;
    bool IsLentJobChanged = false;
    bool IsLentBaseChanged = false;
    bool IsLentDetached = false;
    std::unique_ptr<ROWOWIdentity> Lent;
    std::map<uint16, uint16> LentSkillLevelsByID;
};

// MW-DEV stage 10 chunk 10.3 (MWDevNotes research 15 section 3.2; ROWOW_ClassHandler.cpp): a WoW character's Ragnarok classes and the identity each one
// plays (mod_rowow_class_identity), kept on the player apart from ROWOWIdentity, which a swap of the identity in use or a reset makes again.  Loaded at
// the identity's first load (the login's arrival, the world thread) with a blocking read; then only the player's own thread reads and writes it (its map
// thread, or the world thread for a login or a command); GM .mwclass info reads it on the world thread while the maps are idle
#define ROWOW_CLASS_LINK_SOURCE_FILL        1   // The fill at a login: an identity whose job is on one class's line only
#define ROWOW_CLASS_LINK_SOURCE_NEW         2   // A class taken through the class system with no identity on its line: a new identity
#define ROWOW_CLASS_LINK_SOURCE_ADOPTED     3   // A class taken through the class system: an unaligned identity on its line adopted
#define ROWOW_CLASS_LINK_SOURCE_PLACEMENT   4   // MW-DEV chunk R1 (research 15e 4.2, D538): the placement at a login, or a GM's .ro placement link or swap

// MW-DEV chunk R1 (research 15e sections 3 and 4; ROWOW_ClassHandler.cpp RunIdentityPlacement): each Ragnarok identity of a character is placed on a
// class at login while the save slots still exist.  mod_rowow_identity_placement keeps one row per identity: the character it belongs to (the identity ->
// character index), the last outcome and why.  The outcome codes (the table's outcome column; E:\MW\SHARED.md section 11)
#define ROWOW_PLACEMENT_OUTCOME_PLACED          1   // Linked by the placement (source 4)
#define ROWOW_PLACEMENT_OUTCOME_LINKED_BEFORE   2   // Linked by something else (a class taken, the 10.3 fill, the login's repair): untouched
#define ROWOW_PLACEMENT_OUTCOME_NO_OPEN_LINE    3   // Waits: none of its lines is open to the roles and alignment
#define ROWOW_PLACEMENT_OUTCOME_NO_ATTRIBUTES   4   // Waits: on more than one line and no roles or alignment yet (D528)
#define ROWOW_PLACEMENT_OUTCOME_LINES_HELD      5   // Waits: every open line it has is held by another of the character's identities
#define ROWOW_PLACEMENT_OUTCOME_NO_LINE         6   // Waits: its job is on no class's line
#define ROWOW_PLACEMENT_OUTCOME_NOT_MADE        7   // A save slot picked whose identity was never made: nothing to place
#define ROWOW_PLACEMENT_OUTCOME_GM_LINKED       8   // A GM's .ro placement link or swap linked it (frozen while the link exists, as 1 and 2)
#define ROWOW_PLACEMENT_OUTCOME_GM_UNLINKED     9   // A GM's .ro placement unlink or swap took its link: waiting, placed again at a later login
// What placement knows of one identity (its row, or the identity in use's memory): the job, its levels and the Valkyrie's memo
struct ROWOWIdentityFacts
{
    bool IsMade = false; // Its mod_rowow_identity row exists (a save slot picked and never played is not made)
    uint16 JobID = 0; // ROWOW_JOB_NOVICE for one not made
    uint32 BaseLevel = 1;
    uint32 BaseExp = 0;
    uint32 JobLevel = 1;
    uint32 AdvJobID = 0; // The ADVJOB variable (the Valkyrie's memo of the transcendent second job), 0 for none
};
struct ROWOWClassLink
{
    ObjectGuid::LowType IdentityID = 0;
    uint32 LinkedAt = 0;
    uint8 Source = 0;
};
// MW-DEV chunk 31-B23-F (TODO T547; B23-PROOF F-6): a lent part's class facts as they stood when it stopped lending (ShedLentPart), for the session
// update to report to its class record (UpdateClassIdentity: ReportShedLentParts).  Memory only, never saved: a logout drops it, and that identity's
// next load corrects its record (the body's drift guard, or the lent load's check)
struct ROWOWLentReport
{
    ObjectGuid::LowType IdentityID = 0;
    uint32 BaseLevel = 1;
    uint32 BaseExp = 0;
    bool IsWaitLogged = false; // MW-DEV chunk R7a2 fix batch (R7a2-REVIEW N6): its WAITS_PRIMARY DEBUG line is written once, when the wait starts
    bool IsLevelDropAllowed = false; // MW-DEV4 F1 follow-up: a deferred report of this identity may lower its record (ReportClassFacts' opt-out, kept)
};
// MW-DEV chunk 31-B23-F fix batch (B23F-REVIEW MUST-1, S-1, N-2): what a report of an identity's class facts did (ReportClassFacts, ReportClassProgress)
enum ROWOWClassReportResult : uint8
{
    ROWOW_CLASS_REPORT_SKIPPED        = 0, // Nothing to report (the module off, no class, the class set not loaded, the identity not made or loaded)
    ROWOW_CLASS_REPORT_AGREES         = 1, // The record already holds it, or (MW-DEV4 F1) holds a higher level that this report may not lower
    ROWOW_CLASS_REPORT_SENT           = 2, // SetClassProgress was called
    ROWOW_CLASS_REPORT_DEFERRED       = 3, // A class switch is pending: IsReportPending is set (the pending block reports the body and the lent part)
    ROWOW_CLASS_REPORT_WAITS_PRIMARY  = 4, // Not the body in use, and its class is the seated Primary: not reported until it is the body
    ROWOW_CLASS_REPORT_UNLINKED       = 5, // Not the body in use, and its class no longer links to it: never reported (its facts are another identity's)
};
struct ROWOWClassLinks : public DataMap::Base
{
    bool IsLoaded = false;
    std::map<uint16, ROWOWClassLink> LinksByClassID;
    bool IsCheckPending = false; // A linked identity was loaded: its class record is compared with it by the session update (CheckClassProgressAtLoad)
    bool IsIdentitySelectPending = false; // A class switch ended: the identity in use follows the active Ragnarok class at the next update that may
    // MW-DEV chunk R3 (R3-PLAN C5 b; R3-DESIGN-CHECK S5): EnterROForm was refused on a Ragnarok map because the Primary's identity is not the one in use
    // yet (the core's arrival repair, a swap the arrival could not do): the session update swaps it in there (UpdateClassIdentity, the Midgard entry) and
    // enters the form.  Here, not on ROWOWIdentity, which the swap makes again.  Set with IsIdentitySelectPending; cleared when the form is entered, at
    // an arrival off the Ragnarok maps (CompleteROFormChange) and at logout, one log line when set and one when cleared (ClearFormEntryPending).  MW-DEV
    // chunk R3's fix batch (R3-REVIEW S4): the session update looks at it on its own too (UpdateClassIdentity's early return), so an entry the core
    // refused after the swap (BeginGameForm: the set does not fit the place yet, a hold) is tried again, every ROWOW_FORM_ENTRY_RETRY_TIME_IN_MS and
    // never while a spell is being cast (EnterROForm interrupts the casts).  FormEntryRetryTick: the last try (GetTick)
    bool IsFormEntryPending = false;
    uint64 FormEntryRetryTick = 0;
    bool IsReportPending = false; // A report the core refused for now (a class switch pending): sent again at the next update
    // MW-DEV4 F1 follow-up: the identities whose deferred report may lower the record (isLevelDropAllowed, ORed over the reports that merged into the
    // one pending flag); taken by the pending block, or by the shed of a lent part into its kept entry (ROWOWLentReport::IsLevelDropAllowed)
    std::set<ObjectGuid::LowType> ReportLevelDropIdentityIDs;
    // MW-DEV stage 10 chunk 10.5: the classes a change of roles or alignment closed (OnClassClosed), whose identity's worn set (W3b) the session
    // update mails (MailClosedClassIdentity) once the player is settled; and the saves asked for while the identity had something unsaved.  Memory
    // only: a logout drops them, and the next login (IsClosedCheckPending) or change of roles or alignment offers such a class again
    std::set<uint16> ClosedClassIDsToMail;
    uint8 ClosedMailSaveRequests = 0;
    bool IsClosedCheckPending = false; // The links were read (a login): the session update marks every linked class closed and in no slot again
    // MW-DEV chunk W3b phase B (research 19 3.4 step 2, D588; PHASEB-PLAN sections 5 and 6; ROWOW_ClassHandler.cpp RunAdoptionPass): the adoption of a
    // linked identity's pending set into its class's inventory, and the refill of empty bag places.  Memory only, per session: the triggers (the login,
    // a link committed, a class switch's end, an identity made) only set these; the session update (the world thread, the maps idle) does the work, at
    // most one adoption attempt per world tick for the whole server (ROWOWMod::AdoptionTick)
    std::set<uint16> AdoptionClassIDs; // Classes to look at
    std::map<uint16, uint32> AdoptionRetryAtMS; // A class waiting (WAIT, a failed commit): not before this getMSTime()
    std::map<uint16, uint32> AdoptionBackOffMS; // ... and its back-off now (5 s, doubling to 60 s)
    std::set<uint16> AdoptionStoppedClassIDs; // An ERROR this session (LOG_ERROR once): tried again at the next login
    std::set<uint16> AdoptedClassIDs; // Classes whose identity's marker reads adopted_at != 0 (the refill's and the start store's gate)
    bool IsRefillPending = false; // The empty bag places of the adopted classes' loaded inventories get Adventurer's Bags (a login, a switch's end, an adoption)
    bool IsStartStorePending = false; // The identity in use has a start store waiting (ROWOWIdentity::IsStartStorePending's mirror, for the early return)
    // MW-DEV chunk 31-B23 (B23-PLAN 2.1, 5.3): the lent part is to be looked at again (the core's OnClassLentChanged, a body reset, a load or drop the
    // session update deferred while casting or teleporting).  Here, not on ROWOWIdentity, which a swap makes again.  The session update does it once the
    // body is the wanted one (UpdateLentIdentity); a deferral retries every ROWOW_FORM_ENTRY_RETRY_TIME_IN_MS from LentRetryTick (GetTick, 0 at once).
    // Cleared when a load or drop finishes, or when nothing is wanted and nothing is loaded
    bool IsLentSelectPending = false;
    uint64 LentRetryTick = 0;
    // MW-DEV4 round 32 (SECMAKE): the Secondary identities MakeSecondaryLinkedIdentity has made (or tried to) this session: once each, so a failed async
    // commit is not retried every update (the class taken again or the next login tries again).  The map thread (a class taken) or the world thread
    // (the lent load, the maps idle): never at once
    std::set<ObjectGuid::LowType> LinkMadeIdentityIDs;
    // MW-DEV chunk 31-B23-F (TODO T547): IsLentCheckPending, a made lent part was loaded (LoadLentIdentity): its class record is compared with it by the
    // session update (CheckLentClassProgressAtLoad), as IsCheckPending does for the body.  LentReportsByClassID, by class ID: a made part that stopped
    // lending (ShedLentPart, both drops), whose record the session update brings to its facts (ReportShedLentParts).  Memory only; the world thread
    bool IsLentCheckPending = false;
    std::map<uint16, ROWOWLentReport> LentReportsByClassID;
    // MW-DEV4 chunk R8b-5 (D763; R8b-5-PLAN section 3, design check S1): the worn-gear migration (RunWornMigrationPass) is to look at this character's
    // linked identities' old world-1 sets.  Set at the login, after a link, after a class switch (fix 1: the pass waits while no Ragnarok class is
    // seated), after a legacy move into a set and by .ro wornmigrate; cleared when nothing is
    // left, or after one pass of this session that left items waiting (full bags) or LEFT (a fault): the next login tries again.  A wait that costs
    // nothing (busy, a save asked for) keeps it.  WornMigrationSaveRequests: the saves asked for (at most two); IsWornMigrationBagLineSent: the
    // "make room" line was sent this session (once per login, Q1)
    bool IsWornMigrationPending = false;
    uint8 WornMigrationSaveRequests = 0;
    bool IsWornMigrationBagLineSent = false;
    // A trigger: the class is looked at again at once (its back-off cleared)
    void RequestAdoption(uint16 classID)
    {
        AdoptionClassIDs.insert(classID);
        AdoptionRetryAtMS.erase(classID);
        AdoptionBackOffMS.erase(classID);
    }
};
// MW-DEV4 chunk R8b-5 (D763; ROWOW_WornMigration.cpp): an old world-1 worn item's way into the class equipment.  The values are the audit table's
// outcome (mod_rowow_identity_worn_migration); WAIT is written only for an item whose take-off to the bags found no room (Q1, O-312 (a))
enum ROWOWWornMigrationOutcome : uint8
{
    ROWOW_WORN_MIGRATION_INBOX  = 1, // Into the core's inbox, pair (1, class_id, 255, 0): the core places it (stock, container or kind 1 row)
    ROWOW_WORN_MIGRATION_BAGS   = 2, // Taken off to the bags (costume, collision, covered, place taken, the class may not wear it)
    ROWOW_WORN_MIGRATION_MAILED = 3, // A closed class's: the worn half of MailClosedClassIdentity (D4)
    ROWOW_WORN_MIGRATION_LEFT   = 4, // A fault (not converted, no group, not one of its positions, two places, an orphan set): its row stays, an ERROR
    ROWOW_WORN_MIGRATION_WAIT   = 5, // Nothing now (unlinked, bags full, an inbox row in its place): tried again at the next login
};
struct ROWOWWornMigrationItem
{
    uint8 Slot = 0;
    ObjectGuid::LowType ItemGUID = 0;
    uint32 Entry = 0;
    uint32 Locations = 0;   // The RO item's positions (0: not an RO item)
    uint32 Position = 0;    // GetWornEquipPosition(Slot)
    uint8 Group = 0xFF;
    uint32 ItemLevel = 0;
    ROWOWWornMigrationOutcome Outcome = ROWOW_WORN_MIGRATION_LEFT;
    bool IsStockTarget = false; // INBOX into a stock slot of a seated, chosen class (design check S3)
    bool IsElsewhere = false;   // Another row holds the item (read before the plan, review NIT): LEFT
    std::string Reason;
    Item* ItemObject = nullptr; // Online: the item in its world-1 set; null for a dry run read from the database
};
struct ROWOWWornMigrationSet
{
    ObjectGuid::LowType IdentityID = 0;
    uint16 ClassID = 0;                 // 0: the identity is not linked (it waits for its link, Q31)
    uint8 ClassSlot = 3;                // The seat of ClassID (MW_CLASS_SLOT_*), 3 (MAX_MW_CLASS_SLOTS) for none
    bool IsClosed = false;              // Linked, closed by the roles or the alignment, not seated: mailed (D4)
    bool IsOrphan = false;              // The set_key is no identity of the character (S7)
    std::vector<ROWOWWornMigrationItem> Items;
};
// MW-DEV chunk W3b phase B (PHASEB-PLAN 5.3 step 2; ROWOW_CarriedSetCut.cpp ReadAdoptableSet): an identity's marker and its pending rows, each with why
// it cannot be adopted (empty: valid)
struct ROWOWAdoptableRow
{
    uint32 Item = 0;
    uint8 Bag = 0; // 255: the backpack and the bag places (Slot 19-22 a bag place, 23-38 the backpack); 19-22: inside the bag at that place
    uint8 Slot = 0;
    uint32 Entry = 0;
    std::string Problem; // No item_instance row, another owner, in another place, no item template: left out (stays in the pending table)
    bool IsInEverQuestProfile = false; // Also named by a pre-rewrite EverQuest profile row (not a place: adopted all the same, logged)
};
struct ROWOWAdoptableSet
{
    bool HasMarker = false;
    uint32 MarkerGUID = 0;
    uint16 ClassID = 0;
    uint32 AdoptedAt = 0;
    std::vector<ROWOWAdoptableRow> Rows; // Read only when the marker is not adopted yet
};
// MW-DEV chunk W3b phase B (PHASEB-PLAN 5.2, Lane Core C-2): the module's own CharacterDatabase.QueueSize() limit for an adoption attempt, the core's
// W2b MW_CARRIED_ADOPT_QUEUE_LIMIT (PlayerCarriedAdopt.cpp, 200): asked before our own flush, so the flush never defeats the core's guard
#define ROWOW_ADOPT_QUEUE_LIMIT                     200
#define ROWOW_ADOPT_BACK_OFF_FIRST_MS               5000
#define ROWOW_ADOPT_BACK_OFF_MAX_MS                 60000
// MW-DEV chunk W3b (plan 5.3, review S4; fix batch S0): the login refusal of a character whose identity the carried-set cut could not mark in state 2,
// or with an unknown state.  Decided once per Player object, at the first identity load (GetIdentity: before anything of the module runs for it), from
// the database (ROWOWMod::IsLoginRefused).  A refused character is kicked at its arrival (KickRefusedLogin) and nothing of the module runs for it:
// no form, identity save, start item, placement, link, adoption or login event
struct ROWOWLoginRefusal : public DataMap::Base
{
    bool IsChecked = false;
    bool IsRefused = false;
    bool IsKicked = false;
    ObjectGuid::LowType IdentityID = 0; // The identity that refuses it, and its carried_set
    uint8 CarriedSet = 0;
};
// MW-DEV chunk W3b (fix batch N2): the D586 refusal's notification, sent once a second at most (the core asks a bank or an equip test more than once
// per move)
// MW-DEV4 (T831): GM .ro form off's test hold.  The core's game-form layer puts the form back on a Ragnarok map (WantsGameForm), so the hold keeps it off
// on the map it was set on, until .ro form on, another map or a logout (the player's CustomData goes with the session)
struct ROWOWGMFormOffHold : public DataMap::Base
{
    uint32 MapID = 0;
    bool IsSet = false;
};

struct ROWOWBagRefusalNotice : public DataMap::Base
{
    uint32 SentAtMS = 0;
    bool IsSent = false;
};
// MW-DEV chunk W4 (T253): the Ragnarok tab's "This item cannot be stored.", once a second at most, as ROWOWBagRefusalNotice (its own key)
struct ROWOWStorageRefusalNotice : public DataMap::Base
{
    uint32 SentAtMS = 0;
    bool IsSent = false;
};

// MW-DEV chunk R2 (research 15e 5.1, 6.1; R2-PLAN C2): what each made identity of the character is, for the readers that used the save slots' lines (the
// Midgard achievements, Riding, the look's job history and fallback, the shared hair, the options and the lock letter, the page's slot list, and
// PickAdoptedClassIdentity on the map thread).  Kept on the player apart from ROWOWIdentity (which a class's identity coming into use, the empty
// identity's too since R3, and an identity reset make again), as ROWOWClassLinks is.  Shape (R2-DESIGN-CHECK S6; 15e 5.1 had a class id, an outcome and unmade entries):
//   - made identities only: an entry exists iff the identity's mod_rowow_identity row exists, so the summaries are NOT an id set (an identity a GM
//     unlinked that was never made has none: its placement row names it; GetCharacterIdentityIDs is the set);
//   - no class id and no outcome: the links (ROWOWClassLinks) and the placement rows answer those, so a link, an unlink, a GM swap or an adoption never
//     makes a summary stale;
//   - the base exp and the Valkyrie's memo (ADVJOB) are in it, for PickAdoptedClassIdentity (R1's fix batch).
// Loaded with the identity (GetIdentity: LoadIdentitySummaries, every identity of GetCharacterIdentityIDs, no cut markers); kept at each put away
// (SwapIdentityInUse: UpdateIdentitySummary, upserted or erased by ID) and at an identity reset (erased).  The identity in use is never read from
// its summary (a load-time copy): every reader skips identity->IdentityID and reads the identity itself.  Nothing at a link (a new ID is not made)
// and nothing at the profile-swap reload (Player::ReloadProfileFromDB keeps the Player and its CustomData; the identity does not reload).
// Threads: written on the player's own thread only (the load, the put away and the reset: the world thread with the maps idle); read by the player's
// map thread and by world-thread commands, the same threads as the save slots' lines before it.  Read it through GetIdentitySummaries (which loads
// the identity first); consumers to come (freeze row 68b, 18.24a) read these in-memory summaries only
struct ROWOWIdentitySummary
{
    ObjectGuid::LowType IdentityID = 0;
    ROWOWIdentityFacts Facts; // IsMade is always true: job, base level, base exp, job level, the memo (ADVJOB)
    bool HasRiding = false; // It has learned Riding (KN_RIDING, a job with Riding on its tree), as of its row (its last save)
    // MW-DEV chunk R3 (R3-PLAN C6, R3-DESIGN-CHECK S10): its positions, as of its row (loaded with the summaries) or its put away (UpdateIdentitySummary),
    // so the world travel spell's destination (the map thread's CheckCast) and the empty identity's way out (GetContentWayOut, the map thread) read no row
    ROWOWPosition SavePoint;
    ROWOWPosition LastPosition;
    ROWOWPosition ReturnPosition;
    // MW-DEV chunk 35-R1b (35R1b-PLAN 2.1): its skill points and job exp, as of its row or its put away, for the Progression summary's kind 5 of a row
    // whose identity is not in use (FillROProgressionSummary, the map thread: memory only).  Not in Facts, which other readers reset and compare
    uint32 SkillPoints = 0;
    uint32 JobExp = 0;
};
struct ROWOWIdentitySummaries : public DataMap::Base
{
    bool IsLoaded = false; // Set only by the load (LoadIdentitySummaries, inside GetIdentity)
    std::map<ObjectGuid::LowType, ROWOWIdentitySummary> ByID;
    // MW-DEV chunk R3 (R3-PLAN C1): the old save-slot picker, frozen.  Read once at the identity's load (GetIdentity: LoadIdentityCharacter's slot column
    // and LoadIdentitySlotRecord's slot rows), into this object, which survives SwapIdentityInUse and .ro identity reset; LoadIdentitySummaries clears
    // only ByID, and nothing writes these after the load (no writer exists, and none may be added: the slot tables are a read-only record).  Slot 1's
    // identity is the character's GUID; 0 for a slot never picked.  RecordedPick is normalised as the old picker did (R3-DESIGN-CHECK S7: a pick whose
    // slot row is missing is slot 1): GetRecordedPickIdentityID is the identity the old rule had in use with no Ragnarok class active.  Readers: the
    // placement's member set and stored reasons (byte-equal, R3-PLAN C2), GetFirstClassFor's step (1) (D533), the shared zeny and head of a character
    // with no character row (R3-PLAN N12), the empty identity's way out (GetContentWayOut, S10), and the GM texts
    std::array<ObjectGuid::LowType, ROWOW_IDENTITY_SLOT_COUNT> RecordedSlotIdentityIDs = { };
    uint8 RecordedPick = 1;
    ObjectGuid::LowType GetRecordedPickIdentityID() const { return RecordedSlotIdentityIDs[std::clamp<uint32>(RecordedPick, 1, ROWOW_IDENTITY_SLOT_COUNT) - 1]; }
};

// MW-DEV chunk 35-R1b (ROWOW_Progression.cpp; 35R1b-PLAN 2.3, 35R1b-DESIGN-CHECK MUST-1, S-6): the read-only tree of a class whose identity is not in
// use (.ro skills <classKey>, ROWOWSKILLVIEW).  ROWOWSkillViewShared lives as long as any callback holding it: the put away's commit
// (SwapIdentityInUse's AfterComplete) and the view's three reads capture it, never the Player or an identity, so a callback that outlives the player
// (a logout, a relog of the same character on the same session: a new Player, a new ROWOWSkillViewState, a new Shared) only changes this object and
// sends nothing.  Written on the world thread (the command, the swap) and by the session's own callbacks (WorldSession::ProcessQueryCallbacks: the
// world thread, or the player's map thread while it is in the world), never at the same time.  The state object is made (GetDefault) on the world
// thread only (the command, the swap: design check N4); the callbacks only Get it
struct ROWOWSkillViewShared
{
    // The put away commits still queued, by the identity put away (SwapIdentityInUse: identity->IdentityID before the swap, never the identity coming
    // into use).  A view read of such an identity waits for its commit's AfterComplete (Lane Core Q4 b: never rely on the queue's order)
    std::map<ObjectGuid::LowType, uint32> PendingPutAwayCommits;
    bool IsReading = false; // One request in flight per player: waiting for a commit, or its three reads
    uint32 ReadSeq = 0; // The request in flight's number: a callback of another one does nothing
    uint32 ReadStartMS = 0; // getMSTime() of its start: one older than ROWOW_SKILL_VIEW_READ_STALE_MS no longer holds a new request back
    uint32 QueuedKey = 0; // A request that came during it (the last one wins), answered after it; 0 none (0 is never a class key: H 3)
    // The request waiting for a put away's commit
    uint32 WaitingKey = 0;
    uint16 WaitingClassID = 0;
    ObjectGuid::LowType WaitingID = 0;
};
struct ROWOWSkillViewState : public DataMap::Base
{
    std::shared_ptr<ROWOWSkillViewShared> Shared = std::make_shared<ROWOWSkillViewShared>();
};
#define ROWOW_SKILL_VIEW_PREFIX                     "ROWOWSKILLVIEW"
#define ROWOW_SKILL_VIEW_READ_STALE_MS              10000   // A request in flight this long (a callback lost) no longer blocks the next
// The H line's states (ROWOWSKILLVIEW<tab>H<tab><classKey><tab><state>)
#define ROWOW_SKILL_VIEW_TREE                       1       // The tree follows (B, S..., E)
#define ROWOW_SKILL_VIEW_NOT_MADE                   2       // The class's identity is not made yet
#define ROWOW_SKILL_VIEW_NOT_SEATED                 3       // Not a seated Ragnarok class, or it has no link
#define ROWOW_SKILL_VIEW_BUSY                       4       // Not now (loading, a swap, a read in doubt): ask again later
#define ROWOW_SKILL_VIEW_OFF                        5       // The module is off, or the login is refused

// Marriage and adoption (ROWOW_Family.cpp, Nathan 2026-11-11): an RO identity's family, by the other identities' IDs (0 for none)
struct ROWOWFamily
{
    ObjectGuid::LowType PartnerID = 0; // status.partner_id
    ObjectGuid::LowType FatherID = 0; // status.father
    ObjectGuid::LowType MotherID = 0; // status.mother
    ObjectGuid::LowType ChildID = 0; // status.child
    bool IsRingRemovalPending = false; // Divorced while away: its wedding ring goes when it's next in the form (rAthena's char server deletes it at once)
    bool IsEmpty() const { return PartnerID == 0 && FatherID == 0 && MotherID == 0 && ChildID == 0 && IsRingRemovalPending == false; }
};
struct ROWOWFamilyCall
{
    ObjectGuid::LowType IdentityID = 0; // The save slot called: nothing happens if another is in use by then
    ROWOWPosition Destination; // The caster's spot when it called
    uint64 RequestTime = 0; // GameTime ms; a call not answered in a few seconds is dropped
};
struct ROWOWAdoptInvite
{
    ObjectGuid::LowType ParentGUID = 0; // The parent who asked (its character), and its partner
    ObjectGuid::LowType PartnerGUID = 0;
    uint64 ExpireTime = 0; // GameTime ms
};
#define ROWOW_ADOPT_ALLOWED                         0
#define ROWOW_ADOPT_ALREADY_ADOPTED                 1
#define ROWOW_ADOPT_MARRIED_AND_PARTY               2
#define ROWOW_ADOPT_EQUIP_RINGS                     3
#define ROWOW_ADOPT_NOT_NOVICE                      4
#define ROWOW_ADOPT_CHARACTER_NOT_FOUND             5
#define ROWOW_ADOPT_MORE_CHILDREN                   6
#define ROWOW_ADOPT_LEVEL_70                        7
#define ROWOW_ADOPT_MARRIED                         8
// 9 was ROWOW_ADOPT_BABY_JOBS_DISABLED (ROWOW.BabyJobs off), retired with the key (O-039, 2026-12-08); not reused
#define ROWOW_ADOPT_NO_BABY_LINE                    10      // MergedWorlds (MW-DEV R1, research 32 D1504): the child's class line has a next step with no Baby job
#define ROWOW_ITEM_WEDDING_RING_M                   2634 // Bridegroom_Ring
#define ROWOW_ITEM_WEDDING_RING_F                   2635 // Bride_Ring

#define ROWOW_ARRIVAL_FLOOR_TOLERANCE               3.0f    // Yards above the floor an arrival may be before it's put down on it
#define ROWOW_MOVE_LINE_OF_SIGHT_HEIGHT             1.0f    // Height above the ground that a cell of no GAT checks for a wall at

class ROWOWMod
{
private:
    ROWOWMod() {}

public:
    static ROWOWMod* instance()
    {
        static ROWOWMod instance;
        return &instance;
    }

    // Config
    bool IsEnabled = true;
    float ConfigMoveMaxRisePerStep = 1.2f;
    float ConfigMoveFloorSearchHeight = 3.0f;
    float ConfigMoveFloorSearchDistance = 30.0f;
    uint32 ConfigGroundSnapCheckIntervalInMS = 1000;
    float ConfigGroundSnapTolerance = 0.15f;
    uint32 ConfigCorpseTimeInMS = 3000; // How long a monster's body stays, as RO's fades
    // MW-DEV chunk R7a2 (O-281, default per O-091/O-140; T575): ROWOW.StatusPointsAnywhere, read at the config load.  1 (default): status points are spent
    // out of the form too (.ro statup, CanRaiseROStatusNow; ROWOWSTATUS field 12 says 1).  0: read-only out of the form, as R7a built it
    bool ConfigIsStatusPointsAnywhere = true;
    bool ConfigIsWeightLimited = false; // ROWOW.WeightLimit: RO's weight limit (Nathan 2026-11-10: none).  A character has none in any case (nothing
                                        // weighs anything: scripts' Weight is 0, checkweight passes, no overweight status); this is the cart's
    float CellSize = 1.05f; // Yards in an RO cell (from the map grids), for placing skill cells off the RO maps

    // Loaded once at startup, and only read after that (so the map threads can read it without a lock)
    std::unordered_map<uint32, ROWOWCreatureTemplate> CreatureTemplatesByEntry;
    std::unordered_map<uint32, ROWOWIllusion> IllusionsBySpellID;
    std::unordered_map<uint32, ROWOWItemVisual> ItemVisualsByItemID;
    std::unordered_map<uint64, uint32> HeadgearSpellIDsByKey; // See GetHeadgearKey
    std::unordered_set<uint32> HeadgearSpellIDs;
    std::unordered_map<uint32, uint32> HeadSpellIDsByKey; // See GetHeadKey
    std::unordered_set<uint32> HeadSpellIDs;
    std::unordered_map<uint32, uint32> OptionLookSpellIDsByKey; // See GetOptionLookKey
    std::unordered_set<uint32> OptionLookSpellIDs;
    std::unordered_map<uint32, uint32> OptionIconSpellIDsByOption; // The marker aura of an option RO shows an icon for (ROWOW_OPTION_RIDING, _FALCON)
    std::unordered_map<std::string, uint32> ScriptLookSpellIDsByKey; // See GetScriptLookKey
    std::unordered_map<std::string, uint32> ScriptLookSoundIDsByName; // The SoundEntries ID of each sound look (by its file name)
    std::unordered_map<uint32, uint32> GarmentSpellIDsByKey; // See GetGarmentKey
    std::unordered_set<uint32> GarmentSpellIDs;
    std::unordered_map<std::string, uint32> HatEffectSpellIDsByName; // By the HAT_EF_ name, in upper case
    std::unordered_set<uint32> HatEffectSpellIDs;
    std::unordered_map<uint32, ROWOWMapGrid> MapGridsByMapID;
    std::unordered_map<std::string, ROWOWDataTable> DataTablesByName; // The rAthena data, by table name (ROWOW_DATA_TABLE_*)
    std::unordered_map<uint32, uint32> MobIDsByCreatureEntry; // The RO monster (mob_db Id) behind each RO creature template
    std::unordered_map<uint32, size_t> MobRowIndexesByMobID; // Rows of the mob table
    std::unordered_map<uint16, ROWOWJob> JobsByID;
    std::unordered_map<uint32, uint32> StatusPointsByBaseLevel; // Total status points at each base level (rAthena's statpoint.yml)
    std::unordered_map<std::string, uint32> MapIDsByMapName; // RO map names (rAthena's, including its aliases), lowercase
    std::unordered_map<uint32, std::string> MapNamesByMapID; // Each RO map's own name (not an alias), lowercase
    std::unordered_set<std::string> MapAliasNames; // The names that are rAthena's aliases of another map (pvp_y_1-1 of prontera), lowercase
    std::unordered_map<std::string, ROWOWMapPart> MapPartsByMapName; // The names of maps stitched into a bigger one, lowercase (loaded at startup only)
    std::unordered_map<uint32, std::vector<ROWOWMapPart>> MapPartsByMapID; // Each stitched map's parts, one per part (startup only, then read-only)
    std::unordered_map<uint32, ROWOWMapPart const*> MapPartsByMapKey; // Into MapPartsByMapID
    std::unordered_map<uint32, ROWOWCellRectIndex> MapPartIndexesByMapID; // Each stitched map's parts by block (GetMapPartAt), grown a cell for the gaps
    std::unordered_map<uint32, uint32> ItemTemplateIDsByItemID; // The item template of each converted RO item (item_db Id)
    std::unordered_set<uint32> ItemTemplateIDs; // Every RO item template
    std::unordered_map<uint64, uint32> IllusionSpellIDsByJobKey; // See GetIllusionJobKey
    uint32 StartMapID = 0; // Where a new RO identity starts (rAthena's start_point_pre), 0 when unknown
    int32 StartCellX = 0;
    int32 StartCellY = 0;
    std::vector<ROWOWStartItem> StartItems;
    uint32 StartZeny = 0;
    uint32 StartBagItemTemplateID = 0; // The general bag a new identity is given ROWOW_START_BAG_COUNT of, 0 when the converter made none
    std::unordered_map<uint32, ROWOWItem> ItemsByItemTemplateID;
    ROWOWBattleConfig BattleConfig;
    std::unordered_set<uint32> NoPenaltyMapIDs; // RO maps with rAthena's nopenalty map flag (no exp lost on death), by map key (GetMapKey)
    int32 SizeFixByWeaponType[ROWOW_WEAPON_TYPE_MAX][ROWOW_SIZE_COUNT] = { }; // size_fix.yml: each weapon type's damage against each size, in percent
    int32 AttrFix[ROWOW_ELEMENT_LEVEL_MAX][ROWOW_ELEMENT_COUNT][ROWOW_ELEMENT_COUNT] = { }; // attr_fix.yml: by defense element level, attack element and defense element
    std::unordered_map<uint32, ROWOWStatus> MobStatusesByMobID; // Each RO monster's status, as rAthena's mob_db loading leaves it
    std::vector<ROWOWMobSpawnLine> MobSpawnLines; // The monster spawn lines (their rows in mod_rowow_db_mob_spawn)
    std::unordered_map<uint32, ROWOWCreatureSpawn> CreatureSpawnsBySpawnID; // Each spawned monster's line and center
    std::unordered_map<std::string, uint32> ItemIDsByAegisName; // Every converted RO item, by its lowercase AegisName
    std::unordered_map<std::string, ROWOWItemGroup> ItemGroupsByName; // By the uppercase group name (IG_ without the prefix)
    std::mutex ItemGroupSharedPoolMutex; // The shared pools' given counts are shared by every map thread
    std::unordered_map<std::string, std::unordered_set<uint32>> MapIDsByMapFlag; // The RO maps with each map flag, by map key (GetMapKey)
    bool HasMapFlag(uint32 mapKey, std::string const& mapFlag) const // map_getmapflag
    {
        auto mapIDsIter = MapIDsByMapFlag.find(mapFlag);
        return mapIDsIter != MapIDsByMapFlag.end() && mapIDsIter->second.find(mapKey) != mapIDsIter->second.end();
    }
    bool HasMapFlag(Unit const* unit, std::string const& mapFlag) const { return HasMapFlag(GetUnitMapKey(unit), mapFlag); } // Where the unit stands
    std::unordered_map<uint32, uint32> CardItemIDsByEnchantmentID;
    std::vector<ROWOWItemCombo> ItemCombos;
    std::unordered_map<uint32, std::vector<size_t>> ItemComboIndexesByItemID;
    ROWOWRefineBonus RefineBonuses[ROWOW_REFINE_TYPE_COUNT][ROWOW_MAX_REFINE + 1];
    std::map<std::string, std::set<uint32>> UnknownBonusItemIDs; // Bonus types no rule takes yet, and the items that have them (startup)
    uint32 CompilingItemID = 0; // The item whose script is being compiled (startup)
    std::unordered_map<uint16, ROWOWSkill> SkillsByID;
    std::unordered_map<std::string, uint16> SkillIDsByName; // By the skill_db Name in uppercase
    std::unordered_map<uint32, uint16> SkillIDsBySpellID; // The skill each RO skill spell is a level of
    std::unordered_map<uint32, uint16> SkillLevelsBySpellID; // ... and which level
    std::unordered_map<uint16, ROWOWSkillTree> SkillTreesByJobID;
    std::unordered_map<uint16, std::unique_ptr<ROWOWSkillImpl>> SkillImplsBySkillID; // Each skill's own rules (rAthena's skill_db impl)
    std::unordered_map<int32, ROWOWStatusChangeDB> StatusChangeDBsByType; // status.yml (status_db), by ROWOW_SC_*

    void LoadConfigurationFile();
    void LoadDataTables();
    void LoadCreatureMobData();
    void LoadIdentityData();
    void LoadStatusData();
    void LoadBattleData();
    void LoadCreatureTemplateData();
    void LoadIllusionData();
    void LoadMapGridData();
    void RegisterMapWorlds(); // MW-DEV4 ROWOW (b), FARM-LIST 14, PLAN-ROWOW-TAKEOVER Rev 1: LoadMapGridData's MapWorlds half, in OnStartup

    // The RO cell grid of a map, or null when it isn't an RO map
    ROWOWMapGrid const* GetMapGrid(uint32 mapID) const;

    // RO's direction from one cell to another (rAthena's map_calc_dir_xy), east when they're the same cell
    static uint8 GetRODirection(float deltaX, float deltaY);
    static int32 MapCheckDir(int32 sDir, int32 tDir); // map_check_dir: 0 when tDir is sDir or one of its two neighbours, 1 otherwise

    // RO illusions: while one is the player's transform, the player shows its display for the weapon and shield held
    ROWOWIllusion const* GetActiveIllusion(Player* player) const;
    uint32 GetIllusionDisplayIDForPlayer(Player* player, ROWOWIllusion const& illusion) const;
    // MW-DEV4 66g-2 (66g2-PLAN 2.3): the first sprite type of an RO weapon type's list the illusion has a display for (holding no shield), 0 for none
    static uint32 GetIllusionWeaponSpriteTypeID(ROWOWIllusion const& illusion, uint8 weaponType);
    // MW-DEV4 66g-2 (66g2-PLAN 1; D807, Q21, Q6): world 1's IsLookOfferedTo.  A weapon look only where the Midgard job sprite has a display for its type, a
    // shield look only for a job that holds shields, every other slot always; with no RO job yet, yes.  Memory only (the identity as loaded, never
    // GetIdentity): the player's own thread
    bool IsMidgardLookOfferedTo(Player const* player, ItemTemplate const* proto, uint8 slot) const;
    // MW-DEV4 chunk 66g-1 (66e design E4, D807): a weapon type's look key, its sprite list (the choices GetIllusionDisplayIDForPlayer tries, in order),
    // so types drawn alike share it; 0 for a type no job has a sprite for (fist, instrument, whip, book) or none.  A constant table: any thread
    static uint32 GetWeaponSpriteLookKey(uint8 weaponType);
    void RefreshIllusionDisplay(Player* player);

    // RO illusions show the headgear worn in the head, neck and shoulder slots through hidden auras that attach the headgear models
    static uint64 GetHeadgearKey(uint32 viewID, uint8 visualType, bool isMale) { return (uint64(viewID) << 16) | (uint64(visualType) << 1) | (isMale == true ? 1 : 0); }
    void RefreshIllusionHeadgear(Player* player, ROWOWIllusion const* illusion);

    // RO illusions show the head (the identity's hair style and color, RO's own head outside one) through a hidden aura that attaches
    // the head model, like headgear (R9.1).  Hair is the identity's: the stylists' setlook and the Options > Video > Ragnarok choice
    // (.ro hair) set it, and the RO_Identity addon hears it under the ROWOWHAIR prefix
    static uint32 GetHeadKey(uint32 style, uint32 color, bool isMale) { return (style << 16) | (color << 1) | (isMale == true ? 1 : 0); }
    uint32 GetHeadSpellID(uint32 style, uint32 color, bool isMale) const;
    void RefreshIllusionHead(Player* player, ROWOWIllusion const* illusion);
    bool SetIdentityHair(Player* player, uint32 style, uint32 color); // False if there's no head for it
    void SendHairToClient(Player* player);
    void SaveSharedHair(Player* player); // The head changed: its character's row now, and every made identity's copy (MW-DEV R2), when it has one

    // The RO look of a player (Nathan 2026-11-09), for whatever shows its Ragnarok identity, in the RO form or out of it: the job whose sprite is shown
    // (the one picked in Options > Interface > Ragnarok when the character may show it, else the job of the save slot in use; nullptr with no identity
    // in the slot in use and none picked), that job's illusion (mod_rowow_illusion's JobKey and its spell, in the character's gender; the Peco's
    // "_riding" one only when the job shown has one), and the head every slot shares (GetIdentityLookHeadSpellID, a hidden aura RefreshIllusionHead keeps)
    ROWOWJob const* GetIdentityLookJob(Player* player);
    // MW-DEV4 66g-2 (66g2-PLAN 1, build notes): the same choice on an identity already loaded, for a reader that may not create or load it (const)
    ROWOWJob const* GetIdentityLookJob(Player const* player, ROWOWIdentity const& identity) const;
    std::string GetIdentityLookJobKey(Player* player); // "" with none
    uint32 GetIdentityLookIllusionSpellID(Player* player, bool isRiding); // 0 with none
    uint32 GetIdentityLookIllusionSpellID(Player const* player, ROWOWJob const* job, bool isRiding) const; // MW-DEV4 66g-2: ... of a job already chosen (const)
    uint32 GetIdentityLookHeadSpellID(Player* player); // 0 with none
    bool HasJobIllusion(ROWOWJob const* job, bool isMale) const; // The job has a sprite in the gender (a Bard's has no female one)
    // MW-DEV4 chunk 18.16 (ROWOW_LookSnapshot.cpp; Integrator ruling 2026-12-15, Lane Two's SCOPE-D4 v1): the Midgard look snapshot for character
    // select, 62 bytes, written from a Midgard session only (the form on, on an RO map) and sent as the framed list's world 1 look
    uint32 GetMidgardLookKey(ItemTemplate const* proto, uint8 slot) const; // 66g-1's look key (E4), one rule for the handler and the snapshot; 0 for none
    static uint16 GetMidgardLookViewKey(uint32 lookKey, uint8 slot); // The snapshot's u16 view of a look key
    bool BuildLookSnapshot(Player* player, std::vector<uint8>& bytes, std::string& reason); // False (with the reason) when there is no body to draw
    // MW-DEV4 T1316 B2: the v1 bytes of a character that is not in the world: a job's body with this head, and the start weapon when its identity is
    // still to be made (isNew).  AppendOfflineLookSnapshot writes them in the creation's or the character service's transaction
    bool BuildOfflineLookSnapshot(uint16 jobID, bool isNew, uint8 sex, uint8 hairStyle, uint8 hairColor, std::vector<uint8>& bytes, std::string& reason) const;
    void AppendOfflineLookSnapshot(ObjectGuid::LowType guid, uint16 jobID, bool isNew, uint8 sex, uint8 hairStyle, uint8 hairColor,
        CharacterDatabaseTransaction trans) const;
    // A Full reset or Race change with Midgard set up: the picked class's look with the new head and gender, until the next Midgard session writes its own
    void AppendCharacterServiceLook(ObjectGuid guid, MWCreateBlock const& block, MWCharacterServiceStateHolder const& holder, CharacterDatabaseTransaction trans) const;
    static bool IsLookSnapshotValid(std::vector<uint8> const& bytes); // 62 bytes, version 1, 6 slots of 8
    bool IsLookSnapshotReady = false; // The table exists (CheckLookSnapshotTable at startup); off, nothing is written or read
    void CheckLookSnapshotTable(); // At startup: one error line and the feature off without mod_rowow_look_snapshot
    void WriteLookSnapshot(Player* player, char const* when); // Its own async upsert (never the save's transaction); skips unchanged bytes
    void DeleteLookSnapshot(ObjectGuid::LowType guidLow); // A character delete: its own async statement (never the delete's transaction)
    void AddLookSnapshotsToEnum(std::vector<ObjectGuid> const& guids, std::unordered_map<uint32, std::map<uint8, std::vector<uint8>>>& looks); // World thread
    std::vector<uint8> ReadStoredLookSnapshot(ObjectGuid::LowType guidLow); // The row's bytes, empty with none (a blocking read: GM command only)
    static std::vector<std::string> DescribeLookSnapshot(std::vector<uint8> const& bytes); // Decoded, for .ro looksnapshot
    std::vector<uint8> GetLastWrittenLookSnapshot(Player* player); // This session's last written bytes, empty with none

    // The job history and the sprite picked.  The client's options page hears both under the ROWOWSPRITE prefix (see SendSpriteJobsToClient)
    std::vector<uint16> GetJobHistoryJobIDs(uint16 jobID) const; // The jobs passed through to reach a job, itself included
    void RecordJobHistory(Player* player, ROWOWIdentity& identity, uint16 jobID); // A job reached: it and the jobs leading to it, written at once
    void LoadIdentityLook(Player* player, ROWOWIdentity& identity); // The history (with what the made identities' jobs lack: MW-DEV R2) at load
    std::vector<uint16> GetSpriteJobIDs(Player* player); // What may be picked: one job for each sprite the history has, in the character's gender
    // MW-DEV chunk R2: from the identity in use and the summaries (every made identity of the character, in a save slot or not)
    bool HasAnyIdentity(Player* player, ROWOWIdentity const& identity); // A made identity: the one in use or any other
    bool HasOtherIdentity(Player* player, ROWOWIdentity const& identity); // A made identity other than the one in use
    bool SetSpriteJob(Player* player, int32 jobID); // .ro spritejob: -1 for the job of the slot in use; false when it isn't one to pick
    bool SetPecoMountLook(Player* player, bool isEnabled); // .ro pecomount: the Peco shown in a ground mount's place out of Midgard, or the mount as it is
    bool SetAutoloot(Player* player, bool isEnabled); // .ro autoloot: a monster's drops straight into the bags, or on the ground
    // An item worn at these positions isn't drawn: a look slot it takes is hidden.  MW-DEV4 66g-2 (66g2-PLAN 2.4; G7 server half): world 1's hidden
    // slots on the core (Player::GetAppliedLook), which replace HiddenLookMask, .ro hidelook and ROWOWLOOKHIDE
    bool IsLookHidden(Player* player, uint32 equipPositions);
    bool SetRegenOptions(Player* player, Optional<bool> isWarcraftHPRegen, Optional<bool> isFiveSecondRuleSPRegen); // .ro hpregen and .ro spregen
    void SendSpriteJobsToClient(Player* player);

    // R9.6: the post-renewal looks' garments (robes, wings) and hat effects in the RO form, each a hidden aura (the garment's model attached
    // at the body anchor, the hat effect's looping effect), kept by RefreshIllusionDisplay like the headgear.  None without the converter's
    // RO_ITEM_GENERATE_RENEWAL_ITEMS
    static uint32 GetGarmentKey(uint32 viewID, bool isMale) { return (viewID << 1) | (isMale == true ? 1 : 0); }
    void RefreshIllusionGarment(Player* player, ROWOWIllusion const* illusion);
    void RefreshIllusionHatEffects(Player* player, ROWOWIllusion const* illusion);

    // R9.5: the identity's options on its RO illusion.  Riding a Peco shows the job's mounted body (the illusion of its job key with
    // "_riding"), and the cart (in its look) and the falcon are hidden auras attaching their models, with RO's riding and falcon icons as
    // marker auras.  Kept by RefreshIllusionDisplay, like the head
    static uint32 GetOptionLookKey(uint8 kind, uint32 look) { return (uint32(kind) << 16) | look; }
    static uint32 GetCartLook(int32 cartType, uint32 baseLevel);
    void RefreshIllusionOptionLooks(Player* player, ROWOWIllusion const* illusion);

    // R9.5: the NPC scripts' looks (emotion, specialeffect, soundeffect): hidden spells the unit casts on itself, whose visual plays RO's
    // emotion over its head, RO's effect or RO's sound (mod_rowow_script_look).  False when the converter made none for it
    static std::string GetScriptLookKey(uint8 kind, std::string const& name) { return fmt::format("{}:{}", kind, name); }
    bool PlayScriptLook(Unit* unit, uint8 kind, std::string const& name);
    bool PlayScriptLookToPlayer(Player* player, uint8 kind, std::string const& name); // On the player, seen and heard by that player only (RO's self-only packets)
    bool PlayScriptSoundToPlayer(Player* player, std::string const& fileName); // The sound heard by that player only, wherever it is (soundeffectall on a map)
    bool ClifEmotion(Unit* unit, int32 type); // clif_emotion
    bool ClifMiscEffect(Unit* unit, int32 type); // clif_misceffect (ROWOW_NOTIFYEFFECT_*): the refine and pharmacy results' effects (level ups are CastLevelUpEffect's)

    // A table of rAthena data (ROWOW_DATA_TABLE_*), or null when the converter hasn't written it
    ROWOWDataTable const* GetDataTable(std::string const& tableName) const;

    // RO combatants: an RO monster, or a player in the RO identity form.  Combat between RO combatants follows RO's rules (mod-rowow's
    // port of rAthena's pre-renewal battle code), not WoW's
    bool IsROCombatant(Unit const* unit) const;
    // MergedWorlds (MW-DEV A1a, astral; SHARED.md section 12, rule D448; Integrator T1141): the data map of a WoW map id, the physical map whose RO data
    // (cells, parts, names, map flags, portals, NPCs, spawn lines, save points) an astral twin (2491 + 10000 = 12491) reads.  A physical map is its own
    // (MapWorlds::GetDataMapId is pure arithmetic: only 10000-19999 change, and every RO map id and map key is in 1500-2999).  Every lookup of RO data by
    // a WoW map id goes through it (the accessors below fold for their callers); state kept by map id (a unit's map, a stored spot, a queued skill's map,
    // a waiting room's) and routing to a Map stay on the true id
    static uint32 DataMapId(uint32 mapID) { return MapWorlds::GetDataMapId(mapID); }
    bool IsROMap(uint32 mapID) const { return MapGridsByMapID.find(DataMapId(mapID)) != MapGridsByMapID.end(); } // A twin of an RO map is one too
    // MW-DEV chunk G4 (Nathan's descope, 2026-12-15, D3): "in Midgard" for the gates that keep RO items and zeny there is the character's map: an RO map
    // (the maps this module registers as MW_WORLD_MIDGARD, MapWorlds::SetMapWorld), in the form or not.  Not the form flag, so the form-off hold on an RO
    // map is in Midgard too
    bool IsInMidgard(Player const* player) const; // ROWOW_Storage.cpp

    // The RO monster (mob_db Id) a creature is, or 0 when it isn't an RO monster (RO town NPCs aren't)
    uint32 GetROMobID(Creature const* creature) const;

    // The mob table row of an RO monster, or -1 when it has none
    int64 GetMobRowIndex(uint32 mobID) const;

    // Whether a player is in the RO identity form, the only way a player is in the RO world
    bool IsInROForm(Player const* player) const;

    // RO identity: one per character, which the character turns into in the RO world (its job's look, level, HP/SP, zeny, spells and
    // action bars) and back out of when leaving it.  The character row keeps the character's own values throughout
    static uint64 GetIllusionJobKey(std::string const& jobKey, bool isMale);
    bool HasIllusionJobKey(std::string const& jobKey) const; // An illusion of the job key in either gender
    static std::string GetJobNameKey(std::string const& jobName); // A job name as rAthena matches it (Super_Novice is also Supernovice)
    ROWOWJob const* GetJob(uint16 jobID) const;
    uint16 GetNonBabyJobID(uint16 jobID) const; // The job less JOBL_BABY (Baby_Monk's Monk, the job itself for the others)
    uint16 GetBabyJobID(uint16 normalJobID) const; // The Baby job of a normal job (Monk's Baby_Monk), 0 for none
    static uint8 GetItemClassMask(ROWOWJob const& job); // pc_isItemClass's class_upper bit of a job (ROWOW_ITEM_CLASS_*)
    uint32 GetMapIDByMapName(std::string const& mapName) const; // The map alone; with cells, ResolveMapCell
    ROWOWMapPart const* GetMapPart(std::string const& mapName) const; // When the name is a map stitched into a bigger one, else nullptr
    uint32 ResolveMapCell(std::string const& mapName, int32& cellX, int32& cellY) const; // The map, and the cell moved onto it (a stitched map's part)
    uint32 ResolveMapArea(std::string const& mapName, int32& x1, int32& y1, int32& x2, int32& y2) const; // A box's both corners; a part's whole area for -1
    void MoveSavedSpotsOffStitchedMaps(); // Characters and save points on a map that's now a part of a bigger one go onto it
    void MoveSavedSpotsOnMovedParts(); // ... and on a part that moved in its stitched map since the last startup (mod_rowow_map_layout) go with it
    void MoveSavedSpotsAtStartup(); // MW-DEV4 ROWOW (b), FARM-LIST 14, PLAN-ROWOW-TAKEOVER Rev 1: both moves, split from LoadIdentityData (OnStartup)
    bool IsMapAliasOfAnother(std::string const& mapName) const; // An rAthena alias (pvp_y_1-1) of a map that has its own name (prontera)
    std::unordered_map<std::string, std::unordered_set<uint32>> GetMapIDsByMapFlag() const; // RoMapFlags by map key (a stitched map's parts their own)

    // Map keys: an RO map's own ID, or for a cell of a stitched map the part it's in (ROWOWMapPart::GetMapKey), which keeps its own map flags, name and
    // map-level script commands.  HasMapFlag, NoPenaltyMapIDs, script monsters' maps and the users counts go by map key
    ROWOWMapPart const* GetMapPartAt(uint32 mapID, int32 cellX, int32 cellY) const; // A gap cell is its nearer part's; nullptr off every part (and on maps of their own)
    uint32 GetMapKey(uint32 mapID, int32 cellX, int32 cellY) const;
    uint32 GetUnitMapKey(Unit const* unit) const;
    bool IsOnSameROMap(Unit const* a, Unit const* b) const; // rAthena's bl.m == bl.m: the same WoW map and, on a stitched map, the same part
    uint32 GetPositionMapKey(ROWOWPosition const& position) const;
    uint32 GetMapKeyByMapName(std::string const& mapName) const;
    uint32 GetMapIDOfMapKey(uint32 mapKey) const; // The WoW map a map key's cells are on
    std::string GetMapNameAt(uint32 mapID, int32& cellX, int32& cellY) const; // The RO name, and the cell made its own (a part's)
    std::string GetMapNameOfMapKey(uint32 mapKey) const;
    bool IsROItemTemplate(uint32 itemTemplateID) const { return ItemTemplateIDs.find(itemTemplateID) != ItemTemplateIDs.end(); }

    // The middle of an RO cell of an RO map, on the ground.  False when the map has no cell grid or no ground there
    bool GetCellPosition(uint32 mapID, int32 cellX, int32 cellY, ROWOWPosition& positionOut) const;
    // The way a player faces arriving on a cell through a warp (MergedWorlds, Nathan 2026-11-25; the converter's GetWarpArrivalOrientation
    // does the same for the warps it makes zone lines of): away from a portal beside the cell, else along the longest walk.  fallback when
    // the map has no cells
    float GetWarpArrivalOrientation(uint32 mapID, int32 cellX, int32 cellY, float fallback) const;
    void CheckArrivalFloor(Player* player); // After an arrival on an RO map: down on the floor if it's in the air above it
    void UpdateMapKey(Player* player); // In the form, each update: into another part of a stitched map (or off one) is RO's map change, the core seeing none
    void UpdateLoginDeath(Player* player, uint32 diff); // An identity that logged out dead is dead again after its login (pc_authok's 0 HP)
    void CheckNoSaveArrival(Player* player); // After a login on a nosave map: to the save point

    // The player's identity, loaded on first use (a row of defaults until the identity exists): the active Ragnarok class's (MW-DEV chunk R3: else the empty one)
    ROWOWIdentity* GetIdentity(Player* player);
    void SaveIdentity(Player* player, CharacterDatabaseTransaction trans, bool isInventorySaved);
    // One identity's (its ID: a slot's), for a character delete: its progress, its set's purge, its record rows and marker, worn legacy rows, cart and
    // family.  characterGUID: its character's, for the owner test of a cut identity's pending items (W3a)
    void DeleteIdentityRows(ObjectGuid::LowType identityID, ObjectGuid::LowType characterGUID, CharacterDatabaseTransaction trans);
    // MW-DEV chunk W3b phase B (O-162, PHASEB-PLAN 15.2): the identity's progress rows only (.ro identity reset; the character delete calls it too).
    // No item, bag, cart, worn set, pet, family or marker row
    void DeleteIdentityProgressRows(ObjectGuid::LowType identityID, CharacterDatabaseTransaction trans);
    void DeleteCharacterIdentityRows(ObjectGuid::LowType guid, CharacterDatabaseTransaction trans); // A deleted character's: every identity's (GetCharacterIdentityIDs with the cut markers), and the slots

    // MW-DEV chunk R2 (research 15e 6.4, D526; R2-PLAN C3): a character's Ragnarok identities.  GetCharacterIdentityIDs: the database's set, one blocking
    // read: the character's GUID (slot 1's identity), its save slot rows (a read-only record since R3), its links and its placement rows; withCutMarkers
    // adds the identities W3a's carried-set cut marked as the character's (a marker may name another character's identity: only the character delete
    // takes them).  GetCharacterIdentitySet: memory only, the save slots' IDs, the links, the summaries and the identity in use, in that order (no
    // placement row: a GM path adds the rows it read; an identity a GM unlinked and never made is in none of these)
    std::vector<ObjectGuid::LowType> GetCharacterIdentityIDs(ObjectGuid::LowType guid, bool withCutMarkers);
    std::vector<ObjectGuid::LowType> GetCharacterIdentitySet(Player* player);
    // The summaries (see ROWOWIdentitySummaries): GetIdentitySummaries loads the identity first (GetIdentity) and returns them; UpdateIdentitySummary
    // writes the identity's own line (upserted when made, erased when not), by its ID, at a put away
    ROWOWIdentitySummaries* GetIdentitySummaries(Player* player);
    void UpdateIdentitySummary(Player* player, ROWOWIdentity const& identity);
    // MW-DEV chunk R2's fix batch (R2-REVIEW S1, 15e 5.1): the option writers' and SaveSharedHair's upsert of mod_rowow_identity_character (never the slot):
    // updateClause on an existing row, a whole row (what the character shares now) when it has none
    void SaveIdentityCharacterColumns(ROWOWIdentity& identity, char const* updateClause);
    // MW-DEV chunk W4 (research 19 D585 as amended, research 21 1.2; W4-PLAN section 4, W4-DESIGN-CHECK M1, M2, S2, S3): the character's zeny row
    // (mod_rowow_identity_character.zeny), the one zeny purse of the character, whatever identity is in use (the empty identity 0 too).
    // GetIdentityCharacterRowInsert: the INSERT of a whole row (what the character shares now), as SaveIdentityCharacterColumns makes a first row, with zeny
    std::string GetIdentityCharacterRowInsert(ROWOWIdentity const& identity, uint32 zeny) const;
    // The zeny-only upsert into the caller's transaction: an absolute value from memory (in the form the money field, which is the zeny there; out of it
    // identity.Zeny), a first row as GetIdentityCharacterRowInsert.  Only once the zeny is shared (callers check IsZenyShared)
    void AppendCharacterZeny(Player* player, ROWOWIdentity const& identity, CharacterDatabaseTransaction trans) const;
    // Out of the form: the zeny after delta, nothing changed.  Not shared yet: StartZeny + delta only when no identity is made at all; with a made identity
    // refused (its own zeny may be in its identity row: DESIGN-CHECK M1).  nullptr and *zeny set, or the refusal's text (also below 0, or at or above
    // MAX_MONEY_AMOUNT)
    char const* GetZenyAfterChange(Player* player, ROWOWIdentity const& identity, int64 delta, uint32& zeny);
    // MW-DEV chunk W4 fix batch (W4-REVIEW S1): out of the form, the zeny as the next change sees it, so every read agrees with GetZenyAfterChange: shared,
    // identity.Zeny; not shared, the identity in use made: its own identity.Zeny; not shared, no identity made: StartZeny (I-2); not shared, another
    // identity made: 0 (the zeny is that identity's, read at its swap in; changes refused, M1)
    uint32 GetOutOfFormZeny(Player* player, ROWOWIdentity const& identity);
    // MW-DEV chunk W4 fix batch (W4-REVIEW S2): the state in which an out-of-form zeny change is refused whatever its amount (DESIGN-CHECK M1)
    bool IsOutOfFormZenyLocked(Player* player, ROWOWIdentity const& identity);
    // The mail take out of the form (HandleMailTake): identity.Zeny = zeny (from GetZenyAfterChange), shared, and its upsert into trans (with the mail's
    // money 0 in the same transaction)
    void CreditMailZeny(Player* player, ROWOWIdentity& identity, uint32 zeny, CharacterDatabaseTransaction trans);
    // MW-DEV chunk W4 (TODO T227 b; W4-PLAN section 6, W4-DESIGN-CHECK M2, S4; Integrator I-3): RO zeny never reads or writes WoW gold.  In the form
    // the money field is the zeny: GetZeny is GetMoney() and ModifyZeny is exactly ModifyMoney(delta) (its clamp to 0, its error, OnPlayerMoneyChanged),
    // and neither loads anything.  Out of the form: the character's zeny (identity.Zeny); ModifyZeny changes memory only (the next save writes it with
    // the items it paid for: SaveIdentity), false and nothing changed below 0, at or above MAX_MONEY_AMOUNT, or not shared yet with an identity made
    // (GetZenyAfterChange); one log line naming why.  Each player by its own form (vending and the buying store move zeny between two players)
    uint32 GetZeny(Player* player);
    // MW-DEV 77 (PLAN-77; research 21 item 21.2): Midgard's row of the currency list 0x558, the character's zeny pool (one per character, every identity's:
    // classId 0, no CLASS flag).  In the form the money field (IN_MONEY_FIELD, GetMoney), else the purse the next change works from (GetOutOfFormZeny); only
    // for a character with the pool (in the form, an identity made or sharing the zeny, or a made one in the summaries: D905).  Memory only (the player's
    // map thread): nothing is added while the identity or its summaries aren't loaded, and their load marks the list
    void AppendMidgardCurrency(Player* player, std::vector<MWCurrencyEntry>& entries);
    bool ModifyZeny(Player* player, int64 delta, char const* why, char const** refusal = nullptr); // (fix batch N4: *refusal the reason when false)
    // Everything queued for the character before this is written (a save, the commit of an identity put away), so its identities' rows read after it
    // are current: ONE waited commit behind what was queued before it (MW-DEV chunk R3, R3-DESIGN-CHECK M2: a ROWOWMod member, was ROWOW_ClassHandler.cpp's
    // own; SwapIdentityInUse flushes before every load of a made identity, S1).  It assumes CharacterDatabase.WorkerThreads = 1 (this env's and the dist
    // default): one connection runs the queue in order.  MW-DEV chunk R3's fix batch (R3-REVIEW S3): CheckCharacterWorkerThreads reads the setting at
    // startup (OnWorldDataLoaded since ROWOW (b)); with another value it logs one error and this waits for the whole queue instead (WaitForQueuedCharacterWrites, a mitigation only).  The
    // core already refuses to start with more than one (World.cpp, the account bank's gate), so that branch is a backstop.  The caller's thread blocks
    void FlushCharacterWrites(ObjectGuid::LowType guid) const;
    void CheckCharacterWorkerThreads(); // OnStartup: CharacterDatabase.WorkerThreads read once (IsCharacterWriteOrderUnsure)
    bool IsCharacterWriteOrderUnsure = false; // CharacterDatabase.WorkerThreads is not 1: FlushCharacterWrites waits for the whole queue
    // MW-DEV chunk R3's fix batch (R3-REVIEW S3): the carried-set cut's wait (ROWOW_CarriedSetCut.cpp, its review S5), shared: waited commits until the
    // characters database's async queue is empty, at most 10.  False when it is still not empty then.  With one worker every queued write is done when it
    // returns true; with more, a write another connection took off the queue may still be running (QueueSize counts what waits, not what runs)
    static bool WaitForQueuedCharacterWrites();
    // MW-DEV chunk R3's fix batch (R3-REVIEW S1 b): in the character's save (OnPlayerSaveCharacterValues, a logout's too), the trip's return point of an
    // identity in use that is not the one the form waits for (the empty one, or a stale made one), written to the waited-for identity's row as well:
    // the Primary's link, on a Ragnarok map out of the form with IsFormEntryPending.  So a logout before the session update's swap does not lose it.  An
    // UPDATE of that row's return_* columns only (nothing when the link is not made yet; never keyed by 0); memory only
    void AppendPendingTripReturnPosition(Player* player, CharacterDatabaseTransaction trans);

    // The identity's load (GetIdentity, in this order).  MW-DEV chunk R3: the save-slot picker is gone; its tables are a read-only record (see
    // ROWOWIdentitySummaries::RecordedSlotIdentityIDs), read here and never written
    void LoadIdentityCharacter(Player* player, ROWOWIdentity& identity); // The character's row: the zeny, head and options its identities share; the old pick (record)
    void LoadIdentitySlotRecord(Player* player); // The slot rows into the record (read only), the old pick normalised (a missing row: slot 1)
    void LoadIdentitySummaries(Player* player, ROWOWIdentity& identity); // Every made identity's summary (GetCharacterIdentityIDs), and the old zeny of the one picked
    void LoadIdentityRows(Player* player, ROWOWIdentity& identity); // The identity in use (IdentityID), from its rows
    void LoadLastIdentityID();
    char const* GetIdentityChangeBlockedText(Player* player, ROWOWIdentity const& identity) const; // Why the identity in use can't change now, null when it can
    // MW-DEV chunk R3: its tests after the place (combat, death, busy, then an NPC run), the NPC run's alone, and the Midgard entry's (R3-PLAN C5: on a
    // Ragnarok map out of the form; from the empty identity only an NPC run refuses)
    char const* GetIdentityBusyBlockedText(Player* player, ROWOWIdentity const& identity) const;
    char const* GetIdentityNpcRunBlockedText(Player* player, ROWOWIdentity const& identity) const;
    char const* GetMidgardEntryBlockedText(Player* player, ROWOWIdentity const& identity) const;

    // The Midgard achievements (see ROWOW_ACHIEVEMENT_MIDGARD_*).  The three Has functions tell whether the character has earned the achievement,
    // nothing else (false too while the achievement isn't in the server's Achievement.dbc).  No effect since 18.24c (D622); repurposed later
    bool HasMidgardPathfinder(Player const* player) const; // Base level 10
    bool HasMidgardWayfarer(Player const* player) const; // Base level 50; a plain query (the Secondary lock from 18.24a is dropped, D10)
    bool HasMidgardWorldwalker(Player const* player) const; // Transcendent second job at Job level 70
    uint32 GetHighestBaseLevel(Player* player); // The highest Base level of the character's made identities (MW-DEV R2: the summaries; 0 with none)
    bool IsMidgardWorldwalkerJob(uint16 jobID, uint32 jobLevel) const; // A Transcendent second job at its max Job level (70)
    bool HasMidgardWorldwalkerJob(Player* player); // ... of any of the character's made identities
    void GrantMidgardAchievements(Player* player); // Those the character's identities (every made one) have reached that it hasn't got yet (login,
                                                   // arriving in the RO world, a Base or Job level up, a GM's .ro level)
    void CheckMidgardAchievements(Player* player) { GrantMidgardAchievements(player); }
    void UpdateMidgardAchievementCheck(Player* player); // Every update: a check held back by GM mode or the login's loading, made once it can earn them

    // MW-DEV chunk W3b (research 19 option B, D580; RB1, RB2, RB5-RB7, RK7): the carried sets are gone.  The character's bags are its four carried
    // inventories (the core's stage 9): Shared and each class's, a Ragnarok class's too (UsesClassInventory, phase B).  Nothing is put away or swapped at a
    // form's start or end (D665), at a change of the identity in use, or on the Ragnarok page; W1's registration with the core's freeze is gone too (T228 d)
    // RE2's predicate (D587): Ragnarok gear can be worn and taken off (in the form or out of it) only by the identity in use, made and linked to a
    // Ragnarok class that is in a class slot (Primary, Secondary or Bonus).  A plain read of memory (never GetIdentity, which loads): the player's thread
    bool IsROGearWearable(Player const* player) const;
    // RB3 re-expressed (D586): with a Midgard class inventory selected (in the stock slots), an Adventurer's Bag at a bag place only changes places
    // with another bag place.  A legacy one in Shared's bag places (before the cut) may come off.  The stock item opcodes (CanPacketReceive)
    bool IsStartBagMoveRefused(Player* player, uint8 sourceBag, uint8 sourceSlot, uint8 destinationBag, uint8 destinationSlot) const;
    bool IsMidgardClassInventorySelected(Player const* player) const; // The selected carried inventory is a loaded Ragnarok (Midgard) class inventory

    // MW-DEV chunk W3a (MWDevNotes research 19 sections 3.4 and 3.5, ROWOW_CarriedSetCut.cpp): the carried-set cut.  At a start, each identity with no
    // marker has its put away set moved into mod_rowow_identity_carried_pending (a character saved in the form gets its own set back into
    // character_inventory) and a marker row (mod_rowow_identity_carried_migration), in one transaction.  The MARKER gates every reader and writer of the
    // old column and rows.  MW-DEV chunk W3b (5.1): always on; the switch ROWOW.CarriedSetCut is retired (a conf still holding it is not read)
    // The gates' state, read on first use (review M1: the purge of deleted characters, Player::DeleteOldCharacters, runs inside SetInitialWorldSettings,
    // before OnStartup), whatever ROWOW.Enabled says (review S1), and read again by RunCarriedSetCut after it writes markers.  Any thread
    bool AreCarriedSetCutTablesReady() const; // The new tables exist: every query naming them asks this first (a missing table aborts the server)
    // Any marker row: false, and every gate is a no-op with no query.  Markers are written by RunCarriedSetCut and, since W3b, by a new identity's first
    // save (SaveIdentity, plan 5.2), which tells the cached state at once (NoteCarriedSetCutMarkerWritten, W3b review M3)
    bool HasCarriedSetCutMarkers() const;
    void NoteCarriedSetCutMarkerWritten() const; // A marker was appended (a new identity's): the cached state says markers exist from now
    void RunCarriedSetCut(); // OnStartup, after LoadLastIdentityID, before any session: the cut, then the gates' state read again
    bool IsIdentityCarriedSetCut(ObjectGuid::LowType identityID) const; // Its marker, read from the database (an identity not in use, offline paths)
    void ReadCarriedSetCutMarkers(Player* player, ROWOWIdentity& identity) const; // IsCarriedSetCut and RecordedCarriedSet (a load)
    // MW-DEV chunk W3b (plan 5.3, review S4): an identity of the character the cut has not marked whose carried_set is 2 (its own bags would be only in
    // its put away rows, which nothing reads any more), or one with an unknown carried_set, from the database (one query): its ID (and carried_set), else
    // 0.  The login refuses such a character (IsLoginRefused).  Any thread (a lazy identity load)
    uint32 GetLoginRefusingCarriedIdentity(ObjectGuid::LowType guid, uint8& carriedSet) const;
    // MW-DEV chunk W3b (fix batch S0): the refusal, decided at the first call for this Player object (GetIdentity's first load calls it before reading
    // any identity row), then cached in ROWOWLoginRefusal.  False with the module off.  Every hook that does the module's work for a character asks it
    bool IsLoginRefused(Player* player) const;
    void KickRefusedLogin(Player* player) const; // Its text and the kick, once (the arrival hook, the first the client can be told in)
    // MW-DEV chunk W3b (fix batch S1): why this start did not cut (a rollover window: another process of the realm still has players), empty when it
    // ran.  Written by RunCarriedSetCut before any session; read by the refusal's log line
    std::string CarriedSetCutSkipReason;
    // MW-DEV chunk W3b (review M1): DeleteIdentityRows' purge of the identity's set (a character delete only: since W3b phase B, O-162, the reset
    // purges nothing): a cut identity's pending rows, an unmarked one's put away rows (W3a's two branches), each item deleted only when it is the
    // character's and in no other place, the rest logged and kept; then the rows.  Into the caller's transaction (the reads that log run now, the
    // deletes test again at the commit).  Fix batch S3: an item only an EverQuest profile row names besides the set keeps its item (its row goes, ERROR)
    void AppendCarriedSetItemsPurge(ObjectGuid::LowType identityID, ObjectGuid::LowType characterGUID, bool isCut, CharacterDatabaseTransaction trans) const;
    bool HandleCarriedListCommand(ChatHandler* handler, std::string const& characterText); // .ro carried list <character name or guid> (read only)
    // MW-DEV chunk W3b phase B (PHASEB-PLAN 5.3 step 2): the identity's marker, and (not adopted yet) its pending rows with the validity test: an
    // item_instance row, the character's, in no other place (GetPlaceCountSql but the pending and the EverQuest profile tables), an item template.  After
    // the caller's flush; blocking reads.  False: no cut tables
    bool ReadAdoptableSet(ObjectGuid::LowType guid, ObjectGuid::LowType identityID, ROWOWAdoptableSet& set) const;
    // MW-DEV chunk W3b phase B (W2.7, PHASEB-PLAN 9): the module holds the item (a pending row, or an uncut identity's put away row); where says which.
    // One blocking read, no module memory: any thread
    bool IsItemHeldByModule(ObjectGuid::LowType characterGuid, ObjectGuid::LowType itemGuid, std::string& where) const;
    // MW-DEV chunk W3b phase B (S12): true when .pdump write or copy is refused (ROWOW_PlayerDumpCommandScript, ROWOW_CarriedSetCut.cpp): refusedGuid is
    // the first of these characters whose Ragnarok set waits for adoption (pending rows, marker adopted_at 0), or 0 when the read failed (fix batch N3:
    // fails closed).  One blocking read
    bool GetPlayerDumpRefusingCharacter(std::vector<ObjectGuid::LowType> const& characterGuids, ObjectGuid::LowType& refusedGuid) const;
    bool HandleCarriedCheckCommand(ChatHandler* handler); // .ro carried check: research 19 3.4's counts and the cut's invariants (read only)
    // MW-DEV4 O-295 (2) (T749; O295-FEASIBILITY.md 6 a): .ro pendingmail <character name>: an offline character's adoptable pending rows mailed to it, the
    // markers of identities with left-out rows stamped adopted (ROWOW_CarriedSetCut.cpp)
    bool HandlePendingMailCommand(ChatHandler* handler, std::string const& characterText);
private:
    void ReadCarriedSetCutStateLocked() const; // Under CarriedSetCutStateMutex
    mutable std::mutex CarriedSetCutStateMutex;
    mutable bool IsCarriedSetCutStateRead = false;
    mutable bool CarriedSetCutTablesState = false;
    mutable bool CarriedSetCutMarkersState = false;
public:

    // Making a new identity and the way into the RO world, out of the form: GM and debug commands since T786 row C removed the character window's
    // Ragnarok page.  The character creation (.ro create): a new Novice, with its start items.  The hair is picked for the character's first identity only: with
    // one in another save slot the new one has their head, whatever is passed
    bool CreateIdentity(Player* player, uint32 hairStyle, uint32 hairColor);
    void StartWorldTravel(Player* player); // .ro enter: the world travel spell's 10 second cast into the RO world
    bool IsWorldTravelRequested(Player* player) const; // .ro enter's request, or a travel cast under way: a class or identity change waits (R4)
    void SendWorldTravelSpellsToClient(Player* player, bool isTravelSpellNew = false, bool isWorldReturnGone = false) const; // Order, in the RO world's book only; and a login's changes

    // Turning into the form and back, on arriving in and leaving the RO world (and at login).  These change the character's values,
    // spells and action bars, which works before the character is added to the map, so the client is first sent the character already
    // changed (no Warcraft level up effect from the level change).  The rest (the look, buffs, start items) follows once the character
    // is in the world, in CompleteROFormChange, at once when it already is
    void EnterROForm(Player* player);
    void LeaveROForm(Player* player);
    void CompleteROFormChange(Player* player);
    void RefreshROForm(Player* player); // After the identity's job, level, stats or equipment change
    void RefreshROFormValues(Player* player, ROWOWIdentity& identity); // The level, exp bar, status and maximums
    void RefreshROFormLook(Player* player); // The job's look
    void RemoveROFormAuras(Player* player); // The job's look, its head and headgear

    // Identity per world (ROWOW_WorldIdentity.cpp, and ROWOW_WorldIdentityEverQuest.cpp for the two that read mod-everquest)
    uint8 GetWorldOfMap(uint32 mapID) const; // ROWOW_WORLD_*
    bool IsNorrathMap(uint32 mapID) const; // One of mod-everquest's maps (false without it)
    bool IsUnitFlagHeldByEverQuest(Unit const* unit, uint32 flag) const; // MW-DEV chunk FLAG: EverQuestHoldsUnitFlag (false without it, or before it exists)
    bool IsUnitFlagHeldElsewhere(Unit const* unit, uint32 flag) const; // MW-DEV chunk FLAG-S2: a real WoW aura of the matching type, then IsUnitFlagHeldByEverQuest.  Ask one bit at a time
    void ReassertUnitFlagsAfterAuraRemove(Unit* unit, Aura const* aura); // MW-DEV chunk FLAG-S2 fix batch: RO's SILENCED/PACIFIED back on after a real silence or pacify aura ends
    uint32 GetEverQuestIdentityLookSpellID(Player* player) const; // The spell whose aura is the character's EverQuest look, 0 for none (the seam for the EQWOW-SoL merge)
    // City of Heroes (ROWOW_WorldIdentityCityOfHeroes.cpp, the one place that reads mod-cityofheroes; all false/nothing without it)
    bool HasCityOfHeroes() const; // mod-cityofheroes is built in and on: Primal Earth and the City of Heroes identity exist
    bool HasCityOfHeroesHero(Player* player) const; // The character has made its City of Heroes hero (the creator finished)
    void SetCityOfHeroesIdentityLook(Player* player, bool isWanted) const; // The hero's costume shown out of the CoH form (or taken off)
    bool HasCityOfHeroesFormBodyCall() const; // MW-DEV chunk 18.32: mod-cityofheroes is on and exports COH_IDENTITY_FORM_BODY_API (the CoH half of 18.32, G1)
    void SetCityOfHeroesFormBody(Player* player, bool isHeroShown) const; // ... the CoH form's body: the hero, or (false, Warcraft shown) the race body.  Nothing without the call
    ROWOWWorldIdentityState* GetWorldIdentityState(Player* player);
    char GetWorldIdentityLock(Player* player, uint8 world, uint8 worldIdentity); // ROWOW_WORLD_IDENTITY_LOCK_*: why it can't be shown there now
    char GetWorldIdentityChangeLock(Player* player, uint8 world, uint8 worldIdentity); // ... and why it can't be picked now: in combat, in a battleground, or that
    char GetWorldIdentityChangeLock(Player* player, uint8 world, uint8 worldIdentity, bool isInCombat); // ... with IsInWorldIdentityCombat asked once (a message's sixteen letters)
    // MW-DEV chunk 18.32 (research 18 R4.6, D747, D748): the override
    uint8 GetWorldOwnIdentity(uint8 world) const; // The world's own identity (Warcraft in Azeroth and off the worlds, EverQuest in Norrath, Ragnarok in Midgard, City of Heroes in Primal Earth)
    uint8 GetShownWorldIdentity(Player const* player) const; // The identity shown now (the combat flip and lock B included), as the last look refresh made it: any thread of the player's map, no create, no query; Warcraft with no state.  18.32b, 66g and 29-L4 read this, never the tables
    uint8 GetShownWorldIdentityWorld(Player const* player) const; // ... and the world it was shown for (ROWOW_WORLD_NONE with no state)
    // The identity to show now, worked out (the player's own thread: RefreshWorldIdentityLook).  MW-DEV chunk 18.32 fix batch (1832-REVIEW S2):
    // isCombatLookApplied, when given, says whether mode 1's flip was applied (false when held back: lock B, or off the worlds)
    uint8 ComputeShownWorldIdentity(Player* player, bool* isCombatLookApplied = nullptr);
    bool IsWorldIdentityFighting(Player* player); // In Warcraft's combat, or in the RO form attacking a living victim (the RO fight test of UpdateDruidForm)
    bool IsInWorldIdentityCombat(Player* player); // Lock F's combat: fighting, or an RO hit taken or dealt in the last ROWOW_WORLD_IDENTITY_FIGHT_WINDOW_IN_MS
    bool IsWorldIdentityCombatLookShown(Player* player); // Mode 1's flip: in that combat, or out of it for less than the window (the hold)
    void NoteWorldIdentityROFight(Unit* unit); // OnDamage: an RO hit by or on the unit; its player (itself, or a homunculus's or mercenary's master) noted as in an RO fight
    void ForgetWorldIdentityFight(Player* player); // MW-DEV chunk 18.32 fix batch (1832-REVIEW N1): LeaveROForm: the fight stamps cleared (memory only, no create)
    void LogWorldIdentityLook(Player* player, uint8 world, uint8 worldIdentity, bool isCombatLook); // Mode 1 only: the "world identity:" DEBUG line, on change (fix batch S2: was INFO)
    // MW-DEV chunk 18.32 fix batch (1832-REVIEW M1): mod_rowow_world_identity_mode exists.  A query naming a missing table aborts the server
    // (ER_NO_SUCH_TABLE), so the mode's read, write and delete ask this first.  Read once (information_schema), cached, any thread, as
    // AreCarriedSetCutTablesReady; a missing table is one error line at that read
    bool IsWorldIdentityModeTableReady() const;
    void CheckWorldIdentityAtStartup() const; // OnStartup: the mode table's state read (its error line, if missing), and one line for the CoH form body call (1832-REVIEW N5)
    char const* GetWorldIdentityLockText(char lock) const;
    bool IsWorldIdentityHeldBack(Player const* player) const; // In a battleground or arena: the Warcraft identity is shown whatever was picked
    // MW-DEV4 29-L O1: the core's look provider (MWIdentityLook.h), an identity assumed for an Ability Link's trigger.  The player's own thread
    void RegisterIdentityLookProvider(); // OnAfterConfigLoad(reload = false), the module on
    bool IsAssumedIdentityHeldBack(Player const* player) const; // In a physical battleground or arena; an astral one holds only the pick
    bool IsIdentityLookHeld(Player* player, uint8 mwWorld, uint8& shownWorld, std::string& why);
    void AssumeIdentityLook(Player* player, uint8 mwWorld, uint32 backstopInMS);
    void RestoreIdentityLook(Player* player);
    bool HasByHandLook(Player const* player) const; // A transform no identity put on (a guise spell, a polymorph): it shows over the identity's look
    void OnEverQuestIdentityLookHidden(Player* player); // The identity's EverQuest look was put on: mod-everquest's faction reactions made right again
    void RefreshEverQuestIdentityLookDisplay(Player* player); // The EverQuest look's display taken back from whatever set another under it (the core, at every arrival)
    void EndEverQuestMentorshipForROWorld(Player* player); // mod-everquest's mentorship ended before a trip into the RO world
    uint8 GetWorldIdentity(Player* player, uint8 world); // The pick as the client is told it: the one picked while it may be shown, else the world's own (never the combat flip: GetShownWorldIdentity)
    bool SetWorldIdentity(Player* player, uint8 world, uint8 worldIdentity, std::string& errorOut); // .identity
    uint8 GetWorldIdentityMode(Player* player); // MW-DEV chunk 18.32 (D748): ROWOW_WORLD_IDENTITY_MODE_*, the character's override mode
    bool SetWorldIdentityMode(Player* player, uint8 mode, std::string& errorOut); // .identity mode: refused out of range and in combat; written at once
    char const* GetWorldIdentityModeText(uint8 mode) const; // The mode as .identity mode tells it
    // MW-DEV4 chunk 18.32b (D749-D752): "Hide other worlds' identities", the viewer's setting
    bool SetWorldIdentityHideOthers(Player* player, bool isHiding, std::string& errorOut); // .identity hideothers on|off: written at once, every visible player sent again
    char const* GetWorldIdentityHideOthersText(bool isHiding) const; // The setting as .identity hideothers tells it
    bool IsWorldIdentityHideTableReady() const; // mod_rowow_world_identity_hide exists (read once with the mode table's state, as IsWorldIdentityModeTableReady)
    // What a hiding viewer draws for subject: ROWOW_HIDDEN_LOOK_NONE (as the subject shows itself), _RACE_BODY or _HERO.  The wearer's map thread,
    // viewer on that map: memory only (no create, no query)
    uint8 GetHiddenIdentityLook(Player const* viewer, Player const* subject) const;
    // MW-DEV4 T1284 (PLAN-T1284 design K): the job sprite's look auras kept on a character showing another world's identity in Midgard.  The illusion
    // whose look auras are kept (the Ragnarok identity's, GetWorldIdentityRagnarokLookSpellID), or null when K1 doesn't apply: the one test for K1, K2
    // and K4.  The player's own thread
    ROWOWIllusion const* GetKeptLookIllusion(Player* player);
    // KeptLookSubjects: the characters whose look auras only hiding viewers (and never the character itself) are sent, by raw guid.  Written by the
    // subject's own thread (RefreshIllusionDisplay, logout), read by CanPacketSend on any thread: under KeptLookMutex, with the count read first
    // without it, so a realm with no subject pays nothing
    void SetKeptLookSubject(Player* player, bool isSubject);
    bool IsKeptLookSubject(uint64 rawGUID) const;
    std::atomic<uint32> KeptLookSubjectCount{ 0 };
    uint32 GetWorldIdentityRagnarokLookSpellID(Player* player); // The Ragnarok identity's body: the RO illusion spell of the job sprite shown (or of the outfit on)
    // MW-DEV4 T1316 B3: on an RO map out of the form with the form still to come (the core's arrival repair seats the Ragnarok class seconds after a
    // login by world): the body on foot of the identity that repair will put in use.  0 when no Ragnarok class can be seated.  Memory only
    uint32 GetComingFormLookSpellID(Player* player);
    uint16 GetComingIdentityJobID(Player* player, ROWOWIdentity const& identity, uint16 classID); // ... its job: the linked identity's, the one it will adopt, else a Novice
    uint32 GetOutfitOption(Player* player); // The outfit options (ROWOW_OPTION_COSTUME's) of the statuses of the save slot in use: on now in the form, kept while out of it
    std::string GetOutfitIllusionJobKey(Player* player); // The mod_rowow_illusion JobKey of the outfit shown (wedding, xmas, summer), "" with none or no body for it
    uint32 GetOutfitIllusionSpellID(Player* player); // Its illusion spell in the character's gender, 0 with none
    void RequestWorldIdentityLookRefresh(Player* player); // The look made right at the end of the character's next update (an outfit went on or off)
    bool HasLearnedPecoRiding(Player* player); // Any made identity of the character has learned Riding (whatever job sprite is shown; MW-DEV R2)
    bool IsPecoShownForMount(Player* player, ROWOWJob const* shownJob); // Out of Midgard, on a ground mount: the job sprite shown rides its Peco in the mount's place
    uint32 GetMountAuraSpellID(Player const* player) const; // The spell of the mount aura the character is on (0 on none, and on a taxi)
    void RefreshWorldIdentityMount(Player* player, bool isPecoShown); // The WoW mount's model hidden while the Peco is shown in its place, and back after
    bool IsWorldIdentityLookAura(Player const* player, uint32 spellID) const; // An aura an identity put on (client hidden)
    void RefreshWorldIdentityLook(Player* player, bool isArriving = false); // The look of the identity for the world the character is in, put on (and any other it put on taken off); isArriving: on its way onto a map, before any client is sent the character
    // MW-DEV4 66g-2 (66g2-PLAN 3.2; Q1 agreed with Lane CoH): the core's shown identity world, from the last look refresh: Midgard while the Ragnarok look
    // is on; with it off, Azeroth only while the shown world is still Midgard (never 5, never 0 over another module's world)
    void ReportShownIdentityWorld(Player* player);
    Aura* AddWorldIdentityAura(Player* player, uint32 spellID); // A look's aura: client hidden, on a dead character too
    void UpdateWorldIdentity(Player* player, uint32 diffInMS); // Once a second: the look, and the client told of any change
    void SendWorldIdentityToClient(Player* player, bool isForced); // ROWOWIDENT
    std::string GetJobDisplayName(uint16 jobID) const; // An RO job as players read it, empty for no job: its step's name on a class line (Mage_High as "High Mage"), else the job table's with "_" made spaces (Lord_Knight as "Lord Knight").  Every job name a player sees goes through it (T549)
    std::string GetJobPlainDisplayName(uint16 jobID) const; // The job table's name with "_" made spaces (Mage_High as "Mage High"), empty for no job: only where the client keys on the name (ROWOWSKILLS' job list, SpellBookFrame's RAGNAROK_SPELLBOOK_JOB_VARIANTS)
    std::string GetPlayerJobDisplayName(Player* player); // The job a player in the RO form shows (who list, unit tooltip), empty out of the form
    void UpdateJobField(Player* player); // Every update: PLAYER_FIELD_MW_RO_JOB, the job every client's unit tooltip names (job + 1 in the form, else 0)
    void SendJobNamesToClient(Player* player); // ROWOWJOBNAMES, at ".ro sync": the jobs' names by ID, which UnitRagnarokJob gives
    void DeleteWorldIdentityRows(ObjectGuid::LowType guid, CharacterDatabaseTransaction trans);
private:
    mutable std::mutex KeptLookMutex;
    std::unordered_set<uint64> KeptLookSubjects;
    void ReadWorldIdentityModeTableStateLocked() const; // Under WorldIdentityModeTableStateMutex (MW-DEV chunk 18.32 fix batch, 1832-REVIEW M1)
    mutable std::mutex WorldIdentityModeTableStateMutex;
    mutable bool IsWorldIdentityModeTableStateRead = false;
    mutable bool WorldIdentityModeTableState = false;
    mutable bool WorldIdentityHideTableState = false; // MW-DEV4 chunk 18.32b: mod_rowow_world_identity_hide, read with the mode table's
public:
    void DressSpriteCorpse(Corpse* corpse); // A new corpse lying as an RO job sprite: its head and headgear named in its item fields, for the client

    // Optional content (ROWOW_Content.cpp): a player whose client hasn't Ragnarok Online's content is never shown an RO model, look or map
    std::vector<bool> RagnarokDisplayIDs; // By CreatureDisplayInfo ID: the displays of RO models (Creature\Ragnarok\...); startup only, then read-only
    std::unordered_set<uint32> RagnarokLookSpellIDs; // The auras that hang an RO look on a unit (head, headgear, garment, hat effects, option looks, illusions)
    void LoadContentData();
    bool IsRagnarokDisplay(uint32 displayID) const { return displayID < RagnarokDisplayIDs.size() && RagnarokDisplayIDs[displayID] == true; }
    bool IsRagnarokLookSpell(uint32 spellID) const { return RagnarokLookSpellIDs.find(spellID) != RagnarokLookSpellIDs.end(); }
    void RecordClientContent(uint32 accountID, uint32 clientDataVersion); // CMSG_AUTH_SESSION's report (a network thread)
    bool AccountHasRagnarokContent(uint32 accountID) const; // As the account's client reported it, or as .ro content overrides it
    int8 GetContentOverride(uint32 accountID) const; // ROWOW_CONTENT_OVERRIDE_*
    void SetContentOverride(uint32 accountID, int8 contentOverride);
    std::string GetContentStatusText(uint32 accountID) const; // What .ro content says of the account
    bool HasRagnarokContent(Player const* player) const; // The player's client has Ragnarok Online's content (in effect for its session)
    void ApplyContentAtLogin(Player* player); // OnPlayerLoadFromDB: the session's content, and off an RO map without it before the player is placed
    void ApplyContentChange(Player* player); // After .ro content: what the player is shown made right at once, and off an RO map without the content
    // Off the RO world: its return point, else home.  isExactOut: the spot is a stored true id (the return point), for TELE_TO_EXACT_MAP; home is data
    bool GetContentWayOut(Player* player, uint32& mapIDOut, float& xOut, float& yOut, float& zOut, float& oOut, bool& isExactOut);
    void SendRagnarokContentMissingMessage(Player* player) const; // Why it can't go to Midgard
    bool HandleContentCommand(ChatHandler* handler, std::string const& modeText, std::string const& nameText); // .ro content [on|off|auto] [player or account]
    uint32 GetROFormPowerMask() const; // The core's form power mask for the RO form (Player::SetFormPowerMask): SP alone
    // The power a unit's RO SP is in: a player's is its own power index (POWER_RO_SP, MergedWorlds power step P5), a monster's, homunculus's,
    // mercenary's or follower's is its mana.  Any thread that may read the unit
    static Powers SPPower(Unit const* unit);
    // The identity's SP kept in step with the form's live SP (the store a relog, leaving and a respawn come back to), only while that's real:
    // in the form, alive, the SP maximum known (above 0) and not about to die again after its login.  Anything else (the maxima not ready yet,
    // dead: death empties the power) would write 0 over the saved SP.  The player's map thread
    void SyncIdentitySP(Player* player, ROWOWIdentity& identity) const;
    void InitNewIdentity(ROWOWIdentity& identity) const; // A level 1 Novice (rAthena's new character), saving at the start point
    // MW-DEV chunk W3b phase B (O-162): every identity made (the first arrival in Midgard, .ro create): InitNewIdentity, the start items' flag, and for one
    // made again after a reset (IsRemadeByReset) its kept cart (read after a relog), and a Baby Novice when its family names a parent
    void MakeNewIdentity(Player* player, ROWOWIdentity& identity);
    void GiveNewIdentityStartItems(Player* player, ROWOWIdentity& identity); // Its general bags, then its start items, worn where they go
    // MW-DEV chunk W3b (D666): a new identity's general bags, only into the empty bag places of its class inventory, never mailed.  Phase B: from the
    // start store (the session update) only
    void GiveStartBags(Player* player, ROWOWIdentity& identity);
    // MW-DEV chunk W3b phase B (delta 1, D666, PHASEB-PLAN 6; W2.3): the session update's start store, the given up store's mail (its unworn items, never
    // a bag), one start item by mail, the Adventurer's Bags into a loaded class inventory's empty bag places (the bags given), and the refill
    void RunStartStore(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links);
    void MailStartStoreItems(Player* player, ROWOWIdentity& identity, char const* why);
    void WearStartItem(Player* player, ROWOWIdentity& identity, Item* item, uint32 equipPosition, uint8 inventory); // MW-DEV4 chunk R8b-4: a stored start item worn (class equipment)
    void MailStartItem(Player* player, uint32 itemTemplateID, uint32 amount, char const* why);
    uint32 FillEmptyBagPlaces(Player* player, uint8 inventory, char const* why);
    void RunBagRefill(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links);
    void RestoreWoWShapeshift(Player* player, ROWOWIdentity& identity); // Leaving the form: the stance or form the character came in with
    bool IsInNpcClickRange(Player const* player, Creature const* creature) const; // npc_checknear: an RO NPC on an RO map answers from here
    bool IsSpellKeptInROForm(SpellInfo const* spellInfo) const; // The same for every character (18.24c, D623: no other companion pet's summon)
    bool IsROCompanionPetSpell(SpellInfo const* spellInfo) const; // An RO companion pet's summon, which the form keeps
    bool IsCompanionPetSpell(SpellInfo const* spellInfo) const; // Any companion pet's summon (a minipet's), RO's or not
    bool IsROCompanionPetCarrier(ItemTemplate const* itemTemplate) const; // An item teaching an RO companion pet, which the form can use (the only carrier it can)
    bool IsSoldForZeny(uint32 itemTemplateID) const; // An RO item or an RO companion pet's carrier: an RO shop's, sold and bought back for zeny in the form only
    // MW-DEV4 round 33 (IsRagnarokWorldItem, Integrator ruling: Pet Carriers are RO items): the one test of "an RO item" for G4 (RO items stay in Midgard) and C4's
    // CanInventoryHoldWorldItem: an RO item (mod_rowow_item) or an RO companion pet's carrier in the RO item range (the converter's "Pet Carrier" templates)
    bool IsRagnarokWorldItem(uint32 itemTemplateID) const;
    bool IsRagnarokWorldItem(ItemTemplate const* itemTemplate) const;

    // RO status (ROWOW_Status.cpp): the port of rAthena's pre-renewal status calculation for a player (status.cpp)
    void CalculateIdentityStatus(Player* player, ROWOWIdentity& identity) const; // status_calc_pc_sub
    int32 StatusBaseAmotionPC(ROWOWIdentity const& identity, ROWOWStatus const& status) const; // status_base_amotion_pc
    int32 StatusBaseAtk(ROWOWStatus const& status) const; // status_base_atk
    void StatusCalcMisc(ROWOWStatus& status, uint32 level) const; // status_calc_misc
    static int32 GetBattleObjectType(ROWOWStatus const& status) { return status.FollowerType != 0 ? status.FollowerType : (status.IsPlayer == true ? ROWOW_BL_PC : ROWOW_BL_MOB); }
    static int32 GetElementByName(std::string const& name); // An element (Ele_* without the prefix, any case), or -1
    uint32 StatusCalcMaxHPPC(ROWOWIdentity const& identity, ROWOWStatus const& status, ROWOWStatusChange const* sc) const; // status_calc_maxhp_pc
    uint32 StatusCalcMaxSPPC(ROWOWIdentity const& identity, ROWOWStatus const& status, ROWOWStatusChange const* sc) const; // status_calc_maxsp_pc
    void StatusCalcRegen(Unit const* unit, ROWOWStatus& status) const; // status_calc_regen, for a player (its regen skills when the unit is given)
    ROWOWItem const* GetROItem(Item const* item) const;
    bool ItemDBIsRestricted(Item const* item, bool ROWOWItem::* restriction) const; // itemdb_isrestricted: the item's Trade flag, or an inserted card's
    ROWOWItem const* GetROItemByItemTemplateID(uint32 itemTemplateID) const;

    // Status points (pc.cpp): what raising a stat costs, the most it can go to, and raising it
    int32 PCNeedStatusPoint(ROWOWIdentity const& identity, uint8 statIndex, int32 value) const; // pc_need_status_point
    int32 PCMaxParameter(ROWOWIdentity const& identity) const; // pc_maxparameter
    bool PCStatusUp(Player* player, uint8 statIndex, int32 increase); // pc_statusup

    // Experience (pc.cpp): gaining it, levelling up and losing it on death
    uint64 PCNextBaseExp(ROWOWIdentity const& identity) const; // pc_nextbaseexp
    uint64 PCNextJobExp(ROWOWIdentity const& identity) const; // pc_nextjobexp
    bool PCIsMaxBaseLevel(ROWOWIdentity const& identity) const; // pc_is_maxbaselv
    bool PCIsMaxJobLevel(ROWOWIdentity const& identity) const; // pc_is_maxjoblv
    // MW-DEV chunk 35-R1b (35R1b-PLAN 2.1): the same four by a job and a level, for an identity known only by its summary (the identity versions call them)
    uint64 PCNextBaseExp(uint16 jobID, uint32 baseLevel) const;
    uint64 PCNextJobExp(uint16 jobID, uint32 jobLevel) const;
    bool PCIsMaxBaseLevel(uint16 jobID, uint32 baseLevel) const;
    bool PCIsMaxJobLevel(uint16 jobID, uint32 jobLevel) const;
    // pc_gainexp: src is the exp's source (the monster), for the bonuses against it.  MW-DEV4 chunk 37-E6: source (ROWOWExpSource) other than NONE
    // reports the award's base exp (amount) and, Lane RO feed50, its job exp (jobAmount), both before PCCalcExp's bonuses and the max level's caps
    // (a maxed body still feeds its full job half), to Player::AwardBodyExperience, after the body's own gain, with
    // reportVictim (else src) as the award's victim: the MVP's exp has no src (no bonuses against the monster) but reports its monster
    // (primaryTakes true, T961: the body, the Ragnarok Primary, was paid that award as RO experience)
    void PCGainExp(Player* player, uint64 baseExp, uint64 jobExp, Unit* src = nullptr, uint8 source = ROWOW_EXP_SOURCE_NONE, Unit* reportVictim = nullptr);
    void SendROExpGainToClient(Player* player, uint64 baseExp, uint64 jobExp, Unit* src); // The chat's experience lines (CHAT_MSG_COMBAT_XP_GAIN) of what PCGainExp gave
    void PCCalcExp(Player* player, uint64& baseExp, uint64& jobExp, Unit const* src) const; // pc_calcexp
    bool PCCheckBaseLevelUp(Player* player); // pc_checkbaselevelup
    bool PCCheckJobLevelUp(Player* player); // pc_checkjoblevelup
    // MW-DEV chunk 31-B23 (B23-PLAN 9, C10; design check S3, S5): the lent part's growth, memory only (any thread that runs the player: E6's kill credit
    // is the map thread).  GainLentExp credits the lent part named by its identity ID: CREDITED when it is the body's part, made and attached (no
    // pending or select term: the right part loaded is credited); HELD (nothing written, and the caller must not write either) for the body's own ID,
    // the body's part detached or not made, a refused login, id 0 or the module off (fix batch S3); NOT_LOADED for any other ID (only then may 37-E6
    // write that identity's row by SQL, and only by the E6 rule at ROWOWLentExpResult: relative, through the async queue).
    // Its caller is 37-E6 (CreditClassExperience; GM .ro lent exp is a test tool).  The level-ups on a target: the body's (the old forms wrap them) or its lent
    // part's (the loop and the cap; job: skill points, the tree, the status, the lent tree, its summary, the line; base: status points, its class
    // record, its summary; never HP, SP, stats or the body)
    ROWOWLentExpResult GainLentExp(Player* player, ObjectGuid::LowType identityID, uint64 baseExp, uint64 jobExp);
    bool PCCheckBaseLevelUp(Player* player, ROWOWIdentity& target);
    bool PCCheckJobLevelUp(Player* player, ROWOWIdentity& target);
    void PCDeadPenalty(Player* player); // The exp penalty part of pc_dead
    void PCLostExp(Player* player, uint64 baseExp, uint64 jobExp); // pc_lostexp

    // An RO monster's exp (mob.cpp): who hurt it how much (mob_log_damage), and its exp shared out to them when it dies (mob_dead)
    void MobLogDamage(Creature* creature, Unit* attacker, uint32 damage, uint32 damageTanked = 0);
    void MobDeadExp(Creature* creature, Unit* killer);

    // RO natural HP and SP regen (status_natural_heal), in place of WoW's while in the form
    void UpdateNaturalRegen(Player* player, uint32 diff);
    static std::vector<ROWOWTimedBonus> GetTimedBonuses(ROWOWStatus const& status); // What the worn items give now, the timers at 0
    void UpdateTimedBonuses(Player* player, ROWOWIdentity& identity, uint32 diff); // pc_bleeding and pc_regen
    // Druid forms in the RO form (Midgard Worldwalker's; unreachable since 18.24c, kept for A8b's audit): which spells are one (no flight form), and what each update keeps right for one (the
    // RO attack delay, and the energy and rage of Cat and Bear Form)
    static bool IsDruidFormSpell(SpellInfo const* spellInfo);
    void UpdateDruidForm(Player* player, uint32 diff);
    // Cat, Bear and Dire Bear Form cost no SP to shift into in the RO form: the converter's passive for it is on a druid there, and nowhere else
    void UpdateDruidShiftCost(Player* player);
    void UpdateFreeCastAttack(Player* player); // Free Cast's swings while casting
    void UpdateRestingRestoration(Player* player, uint32 diff); // MergedWorlds' Basic Skill 8 sitting regen, in place of RO's doubled sitting regen
    void ClearClientManaRegen(Player* player); // No mana regen rate for the client to fill the mana bar by in the form (its core regen is stopped)
    void UpdateSkillSPCosts(Player* player, uint32 diff); // ROWOWSPCOST: the skills' SP costs now, for the client to grey out what the SP can't pay
    void MarkSPUse(Unit* unit); // A player's skill spent its SP: the five second rule starts over
    void UpdateRestingRestorationPart(Player* player, uint32 diff, bool isResting, int32 rate, uint32& timer, uint32 spellID, bool isSP);

    // RO battle (ROWOW_Battle.cpp): the port of rAthena's pre-renewal battle code (battle.cpp) for combat between RO combatants: the normal
    // attack and the weapon, magic and misc attacks of skills.  Statuses (R6.4) and the skill cases of rAthena's switches (R6.5) plug into
    // the marked places
    ROWOWStatus const* GetROStatus(Unit const* unit) const; // status_get_status_data: a player's form, or a monster's mob_db status
    int32 PCCheckSkill(Unit const* unit, uint16 skillID) const; // pc_checkskill: the level a player in the form knows a skill at
    // MW-DEV chunk 31-B23 (B23-PLAN 6.2, S1, S2; QI2 own): the body's own level only (no lent part), for scripts (getskilllv) and Plagiarism
    int32 PCCheckOwnSkill(Unit const* unit, uint16 skillID) const;
    void ApplyMobStatus(Creature* creature); // A spawning RO monster's HP, SP and attack delay (status_calc_mob)
    bool CalculateMeleeDamage(Unit* attacker, Unit* victim, CalcDamageInfo* damageInfo); // An auto attack swing between RO combatants
    uint8 BattleWeaponAttack(Unit* src, Unit* target, ROWOWDamage& wdOut); // battle_weapon_attack, a normal attack
    bool HasNormalAttackAmmo(Player* player) const; // Whether a bow or gun has its ammo (true for every other weapon)
    // The attacks change the statuses they meet (Kyrie Eleison's hits, Lex Aeterna, Auto Counter), so they aren't const
    ROWOWDamage BattleCalcAttack(int32 attackType, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel, int32 flag); // battle_calc_attack
    ROWOWDamage BattleCalcWeaponAttack(Unit* src, Unit* target, uint16 skillID, uint16 skillLevel, int32 wflag); // battle_calc_weapon_attack
    ROWOWDamage BattleCalcMagicAttack(Unit* src, Unit* target, uint16 skillID, uint16 skillLevel, int32 mflag); // battle_calc_magic_attack
    ROWOWDamage BattleCalcMiscAttack(Unit* src, Unit* target, uint16 skillID, uint16 skillLevel, int32 mflag); // battle_calc_misc_attack
    static bool BattleCheckUndead(int32 race, int32 element); // battle_check_undead
    bool IsSkillUsingArrow(Unit const* src, uint16 skillID) const; // is_skill_using_arrow (sd->state.arrow_atk: a bow or gun's normal attack, or a skill using ammo)
    int64 BattleAttrFix(Unit* src, Unit* target, int64 damage, int32 atkElement, int32 defElement, int32 defElementLevel, int32 flag); // battle_attr_fix (either unit may be null)
    int32 BattleGetSpiritBallDamage(ROWOWDamage const& wd, Unit const* src, uint16 skillID) const; // battle_get_spiritball_damage
    float GetAutoAttackExtraRange(Player* player, Unit const* victim) const; // How much further than melee range the form's weapon reaches
    static uint32 GetWeaponHitSoundSpellID(uint8 weaponType); // The spell that plays RO's hit sound of a weapon type on its caster

    // Tells the client's RO interface the identity's levels, exp, stats and status (the RO_Identity addon, ROWOWSTATUS prefix).  MW-DEV chunk R7a
    // (research 15e W.2, D641; R7a-PLAN 2.2): out of the form too, worked out at the send, for the identity in use when it is the linked identity of the
    // active seated Ragnarok class (CanSendROStatusOutOfForm); then a trailing field 11, that seat's class key (GetROStatusClassKey).  Memory only: never
    // GetIdentity (no lazy load, no database).  isRequest: .ro status and .ro sync, which reuse an out-of-form status worked out less than 1 s before.
    // MW-DEV chunk R7a2: then field 12, "1" when the status points can be spent where the player is (in the form; out of it with
    // ROWOW.StatusPointsAnywhere), else "0": a capability, not "now" (the swap's own send goes out while its select is still pending).  MW-DEV chunk
    // F-2 (R7a2-PROOF F-2): out of the form also "0" while a form's leave is under way (IsROFormLeaveUnderWay), as CanRaiseROStatusNow
    void SendROStatusToClient(Player* player, bool isRequest = false);
    std::string GetRegenStatusText(Player* player, ROWOWIdentity const& identity) const; // MW-DEV4 T1322: ROWOWSTATUS field 13
    bool CanSendROStatusOutOfForm(Player* player, ROWOWIdentity const& identity) const;
    // MW-DEV chunk R7a2 (O-281; B23's CanSpendROSkillsNow as the model): .ro statup's test.  In the form: true (as before).  Out of it: the switch
    // (ROWOW.StatusPointsAnywhere), the status sendable out of the form (CanSendROStatusOutOfForm: made, not 0, the active seat's linked identity, login
    // decided, worn set in use) and nothing waiting (CanSpendROSkillsNow: no identity select, no form entry).  The body only: .ro statup names no class,
    // and a lent part has no status block.  Memory only.  MW-DEV chunk F-2 (R7a2-PROOF F-2): nor during the form's leave (a transfer's hold, a reset)
    bool CanRaiseROStatusNow(Player* player, ROWOWIdentity const& identity) const;
    // MW-DEV chunk F-2 fix batch (F2DEP-REVIEW N2, N3): a form's leave under way: any game form's transfer hold (IsGameFormHeld, set by the core's forced
    // leave until the arrival) or .ro identity reset's leave (IsLeavingForReset).  The one term CanRaiseROStatusNow and field 12 share.  Memory only
    static bool IsROFormLeaveUnderWay(Player const* player, ROWOWIdentity const& identity);
    // The active seated Ragnarok class's key (the Primary's, else the Secondary's: GetActiveROClassID's seat) when its class is the identity's ClassID,
    // else 0.  The record's key, never assumed equal to the class id (35-R1b)
    static uint32 GetROStatusClassKey(Player const* player, ROWOWIdentity const& identity);

    // The world travel spell: into the RO world, to where the identity last left it, or the start point.  isExactOut: the destination is a stored
    // true id (the last position: travel with TELE_TO_EXACT_MAP, A1b), not data (the save point, the start point: no flag, the traveller's plane)
    bool GetWorldTravelDestination(Player* player, ROWOWPosition& destinationOut, bool& isExactOut);

    // An RO death's "return to save point": back to life at the save point with full HP and SP
    void RespawnAtSavePoint(Player* player);
    void PCSetRestartValue(Player* player); // pc_setrestartvalue's normal resurrection: back to life with the restart HP and SP

    // Tells the client's RO interface (the RO_Identity addon) whether the player is in the form, under the ROWOWFORM prefix.  Senders: CompleteROFormChange
    // and .ro sync (each followed by a ROWOWSTATUS when the body is sendable), and MW-DEV chunk N6: UseClassIdentity's swap to a body with no status to
    // send (a 0 alone, so the addon clears canRaise: F2DEP-REVIEW N6; N6-REVIEW N1)
    void SendROFormStateToClient(Player* player) const;

    // Tells the client to forget the character's spells and shows the form's action bars.  A far teleport sends the character's own
    // again (Player::SendInitialPacketsBeforeAddToMap), so this follows every arrival on a new map in the form
    void SendROFormClientSpellsAndActions(Player* player, ROWOWIdentity const& identity) const;

    // Puts the form's action bars on the client and keeps the changes the client makes to them
    void SendIdentityActionButtons(Player* player, ROWOWIdentity const& identity) const;
    void SetIdentityActionButton(Player* player, uint8 button, uint32 packedAction);

    // The action bars of the side the character is on, sent again once it's in the world.  During a far teleport the client has no
    // character yet, so it ignores the clear and only fills in the new bars' used buttons: the other side's stayed on every empty one
    void SendFormActionButtons(Player* player, ROWOWIdentity const& identity) const;

    // The character's pet is put away while in the form, as it can't go to the RO world: a far teleport only unsummons it for the trip (and the
    // core summons it again on arrival, as logging in does), so in the form its pet number is kept by the identity until the form comes off
    bool HasCharacterPetOut(Player* player) const; // A pet of the character's is out: the one pet, or any class's (chunk 24-P6)
    void StowCharacterPet(Player* player, ROWOWIdentity& identity) const;
    void RestoreCharacterPet(Player* player, ROWOWIdentity& identity) const;

    // The RO item worn in an RO equipment position, or null
    Item* GetIdentityEquippedItem(Player* player, uint32 equipPosition) const;

    // Where the RO equipment worn is (ROWOW_WorldEquipment.cpp): world ROWOW_MAP_WORLD's equipment, a slot per position bit, a set per identity
    void RegisterWorldEquipment(); // At startup
    void RegisterGameFormHandler(); // At startup (OnAfterConfigLoad): the RO form's MWGameFormHandler (ROWOW_ClassHandler.cpp, MW-DEV stage 10 chunk 10.2)

    // MW-DEV stage 10 chunk 10.3 (ROWOW_ClassHandler.cpp; MWDevNotes research 15 sections 3 and 4): the Ragnarok classes are real classes of the core's
    // class system (world 1, Midgard).  A class is the end of a job line (mw_class_stage); a class record (mw_character_class) says which class and how
    // far, and the identity linked to it (mod_rowow_class_identity) keeps the build and plays it.  The identity's base level and base exp are the record's
    // level and experience: every change is reported through Player::SetClassProgress (ReportClassProgress), and at a load the identity wins.  An
    // identity with no link (unaligned) plays and changes jobs exactly as before
    void RegisterClassHandler(); // At startup (OnAfterConfigLoad): the world handler, the travel spells character-wide, the .mwclass info lines
    // MW-DEV4 chunk 66g-1 (ROWOW_Appearance.cpp; 66g-PLAN 2.1): world 1's MWAppearanceHandler on the core's registry, so RO items are learned
    void RegisterAppearanceHandler(); // At startup (OnAfterConfigLoad), only when the module is on
    ROWOWClassLinks* GetClassLinks(Player* player); // The character's links, read at the first call (a blocking read)
    uint16 GetIdentityClassID(Player* player, ObjectGuid::LowType identityID); // The class an identity is linked to, 0 for none
    static uint16 GetActiveROClassID(Player const* player); // The Ragnarok class in the Primary or the Secondary slot, 0 for none
    void SelectActiveClassIdentityAtLoad(Player* player, ROWOWIdentity& identity); // GetIdentity's: the active class's identity is the one loaded
    // The linked identity's base level and exp to its class record.  MW-DEV chunk 31-B23-F fix batch: ReportClassFacts, the same from kept facts, with
    // the one rule for an identity that is not the body in use (its class still linked to it, and not the seated Primary).  MW-DEV4 F1: a report
    // never lowers the record's level unless isLevelDropAllowed (the identity's own level went down: a reset, a rebirth, a job's cap, a GM's level)
    ROWOWClassReportResult ReportClassProgress(Player* player, ROWOWIdentity const& identity, bool isLevelDropAllowed = false);
    ROWOWClassReportResult ReportClassFacts(Player* player, ObjectGuid::LowType identityID, uint16 classID, uint32 baseLevel, uint32 baseExp,
        bool isLevelDropAllowed = false);
    void UpdateClassIdentity(Player* player); // The player's update: the checks and the identity select a load or a switch left pending
    // D45: a linked identity's next step only.  MW-DEV chunk R1 (research 32 D1502, D1503): an adult to the next adult, a Baby to the next Baby (not a
    // transcendent step), an adult to the Baby job of its own step only when fromAdoption (PCAdoption alone), a Baby to an adult never
    bool CanChangeJobOnClassLine(Player* player, ROWOWIdentity const& identity, uint16 jobID, bool fromAdoption = false) const;
    bool CanResetLevelOnClassLine(Player* player, ROWOWIdentity const& identity, int32 type) const; // Rebirth only as its line's next step
    std::string GetBabyLineEndText(Player* player, ROWOWIdentity const& identity) const; // D573: the adoption warning's "A Baby can never be reborn" sentence
    // MW-DEV chunk R1 (research 32 D1501): the last step of a class's line a Baby can reach (each step's job of the gender made Baby, up to a transcendent
    // step or one with no Baby job), -1 when not even step 0.  D1504: a linked child whose step is that end while its line goes on past it (a Novice on
    // the Gunslinger, Ninja, Star Gladiator or Soul Linker line) is not adopted (ROWOW_ADOPT_NO_BABY_LINE); className gets its class's name
    int32 GetBabyLineEndStep(std::vector<MWClassStage> const& stages, bool isMale) const;
    bool IsBabyLineDeadEnd(Player* baby, ROWOWIdentity const& identity, std::string* className = nullptr) const;
    // MW-DEV chunk R1 (research 15e sections 3 and 4; ROWOW_ClassHandler.cpp): the placement of a character's Ragnarok identities on classes.  The pass
    // at every login (OnPlayerLogin; the world thread, before the border's arrival repair) and from GM .ro placement run (changedBy: the GM's account,
    // 0 for the pass); the GM's outcome lines.  IsIdentityEligibleForClass is the one test of every linker and of the seat gate (memory only, const,
    // no log): the identity linked to no class, its job (a Baby read as its adult job) on the class's line, the Valkyrie's memo, the class offered, and
    // open to the roles and alignment when they are set
    std::vector<std::string> RunIdentityPlacement(Player* player, uint32 changedBy = 0);
    bool IsIdentityEligibleForClass(Player const* player, ROWOWClassLinks const& links, ObjectGuid::LowType identityID, ROWOWIdentityFacts const& facts, uint16 classID) const;
    // The classes whose line holds the identity's job (its adult job), narrowed by the Valkyrie's memo for a High Novice or high first job (research 15e
    // 3.2); step: the job's step on them (-1: on no line); memoClassID: the memo's class when it narrowed, isMemoContradicted: a memo that fits none
    std::vector<uint16> GetIdentityClassLines(ROWOWIdentityFacts const& facts, int32& step, uint16& memoClassID, bool& isMemoContradicted) const;
    // MW-DEV4 Meta step 1 (Lane RO; the core's GetMetaProgress seam): a Ragnarok class record's Meta progress in base level-ups, num / den: den the line's
    // total (each base-level run's MaxBaseLevel - 1 from the job table; a Baby's line is its first run), num those gained (the runs before a rebirth in
    // full).  den 0 (no answer) while the linked identity's job is not in memory.  The world handler's override; memory only
    void GetROClassMetaProgress(Player const* player, MWClassRecordRow const& row, uint16& num, uint16& den) const;
    // MW-DEV 68b (Lane RO; scratch/lane/68b/PLAN-68b.md Rev 1c; the core's OnPlayerBuildClassBook, 68a): the Ragnarok part of SMSG_MW_CLASS_BOOK
    // (0x559).  FillClassBook: every held Midgard class's stage (its linked identity's job's step on the class's line + 1; 0 unknown: no link, the job
    // not in memory or off the line) and the waiting identities (made, not the one in use, linked to no class; the name the job's display name, Baby
    // included, jobId the real job).  Memory only (CustomData.Get, as GetROClassMetaProgress): the player's own thread, or the world thread while the maps are
    // idle; never loads, reads the database, sends or marks.  MarkClassBook: the book is sent again at the player's next update (one send however many
    // marks), only at the five events the book shows (Lane Core S1): an identity's first load, a put away, a link or unlink, a reset, a job change.
    // Never on exp.  UpdateClassBook: the player's update, the send when marked and the inputs are in memory (else the mark waits)
    void FillClassBook(Player* player, MWClassBook& book) const;
    void MarkClassBook(Player* player) const;
    void UpdateClassBook(Player* player) const;
    // MW-DEV4 30-M5 (Lane RO; scratch/lane/30m5/30M5-PLAN.md Revision 0; ROWOW_Meta.cpp): the Meta bonus vector's reads in Ragnarok combat, each the
    // player's total in the RO form only (0 out of it, Q7), never stored into a base status.  MetaTotal: a player's total (0 for any other unit, and
    // inside a MetaReadsOffScope on its thread: the GM print's "without" pass).  MetaScale: value x (100 + total) / 100 in double, never below 0.  The
    // rest are the read sites' one-liners, named by stat: 51-56 MetaStatBonus, 8 MetaAttackMotion, 9 MetaCastTime, 46 PCSkillCooldown (and
    // SkillDelayFix's end), 5 MetaHeal, 40 MetaSPRestore, 42 MetaCritTakenTerm (per mille), 45 MetaDebuffResistChance (per 10000), 47
    // MetaTargetedDuration, 35/36 FormMaxSP and RefreshFormRegenForMaxSP, 11/12 UpdateMetaRegen; OnROMetaBonusChanged the hook's handler
    struct MetaReadsOffScope
    {
        // only: that one stat at 0 (the GM print's factor-only "without"), MW_META_STAT_NONE every stat
        explicit MetaReadsOffScope(MWMetaStat only = MW_META_STAT_NONE);
        ~MetaReadsOffScope();
        MetaReadsOffScope(MetaReadsOffScope const&) = delete;
        MetaReadsOffScope& operator=(MetaReadsOffScope const&) = delete;
    };
    float MetaTotal(Unit const* unit, MWMetaStat stat) const;
    static double MetaScale(double value, float total);
    int32 MetaStatBonus(Player const* player, ROWOWIdentity const& identity, uint8 statIndex) const;
    int32 MetaAttackMotion(Unit const* unit, int32 amotion) const;
    int32 MetaCastTime(Unit const* src, int32 casttime) const;
    int32 PCSkillCooldown(Unit* src, uint16 skillID, uint16 skillLevel) const; // pc_get_skillcooldown with bSkillCooldown, then 46
    int32 MetaHeal(Unit const* src, int32 hp) const;
    int32 MetaSPRestore(Unit* src, int32 sp); // (remembers the last one on the caster, for GM .ro meta)
    int32 MetaCritTakenTerm(Unit const* target) const;
    int32 MetaDebuffResistChance(Unit const* src, Unit const* bl, int32 type, uint8 flag) const;
    int64 MetaTargetedDuration(Unit const* src, Unit const* bl, int64 duration, uint8 flag) const;
    uint32 FormMaxSP(Unit const* unit, ROWOWStatus const& status) const;
    void RefreshFormRegenForMaxSP(Player* player, ROWOWIdentity& identity) const;
    void UpdateMetaRegen(Player* player, ROWOWIdentity& identity, uint32 diff, uint8 flag);
    void OnROMetaBonusChanged(Player* player);
    // MW-DEV4 30-M5, the followers (17 PetDamagePct, 48 PetMaxHealthPct; plan H1, Q3): a homunculus or mercenary is a core Guardian (or summon) whose
    // damage and maxima RO computes, so mod-rowow owns 17 and 48 for them.  MetaOwnerTotal: its master's total (the master in the RO form, on its map).
    // MetaPetDamage: 17 at the end of BattleCalcAttack (and the last attack remembered on the master).  FollowerMetaMaxHP: RO's max HP x the master's
    // factor (never stored: the base status, the create health and UNIT_MOD_HEALTH keep RO's own).  ApplyFollowerMaxHealth: SetMaxHealth with it.
    // ReassertFollowersMaxHealth: every follower of the player again (the hook's fallback, after the core's _RefreshMetaControlledHealth ran
    // Guardian::UpdateMaxHealth over RO's value; harmless once Lane Core's LC-1 skips such units)
    float MetaOwnerTotal(Unit const* follower, MWMetaStat stat) const;
    void MetaPetDamage(Unit const* src, ROWOWDamage& d);
    uint32 FollowerMetaMaxHP(Unit const* md, uint32 maxHP) const;
    void ApplyFollowerMaxHealth(Creature* md, uint32 roMaxHP);
    void ReassertFollowersMaxHealth(Player* sd);
    // MW-DEV4 30-M5, GM .ro meta: is_attack_critical's final chance (per mille, before the roll; Meta 42 in it unless inside a MetaReadsOffScope) of
    // attacker's normal attack on target, with no side effect (Auto Counter is not ended); 0 where it returns before the chance
    int32 MetaCritChancePreview(Unit* attacker, Unit const* target);
    // MW-DEV4 36-X10 (Lane RO; scratch/lane/36x10/PLAN-36X10.md, research 36 R1.6, D1707): the seven Meta keystone mechanics in Ragnarok combat (20, 22,
    // 25, 26, 28, 29, 31; T1192 dropped 21, 23, 27, 30).  Held: the player's total above 0 in the RO form (MetaTotal) and the core registry filled
    // (MWMetaMechanics, mod-everquest's 36-X3; empty: nothing is held).  Every number is the registry's (MetaMechParam, the research value as fallback,
    // a missing name logged once); the vector only says "held".  Elemental Balance's stacks and Lucky Strike's readiness are their auras (one state with
    // mod-everquest, which owns every re-arm clock); one cast's spend and forced crit are decided once at SkillCastEnd (MetaMechOnCastEnd) and kept as the
    // player's per-cast latch (ROWOWIdentity::MetaCast*), which the per-hit sites only read for 10 s.  BattleSimulationScope: the GM swing print reads no latch
    struct BattleSimulationScope
    {
        BattleSimulationScope();
        ~BattleSimulationScope();
        BattleSimulationScope(BattleSimulationScope const&) = delete;
        BattleSimulationScope& operator=(BattleSimulationScope const&) = delete;
    };
    // MW-DEV T1314 (ROWOW_MetaLink.cpp): the Link keystones' Ragnarok part.  MetaAreaHarmScope: the statuses given inside come from an area, which 71
    // Spreading Misery doesn't spread
    struct MetaAreaHarmScope
    {
        MetaAreaHarmScope();
        ~MetaAreaHarmScope();
        MetaAreaHarmScope(MetaAreaHarmScope const&) = delete;
        MetaAreaHarmScope& operator=(MetaAreaHarmScope const&) = delete;
    };
    void MetaNoteHarm(Unit* src, Unit* bl, int32 type) const;
    static void RegisterMetaLinkHooks();
    bool MetaMechHeld(Unit const* unit, MWMetaStat stat) const;
    int32 MetaMechParam(MWMetaStat stat, char const* name, int32 fallback) const;
    bool IsMetaHarmfulSkill(uint16 skillID) const; // a damage skill: not NoDamage, not support; at an enemy, the ground or around (Q2, Grid v2)
    bool IsMetaModulePet(Player const* player, Creature const* creature) const; // 22 (D1735): the player's homunculus or mercenary; never a taming pet (CQ20)
    void CollectMetaModulePets(Player* player, std::vector<Creature*>& pets) const; // T1314: the same ones, from the player
    void MetaMechOnCastEnd(Player* sd, uint16 skillID, uint16 skillLevel); // 20 spend and build, 26 force: the cast's latch
    void MetaMechDamage(Unit const* src, int32 attackType, uint16 skillID, ROWOWDamage& d) const; // 20: the latch's percent, end of BattleCalcAttack
    bool IsMetaLuckyStrikeSkill(uint16 skillID) const; // 26 (D41): an ability that can crit: every weapon skill
    bool MetaMechForceCrit(Unit const* src, uint16 skillID); // 26: asked only for a hit that would not crit (BattleCalcWeaponAttack); spends the ready buff
    bool IsMetaBattlemageSkill(uint16 skillID, int32 skillLevel) const; // 28: a harmful skill with a base cast time (skillLevel 0: at any level)
    int32 MetaMechCastTime(Unit const* src, uint16 skillID, uint16 skillLevel, int32 casttime) const; // 28: instant
    // MW-DEV T1314 (ROWOW_MetaKeysCast.cpp): the keystones 67 Channeler's Focus, 69 Mindful Steps, 70 Astral Oscillation, 74 All for Others
    int32 MetaKeysCastTime(Unit const* src, uint16 skillID, int32 casttime) const; // 74 on a healing skill, then 70, after 9
    void MetaKeysFocusDamage(Unit const* src, ROWOWDamage& d) const; // 67: the player's own damage
    bool IsMetaKeysOwnHealBlocked(Unit const* healer, Unit const* target) const; // 74: a player's own healing above its share does nothing
    int32 MetaMechRange(Unit const* unit, uint16 skillID, uint16 skillLevel, int32 range) const; // 28: melee
    int32 MetaMechCooldown(Unit const* src, uint16 skillID, uint16 skillLevel, int32 cooldown) const; // 28: + 150% of the base cast time
    void MetaMechOnAutoAttack(Unit* src, Unit* target, ROWOWDamage const& wd); // 28 SP, 29 extend
    void MetaMechExtendDot(Unit* src, Unit* target); // 29: a landed physical single-target attack (autoattack or weapon skill)
    void MetaMechOnBlock(Unit* blocker, Unit* attacker, int64 blocked); // 25
    bool IsMetaMechSPFree(Player const* sd, uint16 skillID) const; // 31
    // T1314: 64 Blood Pact, 66 Reckless Swings, 68 Careful Strikes (the shared rules: the core's MWMetaMelee.h)
    bool IsMetaBloodPact(Unit const* unit) const;
    int64 GetMetaBloodPactHP(Unit const* unit, int64 sp) const; // the HP that pay this SP
    bool CanPaySkillSP(Unit const* unit, int32 sp, int32 hpCost = 0) const; // a skill's SP, or the holder's HP for it
    void PaySkillSP(Unit* unit, int32 sp);
    bool IsMetaCarefulHit(Unit const* src, int32 flag) const; // 68: the holder's melee weapon hit (ROWOW_BF_*)
    void MetaMechOnSkillHit(Unit* src, Unit* target, uint16 skillID, uint16 skillLevel, int32 flag, int64 damage); // 66
    // The depth key (research 15e 3.3, research 32 D1513): the step, base level, job level, an adult job before a Baby job, then the lower identity ID.
    // True when a is deeper than b.  The placement's and (MW-DEV chunk R2, D534) the look fallback's (GetWorldIdentityRagnarokLookSpellID)
    static bool IsIdentityDeeper(ObjectGuid::LowType aID, ROWOWIdentityFacts const& a, int32 aStep, ObjectGuid::LowType bID, ROWOWIdentityFacts const& b, int32 bStep);
    void ListIdentityPlacement(Player* player, std::vector<std::string>& lines); // GM .ro placement list
    // GM .ro placement link, unlink and swap (research 15e 4.4): the guards, then one transaction waited for; reply: the GM's text either way
    bool LinkIdentityPlacementByGM(Player* player, ObjectGuid::LowType identityID, uint16 classID, uint32 accountID, std::string& reply);
    bool UnlinkIdentityPlacementByGM(Player* player, uint16 classID, uint32 accountID, std::string& reply);
    bool SwapIdentityPlacementByGM(Player* player, uint16 classID, ObjectGuid::LowType identityID, uint32 accountID, std::string& reply);
    static char const* const ClassLineRefusalText; // "That path is not compatible with your journey."
    // The handler's share (the player's own thread): the link of a class taken (an unaligned identity on its line adopted, else a new identity ID), in
    // its own transaction with the record; the identity in use made the active class's (UseClassIdentity: SwapIdentityInUse, out of the form);
    // the drift guard; a GM's .mwclass level through the identity
    // MW-DEV chunk R1: isInUseRowsLoaded false from the login's repair (SelectActiveClassIdentityAtLoad), which runs before the identity in use's rows
    // are loaded: its job, levels and memo are read from its rows then
    ObjectGuid::LowType LinkClassIdentity(Player* player, ROWOWIdentity& identity, uint16 classID, char const* why, bool isInUseRowsLoaded = true);
    // MW-DEV4 round 32 (Lane RO, SECMAKE; the Integrator's ruling): a Ragnarok Secondary's identity of a link of source NEW, not made yet, is made with
    // what a first entry writes to the identity's own rows (InitNewIdentity's values, zeny 0), so its lent part loads made and is credited (GainLentExp).
    // Two callers: OnClassActivated for a link it just made (the player's map thread: memory only, a fresh ID has no row), and UpdateLentIdentity when
    // the part it loaded is not made (isAtLentLoad: the world thread, after its flush; one marker read so a reset identity is left to its first entry).
    // Never the identity in use, never one whose summary says made, once per session per ID (ROWOWClassLinks::LinkMadeIdentityIDs); no item.  Its rows
    // go in one async transaction (CommitTransaction): every reader of them flushes first (the lent load, the adoption, the placement)
    void MakeSecondaryLinkedIdentity(Player* player, ROWOWIdentity& body, uint16 classID, ObjectGuid::LowType identityID, char const* why, bool isAtLentLoad);
    // Its rows, beside SaveIdentity's (ROWOW_Identity.cpp): made is InitNewIdentity's, the body's head copied first, zeny 0.  INSERT IGNORE throughout.
    // True: the carried-set marker was appended (the caller tells NoteCarriedSetCutMarkerWritten)
    bool AppendLinkMadeIdentityRows(Player* player, ROWOWIdentity const& body, ROWOWIdentity& made, CharacterDatabaseTransaction trans) const;
    // MW-DEV chunk 18.6 (18.6-PLAN 2.1, 2.2; the core's 18.4a create block, section 2 = MW_CREATE_SECTION_RAGNAROK: hair style, hair color).  The
    // world thread, the creation's session callback; startup data only, no lock, no read (ROWOW_Identity.cpp).
    // CheckCreateSections: the PlayerScript hook CanCreateCharacterWithSections (after the core's own checks; a not-offered world is dropped already).
    //   False refuses the creation, reason set (logged once by the core; no errgate words).  Module off, or world 1 not set up: true, the sections
    //   left ignored (logged)
    // AppendCreateRows: the hook OnPlayerCreateSave (right after the creation's SaveToDB, before its commit): the character's head and start zeny
    //   (mod_rowow_identity_character), its Ragnarok class's link to a new identity ID and that link's placement row, appended to trans, from the
    //   block and the new GUID only.  Nothing when the module is off, world 1 is not set up, or the core holds no Midgard record for the class
    // AppendCreationClassLink (ROWOW_ClassHandler.cpp: the placement row writer is file-local there): ++LastIdentityID, the link (source NEW) and its
    //   placement row (outcome LINKED_BEFORE, a Novice's facts, "linked at creation") appended to trans; the new identity ID
    bool CheckCreateSections(MWCreateBlock const& block, std::string const& name, std::string& reason) const;
    void AppendCreateRows(Player* newChar, CharacterDatabaseTransaction trans);
    // MW-DEV 18.27b (PLAN-1827b 3; Lane Core APPROVED): Ragnarok's part of the character service (MSG_MW_CHARACTER_SERVICE).  Section 17 of the state
    // answer (op 0, and op 1's guard): v1, flags (ROWOW_STATE_FLAG_ROW), the character row's head; always sent while the module is on (Q-A3), one
    // blocking primary-key read (the phase-2 fallback, as 18.27a2's section 16).  A Full reset (op 1): its head checked as a creation's
    // (CheckCreateSections), written in its transaction (the character row and every identity's copy, by one UPDATE: Lane Core M1), and on a Midgard
    // gender change the gendered jobs remapped (32-K5, the Integrator 2026-12-21).  The world thread; the character is offline
    void RegisterCharacterServiceState() const; // Lane Core M-B1: (1, 17) for op 1's guard, once at startup, only while the module is on
    static void RegisterCharacterStatements(); // CORE-MODSTMT: the module's prepared statements, from Addmod_rowowScripts (before the databases open)
    void AddCharacterServiceStateQuery(MWCharacterServiceStateHolder& holder, ObjectGuid guid) const;
    void AppendCharacterServiceOldClasses(MWCharacterServiceStateHolder const& holder, std::vector<MWOldWorldClasses>& oldClasses) const;
    void AppendCharacterServiceState(MWCharacterServiceStateHolder const& holder, ObjectGuid guid, std::vector<MWStateSection>& sections) const;
    bool CheckCharacterServiceSections(ObjectGuid guid, MWCreateBlock const& block, char const* serviceName, std::string& reason) const;
    void AppendCharacterServiceRows(ObjectGuid guid, MWCreateBlock const& block, char const* serviceName, CharacterDatabaseTransaction trans) const;
    void AppendCharacterServiceJobRemap(ObjectGuid guid, MWCreateBlock const& block, MWCharacterServiceStateHolder const& holder,
        CharacterDatabaseTransaction trans) const;
    ObjectGuid::LowType AppendCreationClassLink(ObjectGuid::LowType guid, uint16 classID, uint32 linkedAt, CharacterDatabaseTransaction trans);
    // MW-DEV chunk 10.12, re-made by R1 (research 15e 3.5's last paragraph, D536): LinkClassIdentity's choice of a waiting identity of the character (not
    // the one in use) for a class with no link: the deepest eligible one (IsIdentityEligibleForClass, Babies included), 0 for none.  R1's fix batch
    // (R1-REVIEW S2): isLoginRepair (the world thread, the caller flushed) reads the rows; else (a class taken: the player's map thread) MW-DEV chunk R2:
    // the summaries only (every made identity, in a save slot or not), no read and no flush
    ObjectGuid::LowType PickAdoptedClassIdentity(Player* player, ROWOWIdentity const& identity, ROWOWClassLinks& links, uint16 classID, ROWOWIdentityFacts& adoptedFacts,
        bool isLoginRepair);
    // MW-DEV chunk 10.12's fix batch (review M1), re-made by R1: whether the identity in use can be the class's: linked to no class, and eligible
    // (IsIdentityEligibleForClass) as it is in memory (one not made yet: a Novice with no memo).  made, factsOut (when given): what it is.  Memory only
    bool IsInUseIdentityOpenForClass(Player const* player, ROWOWIdentity const& identity, ROWOWClassLinks const& links, uint16 classID, bool* made = nullptr,
        ROWOWIdentityFacts* factsOut = nullptr) const;
    // MW-DEV chunk 10.12: the core's CanSeatClassOnMap for a Ragnarok class (ROWOW_ClassHandler.cpp); reason is the player's text
    bool CanSeatROClassOnMap(Player const* player, uint16 classID, uint8 slot, uint32 mapID, std::string& reason) const;
    // MW-DEV chunk R3: isMidgardEntry asks GetMidgardEntryBlockedText in place of GetIdentityChangeBlockedText (R3-PLAN C5 b)
    bool UseClassIdentity(Player* player, ObjectGuid::LowType identityID, bool isMidgardEntry = false);
    // MW-DEV chunk R3 (R3-PLAN C5, research 15e D541): the Midgard entry.  GetClassLinkInMemory: a class's link from memory only (0 for none, or the links
    // not read yet), for the map thread and packet handlers.  UseMidgardPrimaryIdentityAtArrival: the arrival (OnPlayerSendInitialPacketsBeforeAddToMap,
    // the world thread, before the character is added to its map), before EnterROForm: with the Primary a Midgard class whose link is not in use and the
    // empty identity in use, the link is swapped in now (nothing saved, no item moved); otherwise the deferred path (EnterROForm refuses, the session
    // update swaps).  The identity in use after it.  ClearFormEntryPending: ROWOWClassLinks::IsFormEntryPending off, logged when it was on (memory only)
    ObjectGuid::LowType GetClassLinkInMemory(Player const* player, uint16 classID) const;
    // MW-DEV chunk R3's fix batch (R3-REVIEW N1): the links object from memory only (CustomData.Get), null when it is missing or not read yet: never a
    // database read (EnterROForm runs on the map thread too, through the core's EnterGameFormNow)
    ROWOWClassLinks* GetClassLinksInMemory(Player* player) const;
    ROWOWIdentity* UseMidgardPrimaryIdentityAtArrival(Player* player);
    void ClearFormEntryPending(Player* player, char const* why) const;
    // The identity in use saved (W3b: no bags change), its summary written (by identity ID; MW-DEV R2), and the given identity loaded in its place with
    // what the identities share carried over (UseClassIdentity: the one place the identity object is made again).  The caller has asked
    // GetIdentityChangeBlockedText; appendRows (none when empty) adds the caller's rows to the save's transaction.  MW-DEV chunk R3: no save slot.  The
    // world thread, with the maps idle.  The new identity
    ROWOWIdentity* SwapIdentityInUse(Player* player, ObjectGuid::LowType identityID,
        std::function<void(CharacterDatabaseTransaction, ROWOWIdentity&)> const& appendRows = std::function<void(CharacterDatabaseTransaction, ROWOWIdentity&)>());
    // MW-DEV chunk 31-B23 (B23-PLAN Revision 1 sections 2-5, 7, 11; ROWOW_Identity.cpp): the lent part's life.
    // - GetWantedLentID: memory only.  The Secondary's link when the core lends it (Player::IsClassLent(MW_CLASS_SLOT_SECONDARY), a Midgard class), the
    //   Primary is a Midgard class whose link is the body (not 0; made or not), and that link is neither 0 nor the body's; else 0.
    // - LoadLentIdentity: the world thread, after a flush (the caller's).  Its row's job, levels, exp and points, its skill rows and the tree's variables
    //   (jobchange_level, the Plagiarism pair, granted_skill_*), never anything else; no row: Exists false (it lends nothing; no row is ever made).
    // - AppendLentRows / AppendLentIdentityRows: the saver, memory only, any thread (the character's save hook, the drop's own commit).  Two narrow
    //   UPDATEs and its skill rows (DELETE, then INSERT ... SELECT from its identity row); never a REPLACE or INSERT of mod_rowow_identity, never
    //   another column, never keyed by 0 or by the body's ID.  A detached part is written too.
    // - UpdateLentSummary: its summary's job and base values from memory (never UpdateIdentitySummary, which would take the narrow object's positions).
    // - UpdateLentIdentity: the one place a lent part is loaded or dropped, at the arrival (L1), the body swap (L2) and the session update (L3); world
    //   thread only.  ShedLentPart: detach, the derived levels cleared, and what the lent tree alone allowed taken off the body (the swap's step 0 and
    //   the session update's drop).  CountedCommit: a transaction committed with its identities counted in PendingPutAwayCommits (a view read waits).
    // - AddLentInfoLines: .mwclass info's lent line (isFull: .ro lent info's skills, merged levels and flags too)
    ObjectGuid::LowType GetWantedLentID(Player* player, ROWOWIdentity const& body) const;
    bool LoadLentIdentity(Player* player, ROWOWIdentity& body, ObjectGuid::LowType lentID);
    void AppendLentRows(Player* player, ROWOWIdentity const& body, ROWOWIdentity& lent, CharacterDatabaseTransaction trans) const;
    void AppendLentIdentityRows(Player* player, CharacterDatabaseTransaction trans) const;
    void UpdateLentSummary(Player* player, ROWOWIdentity const& lent) const;
    void UpdateLentIdentity(Player* player, ROWOWIdentity& body, char const* why, uint8 loadPoint);
    void ShedLentPart(Player* player, ROWOWIdentity& body, char const* why, bool isCompanionCheck = true); // (Fix batch S4: false when a new part loads next)
    void CountedCommit(Player* player, CharacterDatabaseTransaction trans, std::vector<ObjectGuid::LowType> const& countedIDs, char const* why);
    void AddLentInfoLines(Player* player, std::vector<std::string>& lines, bool isFull) const;
    // MW-DEV chunk 31-B23 (B23-PLAN 6.6; design check S1; O-222): CheckLentOnlyCompanions, what the body's merged skills no longer allow comes off it (the
    // Peco, the falcon, the cart; the homunculus by its own Call Homunculus only): in the form by the live setters, out of it in the saved state only
    // (the Option bits, SC_PUSH_CART in SavedStatusChanges: no send, no status calculation).  IsLentOnlyHomunculusSkillRefused: a homunculus skill the
    // body has only from its lent tree is refused with its line (the cast's begin)
    void CheckLentOnlyCompanions(Player* player, ROWOWIdentity& body);
    bool IsLentOnlyHomunculusSkillRefused(Player* player, uint16 skillID) const;
    static bool IsSkillTreeVariableName(std::string const& lowerName); // ROWOW_Progression.cpp: the variables the tree reads (35-R1b's set)
    void CheckClassProgressAtLoad(Player* player, ROWOWIdentity& identity);
    // MW-DEV chunk 31-B23-F (TODO T547): the lent part's record.  CheckLentClassProgressAtLoad: a made lent part just loaded and its record compared (INFO,
    // not ERROR: a lent record legitimately lags until its first lent report); ReportShedLentParts: the facts of parts that stopped lending, reported.
    // Both from UpdateClassIdentity only (in the world, no class switch pending, the world thread with the maps idle)
    void CheckLentClassProgressAtLoad(Player* player, ROWOWIdentity const& lent);
    void ReportShedLentParts(Player* player, ROWOWIdentity const& identity, ROWOWClassLinks& links);
    bool SetClassLevelFromCore(Player* player, uint16 classID, uint8 level, std::string* refusal);
    bool CanSwitchROClass(Player* player, uint8 slot, uint16 toClassID, std::string& reason, bool border = false, bool isGMForceSet = false, bool inPlace = false); // G5: forceset passes on a Ragnarok map out of the form; G6: an in-place request passes
    // MW-DEV stage 10 chunk 10.5 (MWDevNotes research 15 section 5.3, R8): a Ragnarok class closed by a change of roles or alignment (the handler's
    // OnClassClosed marks it) has its linked identity's worn set (world equipment, set = the identity ID; W3b: no carried half, G11) mailed by
    // the core's dormant mail (Player::PrepareClassModuleMail), from the session update once the player is settled (MailClosedClassIdentity: true when
    // it is done with the class, mailed or not; false to try again at a later update).  The identity itself, its link and its record stay
    bool MailClosedClassIdentity(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links, uint16 classID);
    // MW-DEV4 chunk R8b-5 (D763; R8b-5-PLAN, R8b-5-DESIGN-CHECK; ROWOW_WornMigration.cpp): the worn-gear migration of the old world-1 sets (kind 0, set_key =
    // identity) into the class equipment.  Only with the class's equipment (IsWornIndexFromClass, MUST-1): with E1 off nothing moves.  From the session
    // update (UpdateClassIdentity: the world thread, the maps idle) while IsWornMigrationPending.  The planner is shared with .ro wornmigrate's dry run
    bool AreWornMigrationTablesReady() const; // The audit table exists (read once; every statement naming it asks this first)
    bool HasWornMigrationSet(Player* player, ObjectGuid::LowType identityID) const; // Any item in the identity's world-1 set in memory
    void RunWornMigrationPass(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links);
    // The item rules with no player (template, positions, costume, group, collision, covers): every caller's first step
    void PlanWornMigrationItems(ROWOWWornMigrationSet& set) const;
    // The class's rules with the player (handler groups, ClassMayWearItem, the seated class's stock and container places, the stock probe)
    void PlanWornMigrationPlaces(Player* player, ROWOWWornMigrationSet& set) const;
    // Kind 1 rows (unseated classes) and inbox rows (every target pair) from the database (design check S2): a taken place goes to the bags, an inbox row
    // in the place waits.  A query that fails reads as no rows (the pass's plain INSERTs then fail its transaction, and nothing moves)
    void ApplyWornMigrationOccupancy(ObjectGuid::LowType guid, std::vector<ROWOWWornMigrationSet>& sets, bool isSeatKnown) const;
    // The one writer of the core inbox for the migration (Q-LC1: pair (1, class_id, 255, 0) is exactly that class), from the item's own kind 0 row and only
    // while item_instance names the character as the owner
    void AppendWornMigrationInboxRow(CharacterDatabaseTransaction trans, ObjectGuid::LowType guid, uint16 classID, uint8 group, ObjectGuid::LowType identityID,
        ObjectGuid::LowType itemGUID) const;
    void AppendWornMigrationAudit(CharacterDatabaseTransaction trans, ObjectGuid::LowType guid, ObjectGuid::LowType identityID, uint16 classID,
        ROWOWWornMigrationItem const& item, ROWOWWornMigrationOutcome outcome) const;
    // GM .ro wornmigrate <name|all> [dry] [from guid] (all dry: one page of characters from that guid on, review S-2)
    bool HandleWornMigrateCommand(ChatHandler* handler, std::string const& target, std::string const& mode, uint32 fromGuid);
    // A .pdump load (O-295, Lane Core's R8b-5 answer): the loaded kind 0 world-1 sets take their identities' new ids, through an offset so no unique key clashes
    void AppendWornMigrationDumpRemap(uint32 newCharGuid, PlayerDumpIdMaps const& maps, CharacterDatabaseTransaction trans) const;
    // MW-DEV chunk W3b phase B (research 19 3.4 step 2, D588; PHASEB-PLAN 5.2 and 5.3; core W2a/W2b PrepareAdoptClassInventoryItems): from the session
    // update only (the world thread, the maps idle, the player settled).  RunAdoptionPass: the classes in AdoptionClassIDs, free memory tests first, at
    // most one attempt per world tick (AdoptionTick).  RunAdoption: one attempt (one class of one character)
    enum ROWOWAdoptionResult : uint8 { ROWOW_ADOPTION_DONE = 0, ROWOW_ADOPTION_WAIT = 1, ROWOW_ADOPTION_STOPPED = 2 };
    void RunAdoptionPass(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links);
    ROWOWAdoptionResult RunAdoption(Player* player, ROWOWIdentity& identity, ROWOWClassLinks& links, uint16 classID);
    // Whether the class's linked identity is made: the identity in use by itself, another by its summary (an entry exists only when made)
    bool IsLinkedIdentityMade(Player* player, ROWOWIdentity const& identity, ObjectGuid::LowType identityID);
    // The world tick counter (ROWOW_WorldScript::OnUpdate, after the sessions' updates) and the tick of the last adoption attempt.  World thread only
    uint32 WorldTick = 0;
    uint32 AdoptionTick = 0xFFFFFFFF; // (No attempt yet: never equal to the first tick)
    // MW-DEV4 chunk R8b-5 fix 1 (review S-2): the worn-gear passes that reached the database in WornMigrationTick; at most WornMigrationPassesPerTick per
    // world tick for the server, so a relog wave or a non-dry `all` spreads over ticks.  World thread only
    static constexpr uint32 WornMigrationPassesPerTick = 20;
    uint32 WornMigrationTick = 0xFFFFFFFF;
    uint32 WornMigrationPassesInTick = 0;
    static uint8 GetWornSlot(uint32 equipPosition); // The lowest position bit's number (ROWOW_WORN_SLOT_COUNT for none)
    static uint32 GetWornEquipPosition(uint8 slot, ROWOWItem const* roItem); // The positions an item in a slot is worn in
    uint32 GetWornEquipPositionOfSlot(ROWOWIdentity const& identity, uint8 slot) const; // The index entry whose item is in a slot, 0 for none
    Item* GetWornItem(Player* player, ObjectGuid::LowType itemGUID) const; // An item worn now, or null
    Item* GetWornOrCarriedItem(Player* player, ObjectGuid::LowType itemGUID) const;
    // MW-DEV chunk W3b (research 19 X6): the free places an item of this template taken off can go to: the core's own count (the selected inventory when
    // it may hold it, then each inventory of the overflow order that may), so a check and the take-off's store agree
    uint32 GetFreeCarriedPlaces(Player* player, ItemTemplate const* proto) const;
    // MW-DEV chunk W3b (research 19 X6): every item of the four carried inventories, the selected one first (the stock slots), then the others in the
    // overflow order (Shared, the Primary's, the Secondary's, the Bonus's): each inventory's backpack places, then each bag's contents.  A bag AT a bag
    // place is not listed (it is the bag, not a thing in the bags), as the client's bag walks never named one.  For the finders whose take is by the
    // object found (Player::DestroyItemCount(Item*, ...)), which reaches a held item; a count and the take that follows use this same walk
    std::vector<Item*> GetCarriedItems(Player const* player) const;
    void RebuildWornEquipment(Player* player, ROWOWIdentity& identity) const; // The index, from the container (from the class's groups: R8b-1)
    // MW-DEV4 chunk R8b-1 (R8b-PLAN 2 and 3.2; R15e E1, E6; T810).  The Ragnarok classes' equipment group mask (the world handler's
    // GetEquipmentGroupMask, one source): 0 until R8a, then ROWOW_EQUIP_GROUP_MASK (R8b-3).  While it is 0 nothing below is used: the index comes from
    // world equipment (RebuildWornEquipment) and GetWornItem looks there only
    static uint32 GetROClassEquipmentGroupMask() { return ROWOW_EQUIP_GROUP_MASK; } // MW-DEV4 chunk R8b-3 (E1): on
    static bool IsWornIndexFromClass() { return GetROClassEquipmentGroupMask() != 0; }
    // The slot table: the group an RO item is worn in by its positions (a headgear by its highest head position, TOP > MID > LOW, a costume piece in its
    // headgear's or garment's group), ROWOW_EQUIP_GROUP_NONE for none; the groups a headgear covers (its other head positions', so a full face in Head
    // covers Neck and Shoulder; 0 for anything else); and the index key of an item worn in a group (its own positions as today: an accessory's side is
    // the trinket group's, the left hand the Off Hand's, a headgear worn in a group that is not its own only that group's position)
    static uint8 GetROEquipGroupOfLocations(uint32 locations);
    static uint32 GetROCoveredGroupMaskOfLocations(uint32 locations);
    static uint32 GetROEquipPositionOfGroup(uint8 group, uint32 locations);
    // The class slot (MW_CLASS_SLOT_*) seating the identity's Ragnarok class (ClassID), MAX_MW_CLASS_SLOTS for none
    static uint8 GetWornClassSlot(Player const* player, ROWOWIdentity const& identity);
    // MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): the wearing class of a worn item, by its group's choice (a stock slot's group, or
    // group 21 for the ammunition in effect): its class slot (MAX_MW_CLASS_SLOTS for none), its Ragnarok class id (0 for none or another world's), and
    // whether it is the identity's own class's (true too when the wearer can't be told)
    static uint8 GetWornItemClassSlot(Player const* player, Item const* item);
    static uint16 GetWornItemClassID(Player const* player, Item const* item);
    static bool IsOwnWornItem(Player const* player, ROWOWIdentity const& identity, Item const* item);
    // The index from the chosen groups (R8b-PLAN 3.2): each group with a choice gives its stock slot's item (group 21: the container item in effect).
    // MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): every group's choice counts, whichever class slot chose it (the Primary, the
    // Secondary, the Bonus); a non-Ragnarok item is left out silently.  Unchosen container items do not count.  Empty when the identity's class is not seated
    void RebuildWornIndexFromClass(Player* player, ROWOWIdentity& identity) const;
    // MW-DEV4 chunk R8b-3 (R8b-PLAN 3.3, 3.5).  GetWornIndexSignature: the class slot and each RO group's choice and worn item (MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16):
    // any class's choice), memory only.
    // UpdateWornIndexFromClass: the rebuild with its consequences, by the change against the old index: in the form the removed items'
    // UnEquipScripts and the added ones' EquipScripts, Enchant Deadly Poison ended with the right weapon, the ammo off when a new weapon does not shoot
    // it or a bow came off (ammo_unequip), then RefreshROForm (+ PCCheckAllowSkill in the form, the Ragnarok page's slots out of it).  The module's
    // own paths keep the index in step, so the hooks' mark finds no change.  CheckWornIndexFromClass: OnPlayerUpdate's (memory only, never
    // GetIdentity): a mark or a changed signature runs the update; the first build is a baseline (no scripts).  TakeWornItemOffFromClass: a worn
    // item off (a stock slot: to the bags, the place asked or anywhere, else when forced by mail; group 21: the core's TakeOffClassEquipmentItem).
    // MW-DEV4 round 33 D17 (Nathan's D17 correction, 2026-12-16): forced, an item another class slot's choice wears goes to that class's own container
    // (the core's SetEquipmentChoice to none), else as above.
    // GetWornItemOfSlot: the worn item whose index entry's slot (lowest position) is slot
    static uint64 GetWornIndexSignature(Player const* player, ROWOWIdentity const& identity);
    void UpdateWornIndexFromClass(Player* player, ROWOWIdentity& identity);
    void CheckWornIndexFromClass(Player* player);
    InventoryResult TakeWornItemOffFromClass(Player* player, Item* item, bool isAsked, uint8 bag = 0 /*NULL_BAG*/, uint8 bagSlot = 255 /*NULL_SLOT*/);
    Item* GetWornItemOfSlot(Player* player, ROWOWIdentity const& identity, uint8 slot) const;
    void ActivateIdentityEquipment(Player* player, ROWOWIdentity& identity); // The identity's set in use, the old rows moved in
    // MW-DEV chunk W3b phase B (G24, S13): the legacy worn rows (mod_rowow_identity_equipment) of the identity in use whose items are in the selected
    // inventory put on; the rest kept in memory for the next try (an adoption of this identity's set).  True when one was put on
    bool MigrateLegacyEquipmentRows(Player* player, ROWOWIdentity& identity);
    void MailWornItem(Player* player, uint8 slot);
    // Off to the RO bags (a place, a bag, or anywhere), or when forced and there's no room, by mail.  The index isn't changed
    InventoryResult MoveWornItemOff(Player* player, uint8 slot, bool isAsked, uint8 bag = 0 /*NULL_BAG*/, uint8 bagSlot = 255 /*NULL_SLOT*/);
    void RunWornItemScripts(Player* player, Item* item, bool isEquip); // Its EquipScript or UnEquipScript and its cards'
    bool TopUpWornAmmo(Player* player, Item* ammo); // The worn ammo stack takes more of its kind: from ammo, or from the bags when null
    uint32 GetWornItemCount(Player* player, uint32 itemTemplateID) const; // Scripts count worn items with the bags' (D5)
    // MW-DEV4 chunk R8b-3 (review M3): what a script counts and uses up of a kind besides the worn items.  With the class's equipment the carried items
    // without the stock equipment slots (GetCarriedItems; in-trade ones left out when isTradeSkipped), else the core's GetItemCount, as before
    uint32 GetCarriedROItemCount(Player* player, uint32 itemTemplateID, bool isTradeSkipped) const;
    void DestroyWornItemCount(Player* player, uint32 itemTemplateID, uint32 count);
    // MW-DEV4 chunk R8b-6 (E5): the client's drags on world 1's equipment container are refused (ROWOWWorldEquipmentHandler); its wear, take-off
    // and move functions are gone

    // RO items (ROWOW_Items.cpp): the port of rAthena's equipment and item use (pc.cpp), and the item's own state.  Worn items are in world
    // equipment's container (ROWOW_WorldEquipment.cpp), and the identity remembers where each is worn
    void LoadItemScriptData(); // Registers the script engine's commands and compiles the usable items' scripts
    static uint32 GetItemRefine(Item const* item);
    static bool IsItemBroken(Item const* item);
    static bool IsItemIdentified(Item const* item);
    void SendNewROItem(Player* player, Item* item, uint32 count) const; // SendNewItem, with an unidentified item named by a link that carries its state
    static void SetItemState(Player* player, Item* item, uint32 refine, bool isBroken, bool isIdentified);
    uint32 GetIdentityEquipPosition(ROWOWIdentity const& identity, ObjectGuid::LowType itemGUID) const; // Where an item is worn, 0 for not
    uint8 PCIsEquip(Player* player, ROWOWIdentity const& identity, Item const* item) const; // pc_isequip
    // MW-DEV4 chunk R8b-2 (R8b-PLAN 3.1): pc_isequip split by what each caller sees.  GetROWearRuleResult: the item's rules against a job, a base level
    // and the character's gender (gender: ROWOW_GENDER_*), in pc_isequip's order: equipment types only, the Super Novice spirit (only when
    // isSpiritApplied: ROWOW_EQUIP_ACK_SPIRIT_PASS), the level, the gender, the job and Upper/Baby masks.  identity null (a class whose identity is not
    // loaded) judges the type and the gender only (PASS on the job and the level).  PCIsEquip (PCEquipItem, PCCheckItem) adds broken and ammo;
    // ClassMayWearROItem is the class handler's ClassMayWearItem (the core's class equipment); SendROWearRefusal the refusal's line
    // (GetROWearRefusalText its text).  MW-DEV4 R8b rebase (R8a-1 W1): isLevelJudged false skips the level (the core's atLoad: already worn, or a
    // probe), so ClassMayWearROItem judges the type, the gender and the job then
    // MW-DEV4 chunk R8b-3 (review S5, S6): facts (a class's linked identity's summary, memory only) stand in for identity when that is null, so a
    // class whose identity is not loaded is judged by its job and base level as of its last save (no spirit: that is the identity in use's only)
    uint8 GetROWearRuleResult(ROWOWItem const& roItem, ROWOWIdentity const* identity, uint8 gender, bool isSpiritApplied, bool isLevelJudged = true,
        ROWOWIdentityFacts const* facts = nullptr) const;
    bool ClassMayWearROItem(Player const* player, uint16 classId, ItemTemplate const* proto, std::string* reason, bool atLoad) const;
    std::string GetROWearRefusalText(Player* player, ROWOWIdentity const& identity, ROWOWItem const& roItem, uint8 result) const;
    void SendROWearRefusal(Player* player, ROWOWIdentity const& identity, ROWOWItem const& roItem, uint8 result);
    bool IsROEquipStripped(Player* player, ROWOWItem const& roItem) const; // pc_isequip's strip statuses: that place can't be dressed until they end
    // MW-DEV4 chunk R8b-2 (R8b-PLAN 3.1; T804 Q-RO1): the player may not take RO gear off now (an NPC run's disable_items, or pc_cant_act2 in the form,
    // as clif_parse_UnequipItem).  OnPlayerCanUnequipItem sends its line through the hook's once-per-tick sender (R8b rebase, review S3).  MW-DEV4
    // chunk R8b-6: IsROTakeOffRefused (.ro takeoff's and the world-1 drag's) went with them
    bool IsROTakeOffBlocked(Player* player);
    // MW-DEV4 chunk R8b-2: the core's equip/unequip hooks for RO items in a Ragnarok class's groups (stock slots 0-18, the class containers).  Each
    // passes a WoW or EQ item, a group outside GetROClassEquipmentGroupMask() (all of them while it is 0) and a forced scope (ROWOWForcedEquipScope).
    // IsROClassEquipItem (MW-DEV4 R8b rebase, R8a-1 W3): the item is RO and pos is a Ragnarok group's address: a stock equipment slot 0-18
    // ((INVENTORY_SLOT_BAG_0 << 8) | slot; never a bag holder 19-22, review S2) that the item fits, or a class container place
    // (((87 + class slot) << 8) | group).  CanEquipROItemFromCore (not_loading only; dest is the core's resolved address, review S1): identified, the
    // NPC run and PCCantAct in the form, broken, CanEquipTick, strips, ammo, the accessory's side; each refusal sends its RO line (once per tick: the
    // core's trial checks, review S3), and the core sends the silent code 83 (the class handler's GetEquipRefusalResult).  CanUnequipROItemFromCore:
    // IsROTakeOffBlocked, at a stock slot or a class container place (R8a-3 W4).  MarkWornIndexDirty: OnPlayerEquip/OnPlayerUnequip of an RO item
    // (in the world only)
    bool IsROClassEquipItem(uint16 pos, Item const* item) const;
    bool CanEquipROItemFromCore(Player* player, uint16 dest, Item* item);
    bool CanUnequipROItemFromCore(Player* player, uint16 pos);
    void MarkWornIndexDirty(Player* player, Item const* item);
    int32 PCEquipPoint(Player* player, ROWOWIdentity const& identity, ROWOWItem const& roItem) const; // pc_equippoint
    // pc_equipitem (resultOut: why not).  True can mean the item is gone (ammo that joined the worn stack of its kind): don't use it after
    bool PCEquipItem(Player* player, Item* item, int32 reqPos, InventoryResult* resultOut = nullptr);
    // pc_unequipitem, by a position the item is worn in: off to a place in the bags (bag, bagSlot), or anywhere (ROWOW_UNEQUIP_* for the flags)
    bool PCUnequipItem(Player* player, uint32 equipPosition, int32 flag, uint8 bag = 0 /*NULL_BAG*/, uint8 bagSlot = 255 /*NULL_SLOT*/, InventoryResult* resultOut = nullptr);
    bool PCCheckItem(Player* player, ROWOWIdentity& identity); // pc_checkitem: takes off what can no longer be worn, true when anything was
    bool PCIsUseItem(Player* player, Item const* item, bool isReporting); // pc_isUseitem
    void PCUseItem(Player* player, ObjectGuid itemGUID); // pc_useitem, after the use item spell
    // pc_itemheal and pc_percentheal.  isItemUse (T1446): the player uses the item itself (PCUseItem), so its SP takes Meta 40; never an NPC script's
    // heal, its consumeitem, or areapercentheal
    void PCItemHeal(Player* player, uint32 itemID, int32 hp, int32 sp, bool isItemUse);
    int32 PCItemGroupHealRate(Player const* player, std::string const& groupName, uint32 itemID) const; // bAddItemGroupHealRate: a group's rate, or with no name the sum of the item's groups
    void PCPercentHeal(Player* player, int32 hp, int32 sp, bool isItemUse = false);
    void StatusHeal(Player* player, int64 hp, int64 sp); // status_heal on a player
    bool PCGetItemGroup(Player* player, std::string const& groupName); // ItemGroupDatabase::pc_get_itemgroup
    bool GiveROItem(Player* player, uint32 itemID, uint32 amount, bool isIdentified, Item** itemOut = nullptr); // pc_additem, what doesn't fit landing at the player's feet
    bool ItemDBIsIdentified(uint32 itemID) const; // itemdb_isidentified
    std::string GetROItemName(uint32 itemID) const; // The item's client name
    Item* PCSearchInventory(Player* player, uint32 itemID) const; // pc_search_inventory: an item of an item_db Id in the bags (identified, not worn)
    void SkillIdentify(Player* player, Item* item); // skill_identify
    void SendItemIdentifyList(Player* player); // clif_item_identify_list
    void TeleportToRandomSpot(Player* player); // A random spot on the map (AL_TELEPORT level 1), at one of its monsters' homes
    bool MapSearchRandomSpot(Map* map, uint32 mapKey, Position& positionOut) const; // map_search_freecell over the whole map: a monster's home (a part's: a free cell of it)
    void TeleportToSavePoint(Player* player); // The identity's save point (AL_TELEPORT level 2 and up)

    // RO's teleport looks (pc_setpos and unit_warp with CLR_TELEPORT: the wings, Teleport, Warp Portal, a script's warp to the save point or a random
    // spot).  The RO client shows the vanish effect (EF_TELEPORTATION2) where the player was and its new entry effect (EF_ENTRY2) where it lands, each
    // the converter's look (ROWOW_SCRIPT_LOOK_EFFECT): called just before the move, it leaves the first on the spot and has the player's update play the
    // second once it's landed
    void PlayTeleportLooks(Player* player);
    void PlayUnitTeleportLooks(Unit* unit); // unit_warp's CLR_TELEPORT for any unit (a monster's vanish effect at the spot it leaves)
    void LeaveTeleportVanishLook(Unit* unit); // EF_TELEPORTATION2 at the unit's spot, by an unseen trigger left there
    void UpdateTeleportEntryLook(Player* player);

    // Safe Step (MergedWorlds' own skill, Nathan 2026-11-12; ROWOW_SKILL_MW_SAFESTEP): every RO character knows it (PCCalcSkillTree), and its cast moves
    // the player to the nearest RO cell it can stand on (walkable, a floor near the GAT's ground with room to stand), to get out of a wall or the ground
    bool FindSafeStepSpot(Player* player, Position& spotOut) const;
    void SafeStep(Player* player);

    // Return-to-save teleports (ROWOW_ReturnTether.cpp, Nathan 2026-11-10): the items' and skills' tooltips say where the save point is (ROWOWSAVE), and
    // a teleport to it leaves a 30 minute return tether aura that, clicked off, goes back to where it was used.  Its 30 minutes are the save slot's and
    // count down only while that slot is played in the RO world (Nathan 2026-11-11)
    uint32 ReturnTetherSpellID = 0; // mod_rowow_status_spell's Special_ReturnTether (0: no tether)
    uint32 RestingRestorationHPSpellID = 0; // mod_rowow_status_spell's Special_RestingRestorationHP and _SP (0: no icon)
    uint32 RestingRestorationSPSpellID = 0;
    uint32 DruidShiftCostSpellID = 0; // mod_rowow_status_spell's Special_DruidShiftCost (0: shifting costs Warcraft's)
    bool IsReturnToSaveDataLoaded = false;
    std::string ReturnToSaveItemTemplateIDsText; // The items whose use goes to the save point (a Butterfly Wing), as the ROWOWSAVE list
    std::string ReturnToSaveSpellIDsText; // AL_TELEPORT's spells of level 2 and up
    uint32 SavePlaceUpdateTimer = 0;
    void ReturnToSavePoint(Player* player); // TeleportToSavePoint for a Butterfly Wing or Teleport's save point, with the tether
    void SetReturnTether(Player* player, ROWOWPosition const& origin, std::string const& placeName);
    // ROWOWTETHER, the place the tether goes back to, for its aura's tooltip.  isNameLookupAllowed only in the world thread (GetSavePlaceName), for a
    // tether loaded with the identity, whose place isn't known yet
    void SendReturnTetherToClient(Player* player, bool isNameLookupAllowed);
    void ClearReturnTether(Player* player);
    void RefreshReturnTether(Player* player); // Its aura as the identity's tether says (only in the form, in the RO world)
    void OnReturnTetherAuraRemoved(Player* player, bool isCancelled, bool isExpired);
    void UseReturnTether(Player* player); // The player's update, after its aura was clicked off
    void UpdateReturnTether(Player* player, uint32 diffInMS); // The player's update: its time counts down while the identity is played in the RO world
    void LoadIdentityReturnTether(ROWOWIdentity& identity);
    void SaveIdentityReturnTether(ROWOWIdentity const& identity, CharacterDatabaseTransaction trans);
    void LoadReturnToSaveData(); // World thread, once the items and skills are loaded
    std::string GetSavePlaceName(ROWOWPosition const& savePoint) const; // World thread only (the area lookup may load terrain)
    void SendSavePlaceToClient(Player* player, bool isForced); // World thread only
    void UpdateSavePlaces(uint32 diffInMS); // World thread: tells each client whose save point changed

    // Marriage and adoption (ROWOW_Family.cpp, Nathan 2026-11-11): rAthena's status.partner_id, child, father and mother, of each RO identity (save slot,
    // its IdentityID = status.char_id), kept here for every identity (mod_rowow_identity_family, written at each change) rather than on the player, as
    // a marriage, a divorce or an adoption changes two or three identities at once.  FamilyMutex guards it all; any thread reads it
    std::mutex FamilyMutex;
    bool IsFamilyLoaded = false;
    std::unordered_map<ObjectGuid::LowType, ROWOWFamily> FamiliesByIdentityID; // Only identities with a link or a pending ring removal
    std::unordered_map<ObjectGuid::LowType, ObjectGuid::LowType> CharacterGUIDsByIdentityID; // Whose save slot each linked identity is
    std::unordered_map<ObjectGuid::LowType, ROWOWFamilyCall> FamilyCallsByCharacterGUID; // WE_CALLPARTNER and the like: done in the called's own update
    std::unordered_map<ObjectGuid::LowType, ROWOWAdoptInvite> AdoptInvitesByCharacterGUID; // adopt_invite: the child (character) asked, and by whom
    std::atomic<uint32> FamilyPendingCount { 0 }; // Calls and ring removals waiting: the players' updates look only while there are any
    void LoadFamilyData(); // Once, with FamilyMutex held
    ROWOWFamily GetFamily(ObjectGuid::LowType identityID);
    ROWOWFamily GetFamily(Player* player); // The family of the identity in use (none without one)
    ObjectGuid::LowType GetIdentityCharacterGUID(ObjectGuid::LowType identityID); // The character whose identity it is (slot rows, links, placement rows), 0 if unknown
    std::string GetIdentityCharacterName(ObjectGuid::LowType identityID); // That character's name, "" if unknown
    Player* FindIdentityPlayer(ObjectGuid::LowType identityID, bool isInFormRequired); // map_charid2sd: its character online with that save slot in use
    Player* FindFamilyPlayerOnMap(Player* player, ObjectGuid::LowType identityID); // ... on the player's RO map, in the form
    bool IsWearingWeddingRing(Player* player); // pc_isequipped(WEDDING_RING_M) || pc_isequipped(WEDDING_RING_F)
    void RemoveWeddingRings(Player* player); // A divorce takes them, worn or not (in the form: the RO set on the character)
    bool PCMarriage(Player* sd, Player* dstsd); // pc_marriage
    bool PCDivorce(Player* sd); // pc_divorce (an offline or away partner loses its ring when that save slot is next played in Midgard)
    int32 PCTryAdopt(Player* p1, Player* p2, Player* baby, bool isAnswer); // pc_try_adopt: ROWOW_ADOPT_*
    void SendAdoptRefusal(Player* player, Player* baby, int32 response);
    bool PCAdoptRequest(Player* parent, Player* baby); // clif_parse_Adopt_request: the child is asked (ROWOWADOPT), or the parent told why not
    void PCAdoptReply(Player* baby, bool isAccepted); // clif_parse_Adopt_reply
    bool PCAdoption(Player* p1, Player* p2, Player* baby); // pc_adoption
    void ClearIdentityFamily(ObjectGuid::LowType identityID, CharacterDatabaseTransaction trans); // A reset or deleted identity: its links and the others' to it
    void RequestFamilyCall(Player* caster, ObjectGuid::LowType identityID); // UNT_CALLFAMILY: the identity's player comes to the caster
    void UpdateFamily(Player* player); // The player's update: a call to answer, rings a divorce took
    void SendFamilyToClient(Player* player); // ROWOWFAMILY

    // RO bonuses and cards (ROWOW_Bonus.cpp): the port of rAthena's pc_bonus..pc_bonus5 and the item part of status_calc_pc_sub, the
    // scripts of the worn items, their cards and combos, refine, card compounding (pc_insert_card) and battle_calc_cardfix
    void LoadBonusData();
    void StatusCalcPCItems(Player* player, ROWOWIdentity const& identity, ROWOWStatus& status) const; // Runs the gear's scripts into status
    void PCBonus(ROWOWScriptContext& context, std::string const& type, std::vector<int64> const& values) const; // pc_bonus..pc_bonus5
    static uint32 GetItemCard(Item const* item, uint8 slot); // The card (item_db Id) in a card slot, 0 for none
    void SetItemCard(Player* player, Item* item, uint8 slot, uint32 cardItemID) const;
    bool PCInsertCard(Player* player, Item* card, Item* equipment); // pc_insert_card
    void SendCardTargetsToClient(Player* player, Item* card); // clif_use_card: the items a card can go into (ROWOWCARDLIST)
    // MergedWorlds ro-card-slots (Nathan 2026-11-13): cards go into and come out of the RO items in the bags freely, worn or not, from the RO Cards
    // window (no card remover NPC, no cost, no failure).  The fit rules are pc_insert_card's
    bool IsCardFitFor(ROWOWItem const& roCard, Item* equipment, ROWOWItem const& roEquipment); // pc_insert_card's checks but the item being worn and a free slot
    void SendCardSlotsToClient(Player* player, Item* equipment); // ROWOWCARDSLOTS: an item's slots and cards, and the cards in the bags that fit it
    bool InsertCardFreely(Player* player, Item* card, Item* equipment); // Into the first free slot, a worn item taken off and put back on around it
    bool RemoveCardFreely(Player* player, Item* equipment, uint8 cardSlot); // Out into the bags, a worn item taken off and put back on around it
    void SendItemCardsToClient(Player* player, ROWOWIdentity& identity, bool isForced); // The cards in the bags' items (ROWOWCARDS)
    int64 BattleCalcCardFix(int32 attackType, Unit* src, Unit* target, std::bitset<ROWOW_NK_MAX> nk, uint16 skillID, int32 rhEle, int32 lhEle, int64 damage, int32 left,
        int32 flag) const; // battle_calc_cardfix
    void RunItemScript(Player* player, ROWOWScript const* script, Item const* item); // An EquipScript or UnEquipScript

    // Keeps the worn items true to the bags (one sold, mailed or destroyed is no longer worn; no bank tab takes one).  MW-DEV4 chunk R8b-6: the
    // ROWOWEQUIP message (SendEquipmentToClient) is gone: C12's cells show the worn gear
    void UpdateIdentityEquipment(Player* player, ROWOWIdentity& identity);
    static bool GetClientItemPosition(Item const* item, uint32& bagOut, uint32& slotOut); // The client's bag (0-4, ROWOW_CLIENT_BAG_WORN) and slot (from 1)
    static Item* GetItemByClientPosition(Player* player, uint32 bag, uint32 slot, bool isWornAllowed = false); // Worn items only when allowed
    static std::vector<uint32> GetClientCardBags(); // MW-DEV4 chunk R8b-4: the client containers the card lists walk

    // RO skills (ROWOW_Skills.cpp): the port of rAthena's skill tree and skill learning (pc.cpp).  The identity's learned skills are
    // known as their WoW spells while in the form, granted for the form only (never saved with the character's own spells)
    void LoadSkillData();
    void LoadSkillRow(ROWOWDataTable const& skillTable, size_t rowIndex, ROWOWSkill& skill) const; // A skill_db row's values for the engine
    ROWOWSkill const* GetSkill(uint16 skillID) const;
    uint16 GetSkillIDByName(std::string const& skillName) const; // 0 for none
    uint32 GetItemIDOfScriptValue(ROWOWScriptValue const& item) const; // The item a script's argument names: an item_db Id, or an AegisName
    ROWOWSkillTreeEntry const* GetSkillTreeEntry(uint16 jobID, uint16 skillID) const;
    // pc_checkskill.  MW-DEV chunk 31-B23 (B23-PLAN 6.2; design check N11): the higher of the identity's own answer (PCCheckOwnSkill: today's
    // pc_checkskill, its clone, item and temporary steps included) and its attached lent part's learned level (LentSkillLevelsByID), so the grant, the
    // SP costs and the cast check agree.  PCCheckOwnSkill at the own-only sites (the summary's Riding, the reset's dismounts, the tree's own tests,
    // getskilllv, Plagiarism, PCAddTempSkill).  GetLentSkillLevel: the attached part's level alone (0 detached or none).  RefreshLentSkills: the
    // derived map from the lent part's tree at the body's base level (memory only); IsLentAttached: a part loaded, made and not detached
    int32 PCCheckSkill(ROWOWIdentity const& identity, uint16 skillID) const;
    int32 PCCheckOwnSkill(ROWOWIdentity const& identity, uint16 skillID) const;
    int32 GetLentSkillLevel(ROWOWIdentity const& identity, uint16 skillID) const;
    void RefreshLentSkills(ROWOWIdentity& body) const;
    static bool IsLentAttached(ROWOWIdentity const& body);
    uint16 SkillTreeGetMax(uint16 skillID, uint16 jobID) const; // skill_tree_get_max
    uint32 PCCalcSkillPoint(ROWOWIdentity const& identity) const; // pc_calc_skillpoint: the points spent
    uint16 PCCalcSkillTreeNormalizeJob(ROWOWIdentity const& identity) const; // pc_calc_skilltree_normalize_job: the job whose tree it may use
    void GetSkillUpLimitPoints(ROWOWIdentity const& identity, int32& firstJobSkillPointsOut, int32& secondJobSkillPointsOut) const; // skillup_limit's
    // pc_calc_skilltree.  MW-DEV chunk 31-B23 (B23-PLAN 3, Q3): treeBaseLevel, when not 0, is the base level the tree's needs are tested at (a lent
    // part's tree is tested at the body's base level; its own BaseLevel keeps its row's value)
    void PCCalcSkillTree(ROWOWIdentity& identity, uint32 treeBaseLevel = 0) const;
    // MW-DEV chunk 31-B23 (B23-PLAN 8.2, 8.3; OUTOFFORM H2; design check N4): pc_skillup on a target, the body or its lent part (never another
    // identity), in or out of the form.  Its tree is worked out before the tests and after the level (a lent part's at the body's base level); no
    // refresh or send: the command refreshes and sends once at its end
    bool PCSkillUp(Player* player, ROWOWIdentity& target, uint16 skillID);
    // pc_skill (ADDSKILL_PERMANENT): a quest NPC or a GM sets a skill's level.  isAnnounced (a script's grant: a quest NPC, a wedding): a level it
    // didn't have is told in chat, "You have learned First Aid." (Nathan 2026-11-12)
    void PCSkill(Player* player, uint16 skillID, uint16 level, bool isAnnounced = false);
    std::string GetSkillDisplayName(uint16 skillID) const; // The skill's name as its spells and the RO skill window show it (the RO client's), else skill_db's
    void PCAddTempSkill(ROWOWIdentity& identity, uint16 skillID, int32 level, bool isAddLevel) const; // pc_skill's ADDSKILL_TEMP and ADDSKILL_TEMP_ADDLEVEL
    void PCRefreshItemSkills(Player* player, ROWOWIdentity& identity); // After a status calculation: the skills equipment grants, to its spells and window
    bool PCCheckSkillIsGranted(ROWOWIdentity const& identity, uint16 skillID) const; // pc_checkskill_flag > SKILL_FLAG_PERMANENT
    bool IsSkillPermGranted(ROWOWIdentity const& identity, uint16 skillID) const; // SKILL_FLAG_PERM_GRANTED: learned off the tree, no skill points
    // pc_jobchange (MW-DEV 10.3: a linked identity's line, but for a GM's .ro job).  MW-DEV R1 (research 32 D1503): fromAdoption lets an adult take the
    // Baby job of its own step; only PCAdoption passes it
    void PCJobChange(Player* player, uint16 jobID, bool isGMChange = false, bool fromAdoption = false);
    int64 PCJobIDToMapID(int32 jobID) const; // pc_jobid2mapid: the job's class (MAPID, EAJ_), -1 for none
    int32 PCMapIDToJobID(uint64 mapID, bool isMale) const; // pc_mapid2jobid: -1 for none
    int32 PCResetSkill(Player* player); // pc_resetskill (flag 1): the skill points it gave back
    void RemoveForgottenSkillButtons(Player* player, ROWOWIdentity& identity, std::vector<uint16> const& skillIDs); // Off the form's action bars
    void PCResetState(ROWOWIdentity& identity) const; // pc_resetstate: the stats back to 1 and their points back (the caller refreshes the form)
    void PCResetLvl(Player* player, int32 type); // pc_resetlvl: rebirth (1), or base and job level 1 (2), base (3) or job (4) level 1
    std::vector<uint16> GetSkillTreeJobIDs(uint16 jobID) const; // The jobs whose skills the skill window shows, Novice first
    int64 GetIdentityVariable(ROWOWIdentity const& identity, std::string const& name) const;
    void SetIdentityVariable(ROWOWIdentity& identity, std::string const& name, int64 value) const;
    void RefreshIdentitySkills(Player* player, ROWOWIdentity& identity); // The tree, then the skill spells the form knows
    void GrantIdentitySkillSpells(Player* player, ROWOWIdentity& identity); // The learned skills' spells while in the form, none otherwise
    bool IsIdentitySkillSpell(Player* player, uint32 spellID) const; // A spell of a skill the form knows
    // MW-DEV 75d (PLAN-75d 2): the skill spells the identity would know in the form, whether it is in it or not: own (its tree's learned levels, its
    // temporary, item and Plagiarism skills) and lent (the attached lent part's tree, IsLentAttached); each sorted and unique.  Memory only, const:
    // GrantIdentitySkillSpells grants own + lent in the form, and the Midgard handler's GetSeatedAbilities answers from the same rule
    void CollectIdentitySkillSpells(ROWOWIdentity const& identity, std::vector<uint32>& own, std::vector<uint32>& lent) const;
    // The skill window's tree (ROWOWSKILLS).  MW-DEV chunk 35-R1b (35R1b-PLAN 2.3; B23-PLAN 8.1 plans the same argument): prefix ROWOW_SKILL_VIEW_PREFIX
    // sends a read-only tree (a scratch identity's) under its own prefix, which FrameXML's spell book and the addon's live tree never read; only the live
    // prefix marks the Progression summary (design check N1)
    void SendSkillsToClient(Player* player, ROWOWIdentity& identity, bool isForced, char const* prefix = "ROWOWSKILLS");
    // MW-DEV chunk 31-B23 (B23-PLAN 8.1; design check MUST-1, S6, N6): the lent tree (ROWOWLENTSKILLS, ROWOWSKILLS' grammar, without the lent object's
    // Safe Step and Plagiarism copy) or, with no live lent tree, an empty one ("B<tab>0<tab><tab>0:0:0", then "E") so every listener clears through
    // one prefix; then "ROWOWTREES<tab><body classKey><tab><lent classKey or 0>".  The body key is GetROStatusClassKey's (0 while the body is not the
    // active seat's); the lent key the seated Secondary's, only for a part made, attached and not pending (GetLiveLentClassKey)
    void SendLentTreesToClient(Player* player, ROWOWIdentity& body, bool isForced);
    uint32 GetLiveLentClassKey(Player* player, ROWOWIdentity const& body) const;

    // MW-DEV chunk 35-R1b (ROWOW_Progression.cpp; 35R1b-PLAN 2.1, 2.2; LAYOUT-0x57C-v1): the Progression summary's Ragnarok rows.  Kind 5
    // (MW_PROGRESSION_KIND_RAGNAROK_SKILLS) on every seated Midgard class's row: count the skill points of the class's identity, flags 1|8 when they can
    // be spent now (CanSpendROSkillsNow, with points) or 0 (none), 2 (read-only) otherwise; and the row's base exp (xp, xpForNext), job exp and job level
    // (0/0 pairs at the top level).  FillROProgressionSummary: the core's OnPlayerProgressionSummary, memory only (the identity in use, the links, the
    // summaries; no load, no database, no send, never a mark).  CanSpendROSkillsNow: the one test of "spendable now" (made, the active Ragnarok class's,
    // no identity select or form entry waiting, in the form: the last term is the one B23 drops, O-140).  MarkROProgression: the summary is built again
    // at the player's next second (Player::MarkProgressionSummaryDirty), after a change of anything kind 5 or the job fields show; never from the hook
    void FillROProgressionSummary(Player* player, MWProgressionSummary& summary) const;
    bool CanSpendROSkillsNow(Player* player, ROWOWIdentity const& identity) const;
    // MW-DEV chunk 31-B23 (B23-PLAN section 0 item 2): the lent tree spendable now: the body's test, and its part made, attached, the seated Secondary's
    // class, the core still lending it, no lent select waiting.  Memory only
    bool CanSpendLentSkillsNow(Player* player, ROWOWIdentity const& body) const;
    void MarkROProgression(Player* player) const;
    // MW-DEV chunk 35-R1b (ROWOW_Progression.cpp; 35R1b-PLAN 2.3, design check MUST-1): .ro skills <classKey>, the read-only tree of a seated Ragnarok
    // class (ROWOWSKILLVIEW: H, then B/S/E as ROWOWSKILLS's), from memory for the identity in use, else by an async read of its three tables, which waits
    // for its put away's commit.  Never writes or saves anything: the tree is a scratch identity's, never in CustomData.  RequestROSkillView: the
    // command's (the world thread: it makes the state).  SendROSkillViewCapability: .ro sync's "C 1" line.  GetROSkillViewShared: the swap's (the
    // world thread: it makes the state); NoteROPutAwayCommitDone: the put away commit's AfterComplete (the session's callbacks)
    void RequestROSkillView(Player* player, uint32 classKey);
    void SendROSkillViewCapability(Player* player);
    std::shared_ptr<ROWOWSkillViewShared> GetROSkillViewShared(Player* player);
    void NoteROPutAwayCommitDone(WorldSession* session, ObjectGuid guid, std::shared_ptr<ROWOWSkillViewShared> const& shared, ObjectGuid::LowType putAwayID,
        bool isCommitted, char const* why = "SwapIdentityInUse"); // MW-DEV chunk 31-B23 (design check N5): why, the counted commit's caller

    // The RO skill engine (ROWOW_SkillEngine.cpp): the port of rAthena's skill use (skill.cpp, and unit.cpp's casting).  An RO skill level is
    // a WoW spell that only shows the cast; ROWOW_SkillSpellScript hands it here: the cast conditions and costs, the cast time and after-cast
    // delay, the castend dispatch to the skill's ROWOWSkillImpl (one class per skill, registered by job), skill_attack with its delivery and
    // knockback, area searches in RO cells and healing.  Any RO combatant casts through it (a player in the form or an RO monster); it runs
    // in the map thread the caster and its targets share, and only reads the skill data loaded at startup
    void RegisterSkillImpl(ROWOWSkillImpl* impl); // Takes it over (startup only)
    ROWOWSkillImpl const* GetSkillImpl(uint16 skillID) const;
    bool GetSkillOfSpell(uint32 spellID, uint16& skillIDOut, uint16& skillLevelOut) const; // The skill and level of an RO skill spell
    uint32 GetSkillSpellID(uint16 skillID, uint16 skillLevel) const; // 0 when the level has no spell
    static uint64 GetTick(); // gettick: game time in ms
    ROWOWSkillUnitData* GetSkillUnitData(Unit* unit) const; // unit_bl2ud
    Unit* MapID2BL(Unit* origin, int32 id) const; // map_id2bl for an id a status keeps (a GUID's counter), near the origin
    void GetUnitCell(Unit const* unit, int32& xOut, int32& yOut) const; // The RO cell a unit stands on
    void GetWorldCell(uint32 mapID, float worldX, float worldY, int32& xOut, int32& yOut) const;
    int32 DistanceBL(Unit const* src, Unit const* target) const; // distance_bl, in cells
    int32 DistanceMathBL(Unit const* src, Unit const* target) const; // distance_math_bl, in cells
    int32 SkillGetRange2(Unit const* unit, uint16 skillID, uint16 skillLevel, bool isServer) const; // skill_get_range2
    uint8 SkillGetCastType(uint16 skillID) const; // skill_get_casttype
    int32 BattleCheckTarget(Unit const* src, Unit const* target, int32 flag) const; // battle_check_target
    bool StatusCheckSkillUse(Unit const* src, Unit const* target, uint16 skillID, int32 flag) const; // status_check_skilluse
    int32 MapForEachInArea(Unit* origin, int32 x0, int32 y0, int32 x1, int32 y1, std::function<int32(Unit*)> const& func) const; // map_foreachinarea (BL_CHAR)
    int32 MapForEachInRange(Unit* center, int32 range, std::function<int32(Unit*)> const& func) const; // map_foreachinallrange (BL_CHAR)
    int32 MapForEachInShootRange(Unit* center, int32 range, std::function<int32(Unit*)> const& func) const; // map_foreachinshootrange: not behind a wall
    bool IsCellShootPath(uint32 mapID, int32 x0, int32 y0, int32 x1, int32 y1) const; // skill_wall_check: no wall between two cells
    int32 MapForEachInDir(Unit* origin, int32 x0, int32 y0, int32 x1, int32 y1, int32 range, int32 length, int32 offset,
        std::function<int32(Unit*)> const& func) const; // map_foreachindir (BL_CHAR): a path of cells from x0,y0 toward x1,y1
    int32 SkillAreaSub(Unit* bl, Unit* src, uint16 skillID, uint16 skillLevel, uint64 tick, int32 flag, ROWOWSkillAreaFunc func); // skill_area_sub
    int32 PartyForEachSameMap(Player* sd, int32 range, std::function<int32(Unit*)> const& func) const; // party_foreachsamemap (ROWOW_Skills.cpp)

    // RO parties (ROWOW_Party.cpp)
    void LoadPartyData();
    uint8 GetPartyItemShare(Group const* group) const; // ROWOW_PARTY_ITEM_*, from the group's loot method
    bool IsPartyExpShared(Group const* group); // Even Share: always, while the members online to the party are within party_share_level
    void UpdateParty(Player* player, uint32 diff); // From the player's update: the party's table follows its group, level and job
    void PartyRemoveMember(Player* player); // Offline to the party: out of the RO world or the game
    void PartyDisband(Group const* group); // party_broken
    bool PartySkillCheckJob(Player const* sd, uint16 jobID); // party_check_state: a member online anywhere of the job
    void PartyExpShare(Group* group, Creature* src, uint64 baseExp, uint64 jobExp); // party_exp_share
    bool PartyShareLoot(Player* sd, Group* group, ROWOWDropItem const& item, ObjectGuid const& firstCharID); // party_share_loot

    // RO taming pets (ROWOW_Pet.cpp)
    void LoadPetData();
    void LoadPetNextID(); // MW-DEV4 ROWOW (b), FARM-LIST 14, PLAN-ROWOW-TAKEOVER Rev 1: LoadPetData's MAX(PetID) read, in OnStartup
    void RegisterPetCommands(); // pet, bpet, makepet, getpetinfo and petloot
    ROWOWPetData* GetPet(Player const* player) const; // sd->pd
    void LoadIdentityPet(Player* player, ROWOWIdentity& identity);
    void SaveIdentityPet(Player* player, ROWOWIdentity& identity, CharacterDatabaseTransaction trans) const;
    void UpdatePet(Player* sd, uint32 diff); // pet_hungry and pet_ai_hard, from its master's update
    void PetArrive(Player* sd); // Its master arrived on a map
    void PetLeaveMap(Player* sd); // unit_remove_map: its master leaves the map or the game
    void ClifSendPetStatus(Player* sd); // clif_send_petstatus
    void ClifSendEgg(Player* sd); // clif_sendegg
    void PetSelectEgg(Player* sd, ObjectGuid::LowType itemGUID); // pet_select_egg
    bool PetReturnEgg(Player* sd); // pet_return_egg
    void PetCatchProcessStart(Player* sd, uint32 itemID, uint8 flag); // pet_catch_process_start
    int32 PetCatchRate(Player const* sd, ROWOWPetDB const& pet, Creature const* md) const; // pet_catch_process_end's pet_catch_rate
    void PetMenu(Player* sd, int32 menuNum); // pet_menu
    bool PetEquipItem(Player* sd, Item* item); // pet_equipitem
    void PetChangeName(Player* sd, std::string const& name); // pet_change_name
    void PetOwnerDead(Player* sd); // pc_dead's pet part
    void PetOwnerLevelUp(Player* sd);
    void PetLoot(Player* sd, int32 max); // petloot

    // RO homunculi and mercenaries: what they share (ROWOW_Follower.cpp)
    void LoadFollowerData();
    void RegisterFollowerCommands(); // The script commands of homunculi and mercenaries
    bool IsROFollower(Unit const* unit) const; // A homunculus's or mercenary's creature
    int32 GetFollowerType(Unit const* unit) const; // ROWOW_BL_HOM, ROWOW_BL_MER or 0
    Player* GetFollowerMaster(Unit const* unit) const; // Its master, while on its map
    ROWOWFollower* GetFollower(Unit const* unit) const; // What its master keeps of a homunculus's or mercenary's creature
    ROWOWFollower* GetFollower(Player* sd, int32 followerType) const;
    Creature* GetFollowerCreature(Player* sd, ROWOWFollower const& fd) const;
    void LoadIdentityFollowers(Player* player, ROWOWIdentity& identity);
    void SaveIdentityFollowers(Player* player, ROWOWIdentity& identity, CharacterDatabaseTransaction trans);
    void UpdateFollowers(Player* sd, uint32 diff); // Its AI, regen, hunger and contract, from its master's update
    void FollowerDeletePending(Player* sd, ROWOWIdentity& identity);
    void FollowerArrive(Player* sd); // Its master arrived on a map
    void FollowerLeaveMap(Player* sd, bool isChangeMap); // unit_remove_map: its master leaves the map or the game
    void FollowerMasterWarp(Player* sd, float x, float y, float z, float orientation); // pc_setpos on the same map
    void FollowerMasterDead(Player* sd); // pc_dead
    void FollowerDead(Creature* md); // hom_dead, mercenary_dead
    void FollowerOrderFollow(Player* sd, int32 followerType); // FOLLOW_CMD
    void FollowerOrderHold(Player* sd, int32 followerType); // HOLD_CMD
    void FollowerOrderAttack(Player* sd, int32 followerType, Unit* target); // ATTACK_OBJECT_CMD
    void FollowerOrderMove(Player* sd, int32 followerType, float x, float y, float z); // MOVE_CMD, or the ground skill picked for that spot
    void FollowerOrderSkill(Player* sd, int32 followerType, uint16 skillID, uint16 skillLevel, Unit* target); // SKILL_OBJECT_CMD, or a ground skill that waits for its spot
    void FollowerGiveStatusStart(Unit* bl, uint16 skillID); // skill_blockhomun_start, skill_blockmerc_start
    bool FollowerSkillCheckCondition(Unit* bl, uint16 skillID, uint16 skillLevel, int32 type); // skill_check_condition_mercenary
    void FollowerSetSkillBlock(Unit* bl, uint16 skillID, uint16 skillLevel); // The skill's own delay (homunculus) or cooldown (mercenary) at its cast end
    void FollowerClearSkill(Unit* bl); // The cast it was told to make is over
    void FollowerSendGroundOrder(Player* sd, int32 followerType); // The ground cursor, for FollowerOrderMove
    void FollowerRefreshStatus(Player* sd, ROWOWFollower& fd); // status_calc_bl_ with the base status new
    void StatusCalcBLFollower(Creature* md, ROWOWMobStatus* mobStatus); // status_calc_bl_ of what its statuses change on the creature
    std::string GetFollowerStatusDump(Player* sd, int32 followerType); // The format of the oracle's @oraclehomstatus
    int32 GetFollowerDamageLogFlag(Unit const* attacker) const; // mob_log_damage's flag
    // MW-DEV4 RO-QUEUE 21a (Nathan O-119; 21a-PLAN): the homunculus is a module guardian of summon properties 6991 (E:\MW\SHARED.md section 11 "Module
    // guardians"), so the stock pet frame and bar show and command it.  FollowerAI stays its only brain; its core react state stays passive
    void RegisterHomunculusGuardian(); // OnAfterConfigLoad(reload = false), the module on: MWModuleGuardians::Register(6991, world 1, keep on owner death, no owner combat, listed)
    bool HomPetCommand(Player* sd, Unit* pet, uint8 flag, uint32 actionOrSpell, ObjectGuid target); // OnPlayerBeforePetCommand for a world 1 guardian (always true)
    void HomOnCoreDespawn(Creature* md); // Its creature's OnDespawn with the tag still on: the core removed it (Lane Core C-1: never the Player)
    uint8 HomGetStance(ROWOWHomunData const& hd) const; // The bar's stance, the class's temperament until one is picked
    void HomSyncCommandState(Player* sd, ROWOWFollower& fd, Creature* md, bool isSend); // The bar's Follow/Stay highlight from its AI state
    void FollowerOrderReturn(Player* sd, int32 followerType); // The pet bar's Follow: back to its master, then its own mind (not the standby toggle)
    void FollowerOrderStop(Player* sd, int32 followerType); // The pet bar's Stop Attack: its target dropped

    // RO homunculi (ROWOW_Homunculus.cpp)
    ROWOWHomunData* GetHomunculus(Player const* player) const; // sd->hd
    static bool HomIsActive(ROWOWHomunData const* hd); // hom_is_active, with the creature's HP kept in step by its master's update
    bool HomCall(Player* sd); // hom_call
    bool HomVaporize(Player* sd, int32 flag); // hom_vaporize
    int32 HomRessurect(Player* sd, uint8 per, int32 x, int32 y); // hom_ressurect
    void HomGainExp(Player* sd, ROWOWHomunData& hd, uint64 exp); // hom_gainexp
    bool HomLevelUp(Player* sd, ROWOWHomunData& hd); // hom_levelup
    bool HomEvolution(Player* sd, ROWOWHomunData& hd); // hom_evolution
    bool HomShuffle(Player* sd, ROWOWHomunData& hd); // hom_shuffle
    void HomMenu(Player* sd, int32 type); // hom_menu
    bool HomFood(Player* sd, ROWOWHomunData& hd); // hom_food
    void HomSkillUp(Player* sd, ROWOWHomunData& hd, uint16 skillID); // hom_skillup
    void HomChangeName(Player* sd, std::string const& name); // hom_change_name
    int16 HomCheckSkill(Unit const* hd, uint16 skillID) const; // hom_checkskill: 0 when bl isn't a homunculus
    uint8 HomGetIntimacyGrade(ROWOWHomunData const& hd) const; // hom_get_intimacy_grade
    uint32 HomIntimacyGrade2Intimacy(uint8 grade) const; // hom_intimacy_grade2intimacy
    uint32 HomDecreaseIntimacy(ROWOWHomunData& hd, uint32 value); // hom_decrease_intimacy
    uint32 HomIncreaseIntimacy(ROWOWHomunData& hd, uint32 value); // hom_increase_intimacy
    void HomSetMaxLevels(Player* sd, int32 level); // For tests: levels it up to level
    bool HomGMSetClass(Player* sd, uint32 classID); // For tests: a new homunculus of the class
    void HomGMRefresh(Player* sd, ROWOWHomunData& hd); // For tests: its status again from what was set on it
    ROWOWHomunculusDB const* GetHomunculusDBForTest(uint32 classID) const { return GetHomunculusDB(classID); }
    void ClifHomInfo(Player* sd); // clif_hominfo and the rest of its window, for the RO_Identity addon; and ROWOWHOMSTATUS in the form (MW-DEV4 homline)
    void ClifHomStatusNone(Player* sd); // MW-DEV4 homline: "ROWOWHOMSTATUS\t0" (no homunculus), in the form only

    // RO mercenaries (ROWOW_Mercenary.cpp)
    ROWOWMercData* GetMercenary(Player const* player) const; // sd->md
    bool MercenaryCreate(Player* sd, uint32 classID, uint32 lifeTime); // mercenary_create
    void MercenaryDelete(Player* sd, int32 reply); // mercenary_delete
    void MercenaryKills(Player* sd); // mercenary_kills
    int32 MercenaryGetGuild(ROWOWMercData const& md) const; // mercenary_get_guild
    int32 MercenaryGetFaith(Player* sd) const; // mercenary_get_faith
    void MercenarySetFaith(Player* sd, int32 value); // mercenary_set_faith
    int32 MercenaryGetCalls(Player* sd) const; // mercenary_get_calls
    void MercenarySetCalls(Player* sd, int32 value); // mercenary_set_calls
    uint16 MercenaryCheckSkill(Unit const* md, uint16 skillID) const; // mercenary_checkskill: 0 when bl isn't a mercenary
    void ClifMercenaryInfo(Player* sd); // clif_mercenary_info and the rest of its window, for the RO_Identity addon
    bool PCCheckWeaponType(Unit const* unit, uint32 weapons) const; // pc_check_weapontype: whether the player holds one of the weapon types
    void PCCheckAllowSkill(Player* player); // pc_checkallowskill: ends the statuses the equipment worn no longer allows
    void StatusChangeClearOnUnequip(Player* player, bool isWeapon, bool isArmor); // Something came off: the statuses that end with it
    ROWOWSkillCondition SkillGetRequirement(Player* sd, uint16 skillID, uint16 skillLevel) const; // skill_get_requirement
    bool SkillCheckConditionCastBegin(Player* sd, uint16 skillID, uint16 skillLevel); // skill_check_condition_castbegin
    bool SkillCheckConditionCastEnd(Player* sd, uint16 skillID, uint16 skillLevel); // skill_check_condition_castend
    void SkillConsumeRequirement(Player* sd, uint16 skillID, uint16 skillLevel, int16 type); // skill_consume_requirement
    int32 SkillCastFix(Unit* bl, uint16 skillID, uint16 skillLevel, bool isCastBegin = false); // skill_castfix (isCastBegin: the cast starts, Foresight counts it)
    int32 SkillCastFixSC(Unit* bl, double time, uint8 flag); // skill_castfix_sc
    int32 SkillDelayFix(Unit* bl, uint16 skillID, uint16 skillLevel) const; // skill_delayfix
    int32 SkillCastendDamageID(Unit* src, Unit* bl, uint16 skillID, uint16 skillLevel, uint64 tick, int32 flag); // skill_castend_damage_id
    int32 SkillCastendNoDamageID(Unit* src, Unit* bl, uint16 skillID, uint16 skillLevel, uint64 tick, int32 flag); // skill_castend_nodamage_id
    int32 SkillCastendPos2(Unit* src, int32 x, int32 y, uint16 skillID, uint16 skillLevel, uint64 tick, int32 flag); // skill_castend_pos2
    int32 SkillMagicReflect(Unit* src, Unit* bl, int32 type); // skill_magic_reflect: 1 regular reflection (Maya), 2 Kaite, 3 Magic Mirror
    int64 SkillAttack(int32 attackType, Unit* src, Unit* dsrc, Unit* bl, uint16 skillID, uint16 skillLevel, uint64 tick, int32 flag,
        ROWOWSkillUnit const* dsrcUnit = nullptr); // skill_attack (dsrcUnit: a ground skill's unit is the damage's source, dsrc being its caster)
    void SkillAttackBlow(Unit* src, Unit* dsrc, Unit* target, uint8 blewcount, uint16 skillID, uint16 skillLevel, int64 damage, uint64 tick, int32 flag,
        ROWOWSkillUnit const* dsrcUnit = nullptr); // skill_attack_blow
    static int32 SkillIsCombo(uint16 skillID); // skill_is_combo: 1 a combo skill, 2 one that auto-targets even with a target set, 0 none
    void SkillCombo(Unit* src, Unit* dsrc, Unit* bl, uint16 skillID, uint16 skillLevel, uint64 tick); // skill_combo: the combo window a hit opens
    bool UnitCancelCombo(Unit* bl); // unit_cancel_combo: the combo window ended (a Taekwon kick, a wrong kick tried)
    int32 SkillBlown(Unit* src, Unit* target, int32 count, int8 dir, int32 flag, ROWOWSkillUnit const* srcUnit = nullptr); // skill_blown, in RO cells (from a unit's cell)
    bool UnitMovePos(Unit* bl, int32 x, int32 y); // skill_check_unit_movepos and unit_movepos: the unit slides onto an RO cell at once
    bool UnitJumpPos(Unit* bl, int32 x, int32 y); // unit_movepos without its path check: the unit jumps onto an RO cell (Leap)
    void UnitSlideTo(Unit* bl, float x, float y, float z, float speedXY, float speedZ = 0.0f); // The quick move of a knockback, slide or jump, facing kept
    void BattleConsumeAmmo(Player* sd, uint16 skillID, uint16 skillLevel); // battle_consume_ammo: a normal attack's or skill's ammo
    int32 SkillAdditionalEffect(Unit* src, Unit* bl, uint16 skillID, uint16 skillLevel, int32 attackType, uint8 dmgLv, uint64 tick); // skill_additional_effect
    int32 SkillCounterAdditionalEffect(Unit* src, Unit* bl, uint16 skillID, uint16 skillLevel, int32 attackType, uint64 tick); // skill_counter_additional_effect
    int32 SkillCalcHeal(Unit* src, Unit* target, uint16 skillID, uint16 skillLevel, bool heal) const; // skill_calc_heal
    Unit* SkillHealTarget(Unit* src, Unit* bl, int32& heal); // SkillHeal's and SkillHealingTouch's immunity, Kaite bounce (to the healer) and Berserk
    int64 StatusHeal(Unit* bl, int64 hp, int64 sp, int32 flag, Unit* src, uint32 spellID); // status_heal, shown as the spell's heal
    void BattleDelayDamage(uint64 tick, int32 amotion, Unit* src, Unit* target, int32 attackType, uint16 skillID, uint16 skillLevel, int64 damage, uint8 dmgLv,
        int16 div, bool additionalEffects, bool isCritical); // battle_delay_damage
    void BattleDamage(Unit* src, Unit* target, int64 damage, int16 div, uint16 skillLevel, uint16 skillID, uint8 dmgLv, int32 attackType, bool additionalEffects,
        uint64 tick, bool isCritical); // battle_damage
    void ClifSkillFail(Player* sd, uint16 skillID, int32 cause, int32 btype = 0, uint32 itemID = 0) const; // clif_skill_fail: RO's message
    bool BattleCheckComa(Unit const* src, Unit const* target, int32 attackType) const; // battle_check_coma: the coma bonuses' chance
    void UnitSetAttackDelay(Unit* unit, uint64 tick, bool isCastBegin); // unit_set_attackdelay, for a normal attack or a cast's start

    // The cast as ROWOW_SkillSpellScript drives it: unit_skilluse_id2/unit_skilluse_pos2 when it starts (the cast time comes from the core's
    // cast time hook), then skill_castend_id/skill_castend_pos when it ends.  Damage taken stops it (unit_skillcastcancel)
    // isQueueableOut, when given (a player's own request), is set instead of failing when only a short after-cast delay holds the skill back
    SpellCastResult UnitSkillUse(Unit* src, Unit* target, WorldLocation const* dest, uint16 skillID, uint16 skillLevel, bool* isQueueableOut = nullptr);
    void QueueSkill(Player* player, uint32 spellID, Unit* target, WorldLocation const* dest); // Hold a request until the after-cast delay ends
    void UpdateQueuedSkill(Player* player); // Cast the held request once the after-cast delay is over (each player update)
    Unit* UnitSkillTarget(Unit* src, Unit* target, Unit* pickedTarget, uint16 skillID); // unit_skilluse_id2's target: a combo's (auto-target), Blade Stop's
    int32 UnitSkillCastTimeFix(Unit* src, Unit* target, uint16 skillID, uint16 skillLevel, int32 casttime); // unit_skilluse_id2's cast time switch (-1: instant)
    int32 UnitSkillCastTime(Unit* src, Unit* target, uint16 skillID, uint16 skillLevel); // The cast time, and the delays set at cast begin
    SpellCastResult SkillCastEndCheck(Unit* src, Unit* target, WorldLocation const* dest, uint16 skillID, uint16 skillLevel);
    void SkillCastEnd(Unit* src, Unit* target, WorldLocation const* dest, uint16 skillID, uint16 skillLevel);
    void UnitSkillCastCancel(Unit* bl, int32 type); // unit_skillcastcancel
    void UnitSkillCastReset(Unit* bl); // Its end: a cast stopped, the unit may act
    bool SkillIsNotOk(Player* sd, uint16 skillID); // skill_isNotOk: the map's rules
    void UpdateSkillCastMove(Player* player); // A walk during a cast stops it, but with Free Cast (unit_walktoxy's check), from the player's update
    void SendSkillDelayToClient(Unit* unit, uint16 skillID) const; // The after-cast delay and the skill's cooldown, on the action bars

    // Ground skill units (ROWOW_SkillUnit.cpp): the port of rAthena's skill units (skill.cpp's skill_unitsetting, skill_initunitgroup,
    // skill_initunit, skill_delunit, skill_delunitgroup, skill_unit_onplace, skill_unit_onplace_timer, skill_unit_onout, skill_unit_onleft,
    // skill_unit_effect, skill_unit_timer and skill_unit_move).  A map's unit groups live on the map; skill_unit_timer runs from the map's
    // update every 100 ms, and skill_unit_move from each RO combatant's update when its cell changes.  A unit shows on the ground as a
    // dynamic object of the skill's unit spell (each cell, or one over the group)
    std::vector<ROWOWSkillUnitLayout> SkillUnitLayouts; // skill_unit_layout: the square layouts, then the skills' own (startup)
    int32 FirewallUnitPos = 0; // firewall_unit_pos and icewall_unit_pos: their 8 layouts by direction
    int32 IcewallUnitPos = 0;
    void LoadSkillUnitData(); // skill_init_unit_layout and the units' spells (after LoadSkillData)
    ROWOWMapSkillUnits* GetMapSkillUnits(Map* map, bool isCreated) const;
    std::shared_ptr<ROWOWSkillUnitGroup> SkillID2Group(Map* map, int32 groupID) const; // skill_id2group, on the map
    ROWOWSkillUnitLayout const* SkillGetUnitLayout(uint16 skillID, uint16 skillLevel, Unit const* src, int32 x, int32 y) const; // skill_get_unit_layout
    int32 SkillGetUnitLayoutType(uint16 skillID, uint16 skillLevel) const; // skill_get_unit_layout_type
    std::shared_ptr<ROWOWSkillUnitGroup> SkillUnitSetting(Unit* src, uint16 skillID, uint16 skillLevel, int32 x, int32 y, int32 flag); // skill_unitsetting
    std::shared_ptr<ROWOWSkillUnitGroup> SkillInitUnitGroup(Unit* src, int32 count, uint16 skillID, uint16 skillLevel, uint16 unitID, int64 limit,
        int32 interval); // skill_initunitgroup
    ROWOWSkillUnit* SkillInitUnit(Unit* src, ROWOWSkillUnitGroup& group, int32 index, int32 x, int32 y, int32 val1, int32 val2, bool hidden, int32 range,
        int64 limit); // skill_initunit
    void SkillDelUnit(Map* map, ROWOWSkillUnitGroup& group, int32 index); // skill_delunit
    void SkillRemoveTrapOnCell(Unit* src, int32 x, int32 y); // A mercenary's Remove Trap: any trap on the cell goes
    void SkillDelUnitGroup(Map* map, std::shared_ptr<ROWOWSkillUnitGroup> group); // skill_delunitgroup
    void SkillClearUnitGroup(Unit* src); // skill_clear_unitgroup
    ROWOWSkillUnitGroupTickset* SkillUnitGroupTicksetSearch(Unit* bl, ROWOWSkillUnitGroup const& group, uint64 tick); // skill_unitgrouptickset_search
    int32 SkillUnitOnPlace(Map* map, ROWOWSkillUnitGroup& group, int32 index, Unit* bl, uint64 tick); // skill_unit_onplace
    int32 SkillUnitOnPlaceTimer(Map* map, ROWOWSkillUnitGroup& group, int32 index, Unit* bl, uint64 tick); // skill_unit_onplace_timer
    int32 SkillUnitOnOut(ROWOWSkillUnitGroup& group, int32 index, Unit* bl, uint64 tick); // skill_unit_onout
    int32 SkillUnitOnLeft(uint16 skillID, Unit* bl, uint64 tick); // skill_unit_onleft
    void SkillUnitEffect(Map* map, Unit* bl, ROWOWSkillUnitGroup& group, int32 index, uint64 tick, int32 flag); // skill_unit_effect
    void SkillUnitTimer(Map* map, uint32 diff); // skill_unit_timer, from the map's update
    void SkillUnitMove(Unit* bl, uint64 tick, int32 flag, int32 cellX, int32 cellY, std::vector<uint16>& skillUnitCell); // skill_unit_move, at a cell of the unit's map
    void UpdateSkillUnitMove(Unit* unit); // skill_unit_move as the unit's cell changes, from its update
    int32 BattleCheckTargetSkillUnit(ROWOWSkillUnitGroup const& group, Map* map, Unit const* target, int32 flag) const; // battle_check_target from a skill unit
    int32 SkillCheckUnitRange(Unit* bl, int32 x, int32 y, uint16 skillID, uint16 skillLevel); // skill_check_unit_range
    int32 SkillCheckUnitRange2(Unit* bl, int32 x, int32 y, uint16 skillID, uint16 skillLevel); // skill_check_unit_range2 (UF_NOFOOTSET)
    bool SkillPosMaxcountCheck(Unit* src, int32 x, int32 y, uint16 skillID, uint16 skillLevel, bool displayFailure); // skill_pos_maxcount_check
    int32 SkillCellOverlap(Map* map, ROWOWSkillUnitGroup& group, int32 index, uint16 skillID, int32& alive); // skill_cell_overlap
    int32 MapForEachSkillUnitInArea(Map* map, int32 x0, int32 y0, int32 x1, int32 y1, std::function<int32(ROWOWSkillUnitGroup&, int32)> const& func); // map_foreachinallarea (BL_SKILL)
    int32 MapForEachInCellArea(Map* map, uint32 phaseMask, int32 x0, int32 y0, int32 x1, int32 y1, std::function<int32(Unit*)> const& func) const; // map_foreachinallarea (BL_CHAR), by cells
    bool GetCellWorldPosition(uint32 mapID, int32 cellX, int32 cellY, float& xOut, float& yOut) const; // An RO cell's middle in WoW's coordinates
    void GetCellPositionBesideMaster(Player* sd, float& xOut, float& yOut, float& zOut) const; // unit_calc_pos for an arrival: 2 cells behind it on the ground near its height
    static uint8 UnitGetDir(Unit const* unit); // unit_getdir: the RO direction a unit faces

    // The cart (ROWOW_Cart.cpp): the port of rAthena's cart (pc.cpp's pc_setcart, pc_cart_additem, pc_cart_delitem, pc_putitemtocart,
    // pc_getitemfromcart, status_calc_cart_weight), the Pushcart skill's status (SC_PUSH_CART) and the cart window (ROWOWCART).  Its items
    // are kept as their templates and enchantments in mod_rowow_identity_cart, and only touched in the player's own thread
    bool PCIsCartOn(Unit const* unit) const; // pc_iscarton
    bool PCSetCart(Player* player, int32 type); // pc_setcart
    uint32 MailRebirthBelongings(Player* player); // The Valkyrie's rebirthprep: the worn equipment and cart items mailed, the falcon, Peco and cart let go of
    void StatusCalcCartWeight(Player* player, ROWOWIdentity& identity) const; // status_calc_cart_weight
    int32 PCCartAddItem(Player* player, ROWOWIdentity& identity, ROWOWCartItem const& item, int32 amount); // pc_cart_additem (e_additem_result)
    void PCCartDelItem(Player* player, ROWOWIdentity& identity, int32 slot, int32 amount); // pc_cart_delitem
    void PCPutItemToCart(Player* player, Item* item, int32 amount); // pc_putitemtocart
    bool PCGetItemFromCart(Player* player, int32 slot, int32 amount); // pc_getitemfromcart
    void SendCartToClient(Player* player, ROWOWIdentity& identity, bool isForced); // clif_cartlist and SP_CARTINFO (ROWOWCART)
    void LoadIdentityCart(Player* player, ROWOWIdentity& identity) const;
    void SaveIdentityCart(Player* player, ROWOWIdentity& identity, CharacterDatabaseTransaction trans) const;

    // Vending (ROWOW_Vending.cpp): the port of rAthena's vending.cpp: a Merchant opens a shop of its cart's items (vending_openvending),
    // others list it (vending_vendinglistreq) and buy from it (vending_purchasereq), and it closes (vending_closevending).  The buyer and
    // the vendor are on the same map; everything runs in that map's thread
    void VendingOpenVendingReq(Player* player, uint8 skillLevel); // clif_openvendingreq (ROWOWVENDREQ)
    bool VendingOpenVending(Player* player, std::string const& title, std::vector<ROWOWVendingItem> const& items); // vending_openvending
    void VendingCloseVending(Player* player); // vending_closevending
    // The buying store (ROWOW_BuyingStore.cpp)
    bool BuyingStoreSetup(Player* player, uint8 slots); // buyingstore_setup
    bool BuyingStoreCreate(Player* player, int64 zenyLimit, std::string const& title, std::vector<ROWOWBuyingStoreItem> const& items); // buyingstore_create
    void BuyingStoreClose(Player* player); // buyingstore_close
    void BuyingStoreOpen(Player* player, Player* buyer); // buyingstore_open
    void BuyingStoreTrade(Player* player, Player* buyer, uint32 buyerID, std::vector<std::pair<uint32, uint32>> const& sales); // buyingstore_trade (item template, amount)
    uint32 BuyingStoreNextID = 0; // buyingstore_nextid.  Chat commands only (the world update)
    uint32 VendingNextID = 0; // vending_nextid.  Chat commands only
    // Fame (ROWOW_Fame.cpp).  FameLists under FameMutex
    int32 GetFameType(uint16 jobID) const; // A job's ranking (class_ & MAPID_SECONDMASK), -1 for none
    void LoadFameLists(ObjectGuid::LowType skippedGUID = 0); // chrif_buildfamelist
    void UpdateFameList(int32 fameType, ObjectGuid::LowType characterGUID, int32 fame, std::string const& name);
    bool PCAddFame(Player* player, int32 count); // pc_addfame
    void PCFameRefine(Player* player, Item const* item); // The Fame point system: +10 on a weapon of its own forge
    // A failed refine (the refiners' failedrefitem, the Whitesmith's Weapon Refine): the item is kept, weaker by 1 refine level (75%) or 2 (25%),
    // never below +0, instead of rAthena's destroying it (Nathan 2026-11-15).  Its new refine level
    uint32 RefineFailed(Player* player, Item* item);
    uint8 PCFameRank(ObjectGuid::LowType characterGUID, int32 fameType) const; // pc_famerank
    bool PCIsTaekwonRanker(ROWOWIdentity const& identity) const; // pc_is_taekwon_ranker
    void ClifSubRanklist(Player* player, int32 fameType); // clif_sub_ranklist
    std::array<std::vector<ROWOWFameEntry>, ROWOW_FAME_COUNT> FameLists;
    mutable std::mutex FameMutex;
    void VendingVendingListReq(Player* player, Player* vendor); // vending_vendinglistreq (ROWOWVENDLIST)
    void VendingPurchaseReq(Player* player, Player* vendor, uint32 vendingID, std::vector<std::pair<uint16, uint32>> const& purchases); // vending_purchasereq (index, amount)

    // Warp Portal memo points and the warp point menu (ROWOW_Warp.cpp): pc_memo, clif_skill_warppoint (ROWOWWARP) and skill_castend_map
    bool PCMemo(Player* player, int32 pos); // pc_memo
    void ClifSkillWarpPoint(Player* player, uint16 skillID, uint16 skillLevel, std::vector<uint32> const& mapIDs); // clif_skill_warppoint
    void SkillCastendMap(Player* player, uint16 skillID, std::string const& mapName); // skill_castend_map
    void LoadIdentityMemo(Player* player, ROWOWIdentity& identity) const;
    void SaveIdentityMemo(Player* player, ROWOWIdentity& identity, CharacterDatabaseTransaction trans) const;

    // Stealing (pc.cpp's pc_steal_item)
    bool PCStealItem(Player* player, Unit* bl, uint16 skillLevel); // pc_steal_item

    // Making items with skills (ROWOW_Produce.cpp): skill_produce_mix with produce_db (forging, smelting, brewing, Holy Water, the Elemental
    // Converters) and its list (ROWOWPRODUCE), mending and refining weapons (skill_repairweapon, skill_weaponrefine and their lists,
    // ROWOWREPAIR and ROWOWREFINE), and a forged weapon's state.  Arrow Crafting's skill_arrow_create with its list, ROWOWARROW
    std::vector<ROWOWProduce> ProduceDB; // skill_produce_db (startup)
    void LoadProduceData(); // produce_db, after the items
    int32 SkillCanProduceMix(Player* player, uint32 nameID, int32 trigger, int32 qty); // skill_can_produce_mix: the recipe's index plus 1, 0 for none
    void ClifCookingList(Player* player, int32 trigger); // clif_cooking_list
    bool SkillProduceMix(Player* player, uint16 skillID, uint32 nameID, int32 slot1, int32 slot2, int32 slot3, int32 qty, int32 produceIndex); // skill_produce_mix
    int32 SkillProduceMixRate(Player* player, uint16 skillID, uint32 nameID, int32 sc, int32 ele); // skill_produce_mix's make_per for one try (in 10000)
    void ClifSkillProduceMixList(Player* player, int32 skillID, int32 trigger); // clif_skill_produce_mix_list (ROWOWPRODUCE; skillID -1 for an item's list)
    void ClifParseProduceMix(Player* player, uint32 nameID, uint32 slot1, uint32 slot2, uint32 slot3); // clif_parse_ProduceMix: the list's pick
    void ClifItemRepairList(Player* sd, Player* dstsd, uint16 skillLevel); // clif_item_repair_list (ROWOWREPAIR)
    void SkillRepairWeapon(Player* sd, ObjectGuid::LowType itemGUID); // skill_repairweapon: the repair list's pick
    void ClifItemRefineList(Player* sd); // clif_item_refine_list (ROWOWREFINE)
    void SkillWeaponRefine(Player* sd, ObjectGuid::LowType itemGUID); // skill_weaponrefine: the refine list's pick
    static bool GetItemForge(Item const* item, int32& starCrumbsOut, int32& elementOut); // A forged weapon's Star Crumbs and element (ROWOW_ELEMENT_*)
    void ClifArrowCreateList(Player* player); // clif_arrow_create_list
    bool SkillArrowCreate(Player* player, uint32 nameID); // skill_arrow_create

    // Autospells and autobonuses (ROWOW_AutoSpell.cpp): the items' bAutoSpell, bAutoSpellWhenHit and bAutoSpellOnSkill bonuses (the
    // autospell parts of skill_additional_effect, skill_counter_additional_effect and skill_onskillusage) and autobonus/autobonus2/
    // autobonus3 (pc_addautobonus, pc_exeautobonus, pc_endautobonus): an item's script run for a while, compiled at startup
    void SkillAutoSpellAdditionalEffect(Unit* src, Unit* bl, uint16 skillID, int32 attackType, uint64 tick); // skill_additional_effect's autospells
    void SkillAutoSpellCounterAdditionalEffect(Unit* src, Unit* bl, uint16 skillID, int32 attackType, uint64 tick); // skill_counter_additional_effect's
    void SkillOnSkillUsage(Player* player, Unit* bl, uint16 skillID, uint64 tick); // skill_onskillusage
    bool SkillAutoCast(Unit* src, Unit* target, uint16 skillID, uint16 skillLevel, uint64 tick); // An autospell's cast: the castend with no SP cost
    void PCExeAutoBonus(Player* player, ROWOWAutoBonus const& autoBonus); // pc_exeautobonus
    void UpdateAutoBonuses(Player* player); // pc_endautobonus as the bonuses run out, from the player's update
    void StatusCalcPCAutoBonuses(Player* player, ROWOWIdentity const& identity, ROWOWStatus& status) const; // The running autobonuses' scripts
    std::shared_ptr<ROWOWScript> GetAutoBonusScript(std::string const& text) const; // An autobonus's script, compiled at startup
    std::set<std::string> AutoBonusScriptTexts; // The autobonus scripts the item scripts name (script_add_autobonus), compiled once at startup
    std::unordered_map<std::string, std::shared_ptr<ROWOWScript>> AutoBonusScriptsByText;

    // Equipment breaking (skill_break_equip, and the bBreakWeaponRate/bBreakArmorRate parts of skill_additional_effect)
    int32 SkillBreakEquip(Unit* src, Unit* bl, uint32 where, int32 rate, int32 flag); // skill_break_equip (rate in 1/10000)

    // pc_setinvincibletimer and pc_delinvincibletimer: after arriving on a map or reviving, no monster or skill targets the player until it
    // runs out, it moves or it acts
    void PCSetInvincibleTimer(Player* player);
    void PCDelInvincibleTimer(Player* player);
    void UpdateInvincibleTimer(Player* player);
    bool PCIsInvincible(Unit const* unit) const;

    // Riding a Peco (pc_isriding, pc_setriding): a Knight's or Crusader's option, kept with the identity.  Its status reads it (speed, ASPD
    // with Cavalier Mastery, the spear's size modifier), as do Spear Mastery and the skills that need it (ST_RIDING, ST_PECO)
    bool PCIsRiding(Unit const* unit) const; // pc_isriding
    void PCSetRiding(Player* player, bool isRiding); // pc_setriding, with pc_setoption's status calculation

    // Devotion (the Crusader's sd->devotion and the devoted unit's SC_DEVOTION): the Crusader keeps a slot per devoted player, the devoted
    // player's status names the Crusader and the slot.  Both are on one map whenever either reads the other; a slot whose player no longer
    // names it is free (rAthena clears it from status_change_end, which here may run where the Crusader's map isn't)
    Unit* GetDevotionSource(Unit const* bl, bool isRangeChecked) const; // The devoting Crusader on the unit's map whose slot names it (and in reach), or its mercenary
    Player* GetDevotedPlayer(Player* sd, int32 slot); // The player a slot devotes the Crusader to, on its map, or null (and the slot is let go)
    int32 PCDevotionSlot(Player* sd, ObjectGuid targetGUID, int32 count); // unit_skilluse_id2's slot search: the target's own, else a free one, -1
    void PCDelDevotions(Player* sd); // pc_dead's: every devotion of the Crusader ends
    Unit* BattleCheckDevotion(Unit* bl) const; // battle_check_devotion: the Crusader who takes reflected damage (devotion_rdamage), or null
    void BattleFixDamage(Unit* src, Unit* target, int64 damage, uint16 skillID); // battle_fix_damage: the damage alone, shown on the target

    // Timer skills (skill_addtimerskill, skill_timerskill, skill_cleartimerskill): a skill's later hits, each an event on its caster that runs in
    // the caster's update (Jupitel Thunder's and Water Ball's hits, Double Casting's second bolt)
    int32 SkillAddTimerSkill(Unit* src, uint64 tick, ObjectGuid targetGUID, int32 x, int32 y, uint16 skillID, uint16 skillLevel, int32 type, int32 flag);
    void SkillTimerSkill(Unit* src, uint32 timerSkillID); // skill_timerskill
    void SkillClearTimerSkill(Unit* src); // skill_cleartimerskill

    // The Mage line's supporting systems (ROWOW_SkillSupport.cpp): Abracadabra's abra_db and its skill item, Hindsight's spell menu, the
    // Elemental Converter list, Sense's monster window, Mystical Amplification's toggle, the elemental fields, the cells Ice Wall and Land
    // Protector change, and a skill's look shown alone.  All of it runs in the caster's map thread
    std::vector<ROWOWAbraSkill> AbraSkills; // abra_db (startup)
    void LoadAbraData(); // abra_db, after LoadSkillData
    bool SkillCastAbraSkill(Unit* src, uint16 skillID, uint16 skillLevel); // Abracadabra's pick cast (a player's as its skill item, clif_item_skill)
    bool MobClassChange(Creature* md, uint32 mobID); // mob_class_change
    uint32 MobGetRandomID(std::string const& groupName, bool isDBRate) const; // mob_get_random_id (RMF_DB_RATE), by mob_summon group
    uint32 GetMobCreatureEntry(uint32 mobID) const; // The RO creature template of a monster (mob_db Id), 0 for none
    void SkillToggleMagicPower(Unit* bl, uint16 skillID); // skill_toggle_magicpower
    void ClifAutospell(Player* sd, uint16 skillLevel); // clif_autospell: Hindsight's spell menu (ROWOWAUTOSPELL)
    int32 SkillAutospell(Player* sd, uint16 skillID); // skill_autospell: the spell picked
    void ClifElementalConverterList(Player* sd); // clif_elementalconverter_list (ROWOWCONVERTER)
    void ClifSkillEstimation(Player* sd, Creature* creature); // clif_skill_estimation: Sense's monster window, as system messages
    std::shared_ptr<ROWOWSkillUnitGroup> SkillLocateElementField(Unit* bl); // skill_locate_element_field
    int32 SkillClearGroup(Unit* bl, int32 flag); // skill_clear_group
    std::shared_ptr<ROWOWSkillUnitGroup> MapFindSkillUnitOnCell(Unit* target, int32 x, int32 y, uint16 skillID, int32 flag, int32& indexOut); // map_find_skill_unit_oncell
    bool MapGetCellLandProtector(Map* map, int32 x, int32 y) const; // map_getcell(CELL_CHKLANDPROTECTOR)
    bool MapGetCellIceWall(Map* map, int32 x, int32 y) const; // map_getcell(CELL_CHKICEWALL): an Ice Wall cell can't be walked on
    void ClifSkillPosEffect(Unit* src, uint16 skillID, uint16 skillLevel, int32 x, int32 y, float z); // clif_skill_poseffect: the skill's look on a cell
    void ClifSkillNoDamage(Unit* src, Unit* target, uint16 skillID, uint16 skillLevel); // clif_skill_nodamage: the skill's look on a unit
    bool SkillCheckConditionSCRequired(Player* sd, uint16 skillID, ROWOWSkillCondition const& require); // skill_check_condition_sc_required
    int64 StatusPercentChange(Unit* src, Unit* target, int8 hpRate, int8 spRate, uint8 flag); // status_percent_change (0 heal, 1 damage, 2 damage not killing)
    void StatusSetSP(Unit* bl, uint32 sp); // status_set_sp
    void StatusKill(Unit* bl); // status_kill

    // The Acolyte line's supporting systems (ROWOW_SkillSupport.cpp): a player's Spirit Spheres (pc_addspiritball, pc_delspiritball and their
    // timers, shown by the RO_Identity addon, ROWOWSPHERES), reviving (status_revive), the partners a Priest's B.S. Sacramenti needs
    // (skill_check_pc_partner), and Basilica's cells (pc_cell_basilica, in ROWOW_SkillUnit.cpp).  All of it runs in the player's own map thread
    int32 PCGetSpiritBall(Unit const* unit) const; // sd->spiritball: a player's Spirit Spheres, 0 for a monster
    void PCAddSpiritBall(Player* sd, int64 interval, int32 max); // pc_addspiritball
    void PCDelSpiritBall(Player* sd, int32 count, int32 type); // pc_delspiritball (type 1: the client isn't told)
    void UpdateSpiritBalls(Player* sd); // pc_spiritball_timer as the spheres run out, from the player's update
    void SendSpiritBallsToClient(Player* sd); // clif_spiritball (ROWOWSPHERES)
    bool StatusRevive(Unit* bl, uint8 perHP, uint8 perSP); // status_revive (with pc_revive for a player)
    bool MapGetCellBasilica(Map* map, int32 x, int32 y) const; // map_getcell(CELL_CHKBASILICA)
    void PCCellBasilica(Player* sd); // pc_cell_basilica: SC_BASILICA while the player stands on a Basilica cell
    int32 SkillCheckPCPartner(Player* sd, uint16 skillID, uint16& skillLevel, int32 range, int32 castFlag); // skill_check_pc_partner
    void SkillExtremityFistEnd(Unit* src, Unit* target, uint16 skillLevel); // What Asura Strike leaves its user with, hit or failed

    // The Archer line's supporting systems (ROWOW_SkillSupport.cpp and ROWOW_SkillUnit.cpp): a Hunter's falcon (status.option, kept with the
    // identity), the traps' revealing, springing and the item they give back, and the songs and dances: the unit group that follows its
    // performer (skill_unit_move_unit_group), Dissonance where a song and a dance meet (skill_dance_overlap, skill_dance_switch), and the
    // ensembles' partner (skill_check_pc_partner).  All of it runs in the map thread of the units involved
    bool PCIsBardDancer(Unit const* unit) const; // (class_&MAPID_SECONDMASK) == MAPID_BARDDANCER: a Bard, Dancer, Clown or Gypsy in the form
    bool PCIsFalcon(Unit const* unit) const; // pc_isfalcon
    void PCSetFalcon(Player* player, bool isFalcon); // pc_setfalcon, with pc_setoption's EFST_FALCON message
    void SkillRevealTrapInArea(Unit* src, int32 range, int32 x, int32 y); // skill_reveal_trap_inarea
    int32 SkillTrapSplash(Map* map, Unit* bl, ROWOWSkillUnitGroup& group, int32 index, uint64 tick); // skill_trap_splash
    void SkillTrapsInSplash(Unit* src, uint16 skillID, uint16 skillLevel, int32 centerX, int32 centerY, int32 range); // A splash reaching traps: their knockback
    void SkillClaymoreSpringTraps(Map* map, ROWOWSkillUnitGroup& group, int32 centerX, int32 centerY, int32 range); // skill_trap_splash's other traps
    void ClifChangeTrapLook(Map* map, ROWOWSkillUnitGroup& group, int32 index, Unit* target); // clif_changetraplook (UNT_USED_TRAPS): the trap's spring look on what set it off
    void SkillTrapGiveBack(Unit* src, ROWOWSkillUnitGroup const& group); // The trap item a removed trap gives back (pc_additem)
    void SkillTrapRevert(Map* map, Unit* src, ROWOWSkillUnitGroup const& group, int32 x, int32 y); // The trap item an expired trap leaves on the ground (map_addflooritem)
    int32 SkillDanceOverlap(Map* map, ROWOWSkillUnitGroup& group, int32 index, uint8 flag); // skill_dance_overlap
    bool SkillDanceSwitch(ROWOWSkillUnitGroup& group, int32 index, bool revert); // skill_dance_switch
    void SkillUnitMoveUnitGroup(Map* map, std::shared_ptr<ROWOWSkillUnitGroup> group, int32 dx, int32 dy); // skill_unit_move_unit_group
    void ClifTalkieBox(Map* map, ROWOWSkillUnit const& unit, std::string const& message); // clif_talkiebox: the trap's message to those around it

    // The Merchant line's supporting systems (ROWOW_SkillSupport.cpp): the monsters an Alchemist summons (mob_once_spawn_sub with a master:
    // the plants of Summon Flora and Plant Cultivation, the Marine Sphere), whose master is their side in battle_check_target, and Ore
    // Discovery's ore.  All of it runs in the map thread of the units involved
    static uint32 const FloraSummonMobIDs[5]; // Summon Flora's plants by level (Mandragora, Hydra, Flora, Parasite, Geographer)
    Creature* MobOnceSpawnSub(Unit* src, int32 x, int32 y, uint32 mobID, uint8 ai, int64 duration, uint16 skillID = 0, uint16 skillLevel = 0); // mob_once_spawn_sub + mob_spawn, deleted after duration
    Unit const* BattleGetMaster(Unit const* bl) const; // battle_get_master: the player a summoned monster answers to (on its map), or itself
    int32 SkillCheckConditionMobMaster(Player* sd, uint16 skillID, uint32 mobClass, int32& countOut); // skill_check_condition_mob_master_sub's count
    uint32 ItemGroupRandomDropItem(std::string const& groupName) const; // itemdb_group.get_random_entry(group, 1, GROUP_ALGORITHM_DROP): a random item that passed its rate, 0 for none
    int32 PCSkillHealBonus(Unit const* unit, uint16 skillID) const; // pc_skillheal_bonus: bHealPower (by skill_add_heal_rate) and bSkillHeal
    int32 PCSkillHeal2Bonus(Unit const* unit, uint16 skillID) const; // pc_skillheal2_bonus: bHealPower2 and bSkillHeal2

    // The Thief line's supporting systems (ROWOW_SkillSupport.cpp): Plagiarism's copy (skill_isCopyable, skill_do_copy, kept in the CLONE_SKILL
    // variables), the strip skills (skill_strip_equip), Intimidate's warp (unit_warp to a random cell), Gangster's Paradise (skill_sit) and
    // Graffiti's message.  All of it runs in the map thread of the units involved
    int8 SkillIsCopyable(Player* sd, uint16 skillID) const; // skill_isCopyable: 1 Plagiarism can copy it, 0 not
    void SkillDoCopy(Unit* src, Unit* bl, uint16 skillID, uint16 skillLevel); // skill_do_copy: the skill that hit a Rogue becomes its copy
    void PCSkillPlagiarismReset(Player* sd); // pc_skill_plagiarism_reset (Plagiarism's): the copy forgotten
    bool SkillStripEquip(Unit* src, Unit* target, uint16 skillID, uint16 skillLevel); // skill_strip_equip
    bool IsUnitWarpForbidden(Unit const* bl) const; // unit_warp's map flags (noteleport, monster_noteleport)
    void UnitRemoveMap(Unit* bl); // unit_remove_map's monster part, for a warp
    bool UnitWarpRandom(Unit* bl, Position& destOut); // unit_warp(bl, -1, -1, -1, CLR_TELEPORT): to a random spot of its map (where it goes)
    bool UnitWarpNear(Unit* bl, Position const& center); // unit_warp to a free cell next to a spot of its map (map_search_freecell 1 x 1)
    void SkillSit(Player* sd, bool sitting); // skill_sit: Gangster's Paradise for the Rogues sitting together
    void UpdateSkillSit(Player* sd); // skill_sit as the player sits down or stands up, from its update
    bool MobCanTarget(Creature const* md, Unit const* target) const; // mob_ai_sub_hard's target checks: Gangster's Paradise

    // RO monster AI (ROWOW_Mob.cpp), a port of mob.cpp's: a monster's target, states and thinking.  All of it runs in the monster's map thread
    ROWOWMobData* GetMobData(Creature* md) const;
    static bool MobIsChasing(uint8 skillState); // mob_is_chasing
    void MobSetState(Creature* md, ROWOWMobData* mob, uint8 skillState) const; // mob_setstate
    void MobSpawnReset(Creature* md); // mob_spawn's reset of its state
    void MobAddSpotted(ROWOWMobData* mob, ObjectGuid const& guid) const; // mob_add_spotted
    void MobCleanSpotted(Creature* md, ROWOWMobData* mob) const; // mob_clean_spotted
    bool CheckDistanceBL(Unit const* src, Unit const* target, int32 distance) const; // check_distance_bl
    bool CheckDistanceClientBL(Unit const* src, Unit const* target, int32 distance) const; // check_distance_client_bl, a player's attack range
    bool BattleCheckRange(Unit const* src, Unit const* bl, int32 range) const; // battle_check_range, for a monster
    // MergedWorlds ro-melee-range (Nathan 2026-11-13): an attack's or skill's reach, BattleCheckRange's with a melee one (under 4 cells) 50% longer
    bool BattleCheckAttackRange(Unit const* src, Unit const* bl, int32 range) const;
    int32 GetAttackReachCells(int32 range) const; // The cells (as distance_bl counts) the reach can get to, for searching around
    bool MobCheckVisibility(Creature* md, Unit const* target, bool isCheckBlind) const; // status_check_visibility
    bool MobCanReach(Creature* md, Unit const* bl, int32 range) const; // mob_can_reach
    int32 MobLinkSearch(Creature* md, Unit* target, uint64 tick); // mob_linksearch over assist_range
    bool MobCanChangeTarget(Creature* md, ROWOWMobData* mob, Unit const* target, uint32 mode) const; // mob_can_changetarget
    bool MobRandomTarget(Creature* md, Unit*& target); // mob_randomtarget
    void MobTarget(Creature* md, Unit* bl); // mob_target
    void MobSetProvoked(Creature* md, Unit* src); // SkillProvoke's provoke_flag and mob_target
    void MobCastSensor(Creature* md, Unit* src, uint64 tick); // unit_skilluse_id2's cast sensor
    bool MobSkillUse(Creature* md, uint64 tick, int32 event, int64 damage = 0, bool isWalking = false); // mobskill_use
    void MobSkillEvent(Creature* md, Unit* src, uint64 tick, int32 flag, int64 damage); // mobskill_event
    void MobSkillDelay(Creature* md, ROWOWMobData* mob, uint64 tick); // mobskill_delay
    void MobSetDelay(Creature* md, uint64 tick, bool isCastEnd); // mob_set_delay's cast end and cast cancel, with unit_set_attackdelay's monster part
    void LoadMobSkillData(); // mob_readskilldb, mob_chat_db
    std::vector<ROWOWMobSkill> const* GetMobSkills(uint32 mobID) const; // md->db->skill, nullptr for none
    ROWOWMobSkill const* GetMobSkillInUse(Unit const* src) const; // The row md->skill_idx names, nullptr for none
    uint32 MobRandomClass(int32 const* value) const; // mob_random_class
    bool MobChatDisplayMessage(Creature* md, uint16 msgID); // mob_chat_display_message
    std::vector<std::string> GetMobSkillsWithoutImpl(uint32& skillCountOut) const; // The skills of the mob skill table with no skill class, by name
    bool WriteMobSkillDump(std::string const& filePath) const; // Every skill row, as the oracle's @oraclemobskills writes them
    void SetMobSkillTrace(bool isOn); // GM `.ro mobtrace`: counts each skill row monsters use
    bool WriteMobSkillTrace(std::string const& filePath) const; // The counts, per mob, state, skill and condition
    uint32 MobCountSlave(Creature* md); // mob_countslave
    void MobSummonSlave(Creature* md2, int32 const* value, int32 amount, uint16 skillID); // mob_summonslave
    void MobWarpSlave(Creature* md, int32 range); // mob_warpslave
    void MobDeleteSlave(Creature* md); // mob_deleteslave
    Unit* MobGetMaster(Creature const* md) const; // map_id2bl(md->master_id): a slave's monster master or a summon's player
    Player* MobGetMVPPlayer(Creature* md); // mob_data::get_mvp_player
    void MobDead(Creature* md, Unit* killer); // mob_dead's rewards and slaves, at a death or before a revive
    void MobDeadMVP(Creature* md, Player* mvpSD, int32 count, ROWOWLootPriority const& priority, bool isNoRewards); // mob_dead's MVP reward
    int32 MobDeadAttackerCount(Creature* md); // mob_dead's count: the logged attackers on its map
    bool MobBeforeDeath(Creature* md, Unit* src, uint32& damage); // status_damage about to kill a monster: its dead skills, and Kaizel and NPC_REBIRTH's revive
    void MobRevive(Creature* md, int32 perHP); // status_revive and mob_revive

    // The items on the ground and monster drops (ROWOW_FloorItem.cpp), a port of map.cpp's, mob.cpp's and pc.cpp's.  A map's items are touched only in its
    // thread; the tables are written at startup
    void LoadFloorItemData();
    int32 MobDropAdjust(int32 baseRate, int32 rateAdjust, int32 rateMin, int32 rateMax) const; // mob_drop_adjust
    int32 MobGetDropRate(Unit const* src, int32 baseRate, int32 factor) const; // mob_getdroprate
    void PCGetAddDrops(Player* sd, std::vector<ROWOWAddDrop>& addDropsOut) const; // sd->add_drop, by pc_bonus_item_drop's rules
    bool PCGetZenyBonus(Player* sd, int32 mobLevel, int32& zenyOut) const; // mob_dead's get_zeny_num
    void MobRollDrops(uint32 mobID, int32 mobLevel, uint8 race, uint8 mobClass, Unit* src, Player* sd, Player* firstSD, std::vector<ROWOWDropItem>& itemsOut); // mob_dead's rolls
    void MobDeadLootPriority(Creature* md, Unit* src, ROWOWLootPriority& priority) const; // mob_dead's first_sd, second_sd and third_sd
    void MobDeadDrops(Creature* md, Unit* src, ROWOWLootPriority const& priority, bool isNoDrops); // mob_dead's drops, and what it looted, on the ground
    bool MobDropAutoloot(ROWOWLootPriority const& priority, ROWOWDropItem const& item); // mob_item_drop's autoloot: true when it went into the bags
    ROWOWFloorItem const* MapFindFloorItem(Map* map, ObjectGuid const& guid) const; // map_id2bl for a floor item
    bool MapCellFree(Map* map, ROWOWMapGrid const& mapGrid, int32 x, int32 y, bool isCountingUnits) const; // map_cell_free
    bool MapSearchFreeCellDist(Map* map, ROWOWMapGrid const& mapGrid, int32& x, int32& y, int32 distMin, int32 distMax, bool isCountingUnits) const; // map_search_freecell_dist
    ObjectGuid MapAddFloorItem(Map* map, ROWOWDropItem const& item, int32 x, int32 y, ObjectGuid const& firstCharID, ObjectGuid const& secondCharID, ObjectGuid const& thirdCharID,
        int32 flags, int8 dir, bool isCountingUnits); // map_addflooritem
    void MapClearFloorItem(Map* map, ObjectGuid const& guid); // map_clearflooritem
    void ClearFloorItemRow(Map* map, ObjectGuid const& guid);
    void MapFloorItemTimer(Map* map); // map_clearflooritem_timer, from the map's update
    void OnGroundItemRemoved(GameObject* go); // The gameobject of a floor item left the world
    bool IsGroundItem(GameObject const* go) const; // A gameobject of a floor item
    bool PCAddItem(Player* player, uint32 itemTemplateID, uint32 amount, bool isIdentified, Item** itemOut = nullptr); // pc_additem: all of it into the bags, or false
    bool PCCantAct(Player* sd) const; // pc_cant_act
    bool CanStoreROItem(Player* player, uint32 itemTemplateID, uint32 amount, ObjectGuid::LowType creatorGUID) const; // pc_checkadditem, its maker's stacks apart
    bool CanStoreROItems(Player* player, std::vector<ROWOWStoreItem> const& items) const; // ... over a whole purchase, pc_inventoryblank's count
    Item* StoreROItem(Player* player, uint32 itemTemplateID, uint32 amount, std::array<uint32, ROWOW_ITEM_ENCHANTMENT_SLOT_COUNT> const* enchantments,
        ObjectGuid::LowType creatorGUID); // pc_additem of an item with its enchantments and maker
    bool PCTakeItem(Player* sd, ObjectGuid const& guid, bool isGreed); // pc_takeitem
    void ClifParseTakeItem(Player* sd, GameObject* go); // clif_parse_TakeItem
    void SkillGreed(Player* sd); // skill_greed around a player
    void PCDropItemAtFeet(Player* player, uint32 itemTemplateID, uint32 amount, bool isIdentified); // map_addflooritem at the feet, with no owner
    ROWOWFloorItem const* MobLootSearch(Creature* md, ROWOWMobData* mob, int32 range); // mob_ai_sub_hard_lootsearch over the shooting range
    bool MobAISubHardLoot(Creature* md, ROWOWMobData* mob, ROWOWFloorItem const* fitem, uint32 mode, bool canMove, uint64 tick); // mob_ai_sub_hard with a floor item as its target
    void WriteFloorItemList(ChatHandler* handler, Map* map) const; // `.ro flooritems`
    uint32 MapFloorItemFill(Player* player, uint32 count, int32 range); // `.ro floorfill`
    bool WriteMobDropDump(std::string const& filePath) const; // Each monster's drops, as the oracle's @oraclemobdrops writes them
    bool WriteMobDropSample(Player* player, uint32 mobID, uint32 kills, std::string const& filePath); // A sample of a monster's drops, as the oracle's @oracledropsample writes it
    std::unordered_map<uint32, ROWOWGroundItem> GroundItemsByItemTemplateID; // Written at startup, read only after
    uint32 GroundItemEntryLow = 0;
    uint32 GroundItemEntryHigh = 0;
    std::unordered_map<uint32, std::vector<ROWOWMobDrop>> MobDropsByMobID; // md->db->dropitem.  Written at startup, read only after
    std::unordered_map<uint32, std::vector<ROWOWMobDrop>> MobMvpDropsByMobID; // md->db->mvpitem
    std::unordered_map<uint32, std::vector<ROWOWMobDrop>> MobCompanionDropsByMobID; // The companion carriers, which are no RO drops
    bool MobAISubHardSlaveMob(Creature* md, ROWOWMobData* mob, uint64 tick); // mob_ai_sub_hard_slavemob
    void MobForEachEnemyInRange(Creature* md, int32 range, std::function<void(Unit*)> const& func); // map_foreachinallrange over DEFAULT_ENEMY_TYPE
    void MobAISubHardActiveSearch(Creature* md, ROWOWMobData* mob, Unit* bl, Unit*& target, uint32 mode, int32 range2, int32 range3) const; // mob_ai_sub_hard_activesearch
    void MobAISubHardChangeChase(Creature* md, ROWOWMobData* mob, Unit* bl, Unit*& target, int32 attackRange) const; // mob_ai_sub_hard_changechase
    void MobUnlockTarget(Creature* md, uint64 tick); // mob_unlocktarget
    bool MobRandomWalk(Creature* md, uint64 tick); // mob_randomwalk
    bool MobAISubHard(Creature* md, uint64 tick); // mob_ai_sub_hard
    void MobAISubLazy(Creature* md, ROWOWMobData* mob, uint64 tick); // mob_ai_sub_lazy
    bool MobIsNearPC(Creature* md, ROWOWMobData* mob) const; // mob_ai_sub_foreachclient
    void MobSetAttackedID(Creature* md, Unit* src, uint64 tick, bool isNormAttacked); // mob_set_attacked_id
    int64 BattleCalcWalkDelay(Unit const* bl, int64 damage, int16 div) const; // battle_calc_walkdelay
    void PCDamageFlinch(Unit* target, int64 damage, int16 div, uint64 tick); // A player's hit flinch: rooted for its damage motion unless it endures
    void MobBattleAttacked(Unit* src, Unit* target, int64 damage, int16 div, uint64 tick, int32 amotion, bool isNormAttacked, int32 attackType, uint16 skillID); // battle_damage's monster events
    void MobReleaseCombat(Creature* md, ROWOWMobData* mob); // Leaves WoW's combat state, RO having none
    void MobSyncVictim(Creature* md, ROWOWMobData* mob); // The WoW victim follows the RO target
    void MobUpdate(Creature* md, uint32 diff); // The monster's update (mob_ai_hard, mob_ai_lazy)

    // Respawn (ROWOW_Mob.cpp): mob_setdelayspawn's time and mob_spawn's placement, on the core's death and respawn
    void LoadMobSpawnData();

    // MW-DEV4 chunk 37-E6 (ROWOW_Experience.cpp; research 37, 37E6-PLAN 2.3-2.8): the Ragnarok Secondary's share.  Lane RO feed50: Midgard's baseline
    // (BuildMidgardBaseline, GetMidgardBaseline) is removed with the core's conversion (MWExperience::RebuildWorld, BuildExperienceBaseline)
    // The core's credit of a Ragnarok Secondary (MWClassWorldHandler::CreditClassExperience): base and job, each the flat SecondaryShare percent (50)
    // of the Ragnarok Primary's award (feed50), rounded and uncapped.  Caps each to
    // MW.Experience.MaxLevelsPerAward of its own bar (and base to 0 at the max base level, job at the max job level: D1944), then credits the
    // identity the Secondary's class link names: the identity in use out of the form (GainIdentityExpOutOfForm), the body's lent part (GainLentExp),
    // or one not in memory by the E6 rule (async relative SQL).  HELD drops it.  Prints the Secondary's line.  Returns the base taken.  The award's
    // thread (the map thread for a kill); no database read
    uint64 CreditClassExperience(Player* player, uint8 slot, uint16 classID, uint64 baseExp, uint64 jobExp, uint8 source);
    // The identity in use, out of the form (a Ragnarok Secondary beside a Primary of another game, on an astral map): the max level's caps, its exp in
    // memory, its level-ups with the quiet tail (no heal, angel, effect or pet; never PLAYER_XP), the status (R7a's gate), the Progression row.  It
    // is saved with the character.  Writes what it took into baseExp and jobExp
    void GainIdentityExpOutOfForm(Player* player, ROWOWIdentity& identity, uint64& baseExp, uint64& jobExp);
    // The half-level cap (MW.Experience.MaxLevelsPerAward) and the max level's zero, from a job and levels (an identity's or its summary's)
    void CapClassShare(uint16 jobID, uint32 baseLevel, uint32 jobLevel, uint64& baseExp, uint64& jobExp) const;
    void SendClassShareLine(Player* player, uint16 jobID, uint64 baseExp, uint64 jobExp);
    std::unordered_map<uint32, std::vector<ROWOWMobSkill>> MobSkillsByMobID; // Written at startup, read only after
    std::unordered_map<uint32, ROWOWMobChat> MobChatsByID; // Written at startup, read only after
    bool IsMobSkillTraceOn = false; // Set on the world thread, with the maps idle
    std::map<std::string, uint32> MobSkillTraceCounts; // By MobSkillTraceMutex: every map thread writes it while the trace is on
    mutable std::mutex MobSkillTraceMutex;
    ROWOWCreatureSpawn const* GetCreatureSpawn(Creature const* md) const; // Null for a monster of no spawn line
    int64 MobSpawnTimeOf(Creature const* md, ROWOWMobSpawnLine const& line) const; // mob_setdelayspawn's time
    void MobSetDelaySpawn(Creature* md); // mob_setdelayspawn, at death
    void UpdateMobCorpse(Creature* md); // A dead monster's body going, from its update
    // map_search_freecell, flag 1.  With a part of a stitched map, the part is the map: its cells only, its edges
    bool MapSearchFreeCellOfSpawn(ROWOWMapGrid const& mapGrid, Map* map, int32 baseX, int32 baseY, int32 rx, int32 ry, int32 tries, int32& xOut, int32& yOut,
        ROWOWMapPart const* part = nullptr) const;
    bool MobSpawn(Creature* md); // mob_spawn's placement: false holds the respawn
    bool MobCanRespawn(Creature* md); // CreatureAI::CanRespawn
    bool WriteMobDump(std::string const& filePath) const; // Each monster's modes and ranges and each spawn line, as the oracle's @oraclemobs writes them

    // Walking and attacking (ROWOW_Movement.cpp), a port of unit.cpp's for monsters, and path.cpp's path search on the map's cells
    bool MapGetCellNoPass(Map* map, ROWOWMapGrid const& mapGrid, int32 x, int32 y) const; // map_getcell(CELL_CHKNOPASS)
    bool PathSearchLong(ROWOWMapGrid const& mapGrid, int32 x0, int32 y0, int32 x1, int32 y1) const; // path_search_long(CELL_CHKWALL)
    bool PathSearch(std::vector<uint8>& pathOut, Map* map, ROWOWMapGrid const& mapGrid, int32 x0, int32 y0, int32 x1, int32 y1, uint8 cell) const; // path_search (A*), directions in pathOut
    // MergedWorlds ro-approach (Nathan 2026-11-15): the client's Walk Into Range asks (.ro approachpath) for RO's path from the player to beside a
    // target, as RO's client walks to what it's told to hit, rather than a straight line into the walls between.  path_search's A* on the cells,
    // but with a player's limits (no step up a ledge higher than a player climbs) and further (40 cells round the box the two span).  The path's
    // corners as WoW X,Y (cell centers), its straight stretches merged where a player can walk the line; the last is the cell beside the target.
    // False when there's no such path
    bool GetApproachPath(Player* player, Unit const* target, std::vector<std::pair<float, float>>& cornersOut) const;
    bool IsMobMovementBlocked(Creature* md, bool isIgnoreDisableMove = false) const; // Movement the core controls, or that's impossible right now
    bool UnitCanMove(Creature* md, ROWOWMobData const* mob, uint64 tick) const; // unit_can_move
    bool UnitCanReachBL(Creature* md, Unit const* tbl, int32 range, int32& xOut, int32& yOut) const; // unit_can_reach_bl
    static bool MobIsAstralUnreachable(ROWOWMobData* mob, ObjectGuid const& guid, uint64 tick); // Its astral twin back-off on the target (expired ones go)
    bool UnitCanReachCell(Creature* md, int32 x1, int32 y1, int32 range) const; // unit_can_reach_bl for a floor item, which stands on its cell
    bool UnitWalkToCell(Creature* md, ROWOWMobData* mob, int32 x, int32 y); // unit_walktobl with range 0, for a floor item
    uint32 UnitWalkPathPos(Creature* md, ROWOWMobData const* mob, uint64 tick) const; // walkpath.path_pos
    bool UnitWalkPath(Creature* md, ROWOWMobData* mob, std::vector<uint8> const& path, int32 x0, int32 y0, bool isRun); // Starts walking a path
    uint32 UnitEscape(Creature* md, Unit* target, int32 dist, uint8 flag); // unit_escape: the walk's time, 0 for no walk
    Unit* BattleGetTargeted(Unit* target) const; // battle_gettargeted: one of those aiming at it
    bool UnitWalkToXY(Creature* md, int32 x, int32 y); // unit_walktoxy
    bool UnitCalcPos(Map* map, int32 x0, int32 y0, int32 tx, int32 ty, uint8 dir, int32& xOut, int32& yOut) const; // unit_calc_pos: a cell beside the master for a pet, homunculus or mercenary at x0, y0
    bool UnitWalkToBL(Creature* md, ROWOWMobData* mob, Unit* tbl, int32 range, bool isAttackContinue); // unit_walktobl
    bool UnitUpdateChase(Creature* md, ROWOWMobData* mob, uint64 tick); // unit_update_chase
    void UnitStopWalking(Creature* md); // unit_stop_walking, leaving movement the core controls alone
    void UnitStopWalkingSoon(Creature* md, uint64 tick); // unit_stop_walking_soon: after 0.5 to 1.5 more cells
    void UnitSetWalkDelay(Creature* md, ROWOWMobData* mob, uint64 tick, int64 delay); // unit_set_walkdelay, for damage
    bool UnitAttack(Creature* md, ROWOWMobData* mob, Unit* target); // unit_attack: false when the walking may go on
    void UnitUnattackable(Creature* md, ROWOWMobData* mob, uint64 tick); // unit_unattackable
    void UnitAttackTimerSub(Creature* md, ROWOWMobData* mob, uint64 tick); // unit_attack_timer_sub
    void ClifGraffiti(Map* map, ROWOWSkillUnitGroup& group); // clif_graffiti: Graffiti's message to the players it comes into view of
    void ClifGraffitiClear(ROWOWSkillUnitGroup& group); // The Graffiti gone: its message off the ground of the players that see it
    void ClifGospelInfo(Unit* bl, int32 type); // clif_gospel_info (ZC_SKILLMSG): Battle Chant's message to a player it blesses

    // The expanded jobs' supporting systems (ROWOW_SkillSupport.cpp): a Taekwon's running (unit_run), its mission and rests, the Star
    // Gladiator's places and hatreds (character variables, the place confirmed through the RO_Identity addon's ROWOWFEEL menu), the Soul
    // Linker's spirits (the linked jobs' spirit skills, pc_calc_skilltree's), the Super Novice's angel, and party_skill_check.  All of it runs in
    // the map thread of the units involved
    int32 MapCountOnCell(Unit* origin, int32 x, int32 y) const; // map_count_oncell (BL_PC | BL_NPC | BL_MOB): the RO combatants on a cell
    bool MapSearchFreeCell(Unit* center, int32 range, int32& xOut, int32& yOut) const; // map_search_freecell: a random walkable cell around a unit
    bool UnitRun(Unit* bl); // unit_run: a running unit (SC_RUN) moves on the way it runs, or bounces off what stops it (false)
    void UnitRunHit(Unit* bl); // unit_run_hit: the run ends against something, knocked back a cell or more
    void UpdateUnitRun(Unit* bl); // unit_walktoxy_timer's "keep trying to run", from the unit's update once a run's move ended
    void StatusSetHP(Unit* bl, uint32 hp); // status_set_hp
    uint32 PCGetFeelMap(ROWOWIdentity const& identity, int32 pos) const; // feel_map: the RO map of the sun, moon or star (0 none)
    int32 PCGetHateMob(ROWOWIdentity const& identity, int32 pos) const; // hate_mob: the monster (or job) hated, -1 none
    bool PCSetHateMob(Player* sd, int32 pos, Unit* bl); // pc_set_hate_mob
    void ClifFeelReq(Player* sd, uint16 skillLevel); // clif_feel_req: the RO_Identity addon asks to confirm the place (ROWOWFEEL)
    void ClifParseFeelSaveOk(Player* sd); // clif_parse_FeelSaveOk: the place confirmed (.ro feel)
    void ClifFeelInfo(Player* sd, int32 pos, int32 type) const; // clif_feel_info (type 1: registered now, 0: shown)
    void ClifHateInfo(Player* sd, int32 pos, int32 hateClass, int32 type) const; // clif_hate_info
    void ClifMissionInfo(Player* sd, uint32 mobID, int32 progress) const; // clif_mission_info
    void PCResetFeel(Player* sd); // pc_resetfeel
    void PCResetHate(Player* sd); // pc_resethate
    bool SGIsDay(int32 pos) const; // sg_info's day_func: is_day_of_sun, is_day_of_moon, is_day_of_star (or allow_skill_without_day)
    void PCSetDieCounter(Player* sd, int64 value); // pc_setparam(SP_PCDIECOUNTER): a Super Novice that never died keeps its +10 stats
    void MobDeadSGTaekwon(Creature* md, Player* sd, int32& bonus); // mob_dead's Star Gladiator's blessing (more exp) and the Taekwon mission's kill count
    void PartySkillCheck(Player* sd, uint16 skillID, uint16 skillLevel); // party_skill_check: Star Gladiator's Friend on a party member's combo
    bool StatusDamageRevive(Unit* bl); // status_damage's Kaizel and pc_dead's Super Novice angel: up again in place of dying
    void PCSuperNoviceCall(Player* sd, std::string const& message); // The Guardian Angel prayer's lines (clif_parse_NoviceExplosionSpirits)
    void PCLevelUpAngel(Player* sd); // pc_checkbaselevelup's Super Novice and Taekwon angels: their buffs at each base level
    void SkillTaekwonRest(Player* sd, bool sitting); // skill_sit's flag 2: Taekwons sitting together rest (state.rest)

    // Merchant prices (pc_modifybuyvalue, pc_modifysellvalue)
    int32 PCModifyBuyValue(Player const* player, int32 origValue) const;
    int32 PCModifySellValue(Player const* player, int32 origValue) const;

    // The skill bonuses of worn items (pc_skillatk_bonus, pc_skillheal_bonus...), kept as deferred bonuses by name (bSkillAtk,...)
    int32 GetDeferredBonus(Unit const* unit, char const* type) const; // The sum of a one-value bonus (bDelayRate), 0 for a monster
    int32 GetDeferredBonus2(Unit const* unit, char const* type, int64 key) const; // The sum of a bonus2's value for one key (a skill, a race...)
    bool HasDeferredBonusKey(Unit const* unit, char const* type, int64 key) const; // Whether a bonus names the key (bIgnoreMdefRace,RC_Demon)

    // RO status changes (ROWOW_StatusChange.cpp): the port of rAthena's status changes (status.cpp): status_change_start with its
    // resistances, status_change_end, status_change_timer, the states that stop a unit (through WoW's root, silence and pacify), and the
    // client's icons (a marker aura per status).  A unit's statuses live on the unit and are only touched in its map's thread
    void LoadStatusChangeData();
    ROWOWStatusChangeDB const* GetStatusChangeDB(int32 type) const; // status_db.find
    uint16 StatusDBGetSkill(int32 type) const; // status_db.getSkill: the skill whose durations a status takes
    ROWOWStatusChange* GetStatusChange(Unit* unit) const; // status_get_sc, null when the unit has none
    ROWOWStatusChange const* GetStatusChange(Unit const* unit) const;
    ROWOWStatusChangeEntry const* GetSCE(Unit const* unit, int32 type) const; // The unit's status of that type, or null
    bool StatusChangeStart(Unit* src, Unit* bl, int32 type, int32 rate, int32 val1, int32 val2, int32 val3, int32 val4, int64 duration, uint8 flag,
        int32 delay = 0); // status_change_start
    bool SCStart(Unit* src, Unit* bl, int32 type, int32 rate, int32 val1, int64 duration, int32 delay = 0) { return StatusChangeStart(src, bl, type, 100 * rate, val1, 0, 0, 0, duration, ROWOW_SCSTART_NONE, delay); } // sc_start
    bool SCStart2(Unit* src, Unit* bl, int32 type, int32 rate, int32 val1, int32 val2, int64 duration, int32 delay = 0) { return StatusChangeStart(src, bl, type, 100 * rate, val1, val2, 0, 0, duration, ROWOW_SCSTART_NONE, delay); }
    bool SCStart4(Unit* src, Unit* bl, int32 type, int32 rate, int32 val1, int32 val2, int32 val3, int32 val4, int64 duration, int32 delay = 0) { return StatusChangeStart(src, bl, type, 100 * rate, val1, val2, val3, val4, duration, ROWOW_SCSTART_NONE, delay); }
    bool StatusChangeEnd(Unit* bl, int32 type, bool isTimer = false); // status_change_end (tid != INVALID_TIMER when isTimer)
    int32 StatusChangeClear(Unit* bl, int32 type); // status_change_clear: 0 on death, 1 leaving (logout)
    int64 StatusGetSCDef(Unit const* src, Unit const* bl, int32 type, int32 rate, int64 tick, uint8 flag) const; // status_get_sc_def
    int32 StatusIsImmune(Unit const* bl) const; // status_isimmune (Golden Thief Bug's magic immunity)
    bool StatusIsEndure(Unit const* bl) const; // status_isendure
    void UpdateStatusChanges(Unit* unit); // The unit's own status_change_timer runs, from its update
    void StatusDamaged(Unit* attacker, Unit* target, uint32 damage); // status_damage's statuses: what being hit ends (sleep, freeze, stone)
    bool StatusCheckVisibility(Unit const* src, Unit const* target) const; // status_check_visibility (hiding, cloaking)
    void SendStatusChangesToClient(Unit* unit); // The marker auras for every status (after a form change or a respawn)
    void StatusChangeTimerSub(Unit* bl, Unit* src, ROWOWStatusChangeEntry const* sce, int32 type, uint64 tick); // status_change_timer_sub
    void StatusChangeClearBuffs(Unit* bl, uint8 type); // status_change_clear_buffs

    // The status calculation of statuses (ROWOW_StatusCalc.cpp): status_calc_bl_ and status_calc_bl_main with the status_calc_* of each
    // value, the hp and sp bonuses of statuses, regen rates and the WoW speed that follows the RO walk speed
    void StatusCalcBL(Unit* unit, std::bitset<ROWOW_SCB_MAX> flag); // status_calc_bl_: works the unit's status out again and updates it
    void StatusCalcBLMain(Unit const* unit, ROWOWStatus const& baseStatus, ROWOWStatusChange const* sc, ROWOWStatus& status) const; // status_calc_bl_main (SCB_ALL)
    int32 StatusGetHPBonus(ROWOWStatusChange const* sc, int32 type) const; // status_get_hpbonus
    int32 StatusGetSPBonus(ROWOWStatusChange const* sc, int32 type) const; // status_get_spbonus
    void StatusCalcRegenRate(Player const* sd, ROWOWStatusChange const* sc, ROWOWStatus& status) const; // status_calc_regen_rate
    void ApplyROSpeed(Unit* unit, uint8 moveType, float& speed) const; // The unit's RO walk speed on its WoW speed (OnUnitUpdateSpeed)
    static int32 StatusCalcAttackElement(ROWOWStatusChange const* sc, int32 element); // status_calc_attack_element (status_get_attack_sc_element with 0)
    ROWOWStatus const* GetROBaseStatus(Unit const* unit) const; // status_get_base_status: a player's base status, a monster's mob_db one
    int64 SkillGetTime(uint16 skillID, uint16 skillLevel) const; // skill_get_time: a skill level's Duration1
    int64 SkillGetTime2(uint16 skillID, uint16 skillLevel) const; // skill_get_time2: its Duration2
    int32 SkillGetSplash(uint16 skillID, uint16 skillLevel) const; // skill_get_splash: its SplashArea, a negative one AREA_SIZE
    bool SkillCheckCloaking(Unit* bl, ROWOWStatusChangeEntry* sce = nullptr); // skill_check_cloaking: whether a wall is next to the unit
    bool IsCellNoPass(Unit const* unit, ROWOWMapGrid const& mapGrid, int32 cellX, int32 cellY) const; // map_getcell(CELL_CHKNOPASS), near the unit
    bool MapRandomDir(Unit const* bl, int32& x, int32& y) const; // map_random_dir (Confusion's walk), in RO cells
    void StatusZap(Unit* bl, uint32 hp, uint32 sp); // status_zap
    bool StatusCharge(Unit* bl, int64 hp, int64 sp, bool isCost = true); // status_charge (isCost: Meta 64 Blood Pact pays the SP in HP)

    // The statuses of the identity while out of the form and in the character database (sc_data): kept on leaving the RO world (RO's
    // logout), and started again on entering it (as on login)
    void StoreIdentityStatusChanges(Player* player, ROWOWIdentity& identity);
    void SaveIdentityStatusChanges(Player* player, ROWOWIdentity& identity, CharacterDatabaseTransaction trans);
    void LeaveStatusChanges(Player* player, ROWOWIdentity& identity);
    void RestoreStatusChanges(Player* player, ROWOWIdentity& identity);
    void StatusChangeClearOnChangeMap(Unit* bl); // status_change_clear_onChangeMap

    // The creature template's values, or null if it has none (a melee creature with no attack visual)
    ROWOWCreatureTemplate const* GetCreatureTemplate(uint32 creatureEntry) const;

    // Finds the ground under a point, searching down from a little above the reference height.  Returns false when there is no ground
    bool GetGroundZ(Creature* creature, float x, float y, float referenceZ, float& groundZOut);
    bool GetGroundZ(Creature* creature, float x, float y, float referenceZ, float searchHeight, float& groundZOut);
    // A monster's floor at a point of an RO cell: the collision surface nearest the cell's RO ground (ROWOW_CELL_FLOOR_SEARCH_*), else the GAT's
    // height.  Never the top of a bush or tree standing on a walkable cell
    float GetCellFloorZ(Creature* creature, ROWOWMapGrid const& mapGrid, int32 cellX, int32 cellY, float x, float y) const;
    float GetCellFloorZ(Map const* map, uint32 phaseMask, ROWOWMapGrid const& mapGrid, int32 cellX, int32 cellY, float x, float y) const; // A cell in the grid
    // The same at a world point of an RO map: false off the map's grid (not an RO map, or a stitched map's gap), where the caller's old search applies
    bool GetROFloorZ(Map const* map, uint32 phaseMask, float x, float y, float& zOut) const;

    // Builds a path from the creature toward a target, one small step at a time with every step pulled onto the ground, so the
    // creature follows the terrain like an RO monster does.  The path stops early at a wall, a cliff, or missing ground, and
    // stops short of the target by stopShortDistance.  Returns false if not even one step could be made

    // RO NPC scripts (ROWOW_NpcScript.cpp, R7): rAthena's NPC script files read at startup into NPCs and functions, the NPC runs (one per
    // player, waiting for its answers), NPC timers and events, and the variables the scripts keep.  Runs with a player happen in that
    // player's thread (its session's commands, its map's update); runs with none (OnInit, timers, events) in the world update, which
    // also applies what scripts changed of other NPCs (shown, hidden) to their creatures
    void LoadNpcScriptData(); // After every other script command is registered
    void LoadNpcGlobalsAndRunInit(); // MW-DEV4 ROWOW (b), FARM-LIST 14, PLAN-ROWOW-TAKEOVER Rev 1: the global variables, then every NPC's OnInit (OnStartup)
    bool NpcScriptFilesLoaded = false; // LoadNpcScriptData read the script files (OnInit runs only then)
    void RegisterNpcScriptCommands(); // ROWOW_ScriptCommands.cpp
    void UpdateNpcScripts(uint32 diff); // The world update
    ROWOWNpc const* GetNpc(uint32 npcID) const;
    ROWOWNpc const* GetNpcByName(std::string const& name, uint32 preferredMapKey = 0) const; // By exname, or else by the shown name (the map key's first)
    ROWOWNpc const* GetCreatureNpc(Creature const* creature) const; // The NPC a creature stands for, or null
    // Talking to the NPC (npc_click: its start, or a label), the dialog going to the RO NPC window (or the dialog given)
    bool StartNpcRun(Player* player, ROWOWNpc const* npc, std::string const& label = std::string(), ROWOWScriptDialog* dialog = nullptr);
    void NpcDialogNext(Player* player); // The answers: Next, a menu choice (1 up, 255 cancels), an input, the Close button
    void NpcDialogSelect(Player* player, int32 choice);
    void NpcDialogInput(Player* player, std::string const& value);
    void NpcDialogClose(Player* player);
    void EndNpcRun(Player* player); // Drops the player's run (cancel, logout)
    // plane (MW-DEV4 T1261, gap G4): the run's plane when it has no player (context.Plane); with a player, the player's map's plane is stamped
    void SetupNpcRunContext(ROWOWScriptContext& context, Player* player, ROWOWNpc const* npc, uint8 plane = MAP_PLANE_PHYSICAL);
    bool IsItemUseBlockedByNpc(Player* player); // Its run turned items off (disable_items), so it can't use, put on or take off items
    // Runs it with no player at the next world update (donpcevent), on plane (T1261)
    void QueueNpcEvent(ROWOWNpc const* npc, std::string const& label, uint8 plane = MAP_PLANE_PHYSICAL);
    bool QueueNpcEvent(std::string const& eventName, uint8 plane = MAP_PLANE_PHYSICAL); // "<NPC>::<label>", false when there's no such NPC or label
    bool DoNpcEvent(std::string const& eventName, uint8 plane = MAP_PLANE_PHYSICAL); // donpcevent: now in the world update, else queued (QueueNpcEvent)
    // Now, in the world update (or the player's thread); plane is the run's when player is null (T1261)
    void RunNpcEvent(ROWOWNpc const* npc, uint32 instructionIndex, Player* player = nullptr, uint8 plane = MAP_PLANE_PHYSICAL);
    void RunPlayerNpcEvent(Player* player, ROWOWNpc const* npc, uint32 instructionIndex, bool isTouch = false); // npc_event_sub: now, or after its run
    void RunPlayerEvent(Player* player, uint8 eventType); // npc_script_event: an ROWOW_NPC_EVENT_* label of every NPC that has it, for the player
    void UpdatePlayerNpcScripts(Player* player, uint32 diff); // Its sleeping run, queued events, OnTouch areas and the dialog's range (its update)
    void CheckNpcTouchAreas(Player* player); // npc_touchnext_areanpc and npc_touch_area_allnpc at the cell it's on
    void TouchNpcArea(Player* player, ROWOWNpc const* npc); // npc_touch_areanpc's script part: OnTouch_, else OnTouch, else a click
    void ForgetNpcTouches(Player* player); // Leaving the world: the OnTouch_ NPCs it held are free
    bool IsHidingFromNpcs(Player* player) const; // pc_ishiding: hidden, cloaked or chase walking
    void SetNpcTimerPlayer(ROWOWNpc const* npc, ObjectGuid playerGUID); // attachnpctimer (detachnpctimer: an empty GUID)

    void SetNpcEnabled(ROWOWNpc const* npc, bool isEnabled); // enablenpc and disablenpc
    void SetNpcHidden(ROWOWNpc const* npc, bool isHidden); // hideoffnpc and hideonnpc
    // initnpctimer (from 0) and startnpctimer.  plane (T1261): the timer's plane from now on, std::nullopt keeps the stored one (setnpctimer)
    void NpcTimerStart(ROWOWNpc const* npc, bool isFromZero, std::optional<uint8> plane);
    void NpcTimerStop(ROWOWNpc const* npc); // stopnpctimer
    void NpcTimerSet(ROWOWNpc const* npc, int64 tick); // setnpctimer
    int64 NpcTimerGet(ROWOWNpc const* npc, int32 type); // getnpctimer: 0 the tick, 1 whether it runs, 2 its labels
    void LoadIdentityScriptVariables(Player* player, ROWOWIdentity& identity); // The character and account variables
    void SaveIdentityScriptVariables(Player* player, ROWOWIdentity& identity, CharacterDatabaseTransaction trans);
    std::vector<std::unique_ptr<ROWOWNpc>> NpcsByID; // By ID - 1.  Loaded once at startup, the state under NpcStateMutex
    std::unordered_map<std::string, ROWOWNpc*> NpcsByUniqueName; // Lowercase exname
    std::unordered_multimap<std::string, ROWOWNpc*> NpcsByName; // Lowercase shown name
    std::unordered_map<ObjectGuid::LowType, ROWOWNpc*> NpcsByCreatureSpawnID;
    std::unordered_map<std::string, int64> BattleFlagsByName; // getbattleflag: the battle config's values by name (lowercase)
    std::mutex NpcStateMutex; // The NPCs' shown state and timers, and the queues below, which map threads change

    // RO parties (ROWOW_Party.cpp)
    std::mutex PartyMutex; // Over PartiesByGroupGUID, which every member's thread reads and writes.  Never held across a call into the core
    std::unordered_map<uint32, ROWOWParty> PartiesByGroupGUID;
    bool PartyCheckExpShare(ROWOWParty const& party) const; // party_check_exp_share (under PartyMutex)

    // RO homunculi and mercenaries (ROWOW_Follower.cpp, ROWOW_Homunculus.cpp, ROWOW_Mercenary.cpp)
    std::unordered_map<uint32, uint32> FollowerEntriesByClassID; // mod_rowow_follower_look (startup only)
    std::unordered_map<uint32, int32> FollowerTypesByEntry; // The creature entries of followers, for IsROFollower (startup only)
    std::unordered_map<uint32, ROWOWHomunculusDB> HomunculiByClass; // homunculus_db, by each row's base and evolved class (startup only)
    std::vector<uint64> HomunculusExpByLevel; // exp_homun (startup only)
    std::unordered_map<uint32, ROWOWMercenaryDB> MercenariesByClass; // mercenary_db (startup only)
    // MW-DEV4 RO-QUEUE 21a: row 6991 when the store's row has a module guardian's shape (startup); cleared once by FollowerSpawn if the core does not
    // take it as one.  Null: the homunculus summons as before (a bare TempSummon, no pet frame)
    std::atomic<SummonPropertiesEntry const*> HomunculusProperties { nullptr };
    std::unordered_map<uint32, uint16> HomunculusSkillsBySpellID; // Each homunculus skill's shell (GetSkillSpellID(skill, 1)) back to its skill (startup only)
    void HomCheckGuardianRow(); // LoadFollowerData: HomunculusProperties
    std::array<uint32, ROWOW_HOMUNCULUS_BAR_SKILL_COUNT> HomGetBarSpellIDs(ROWOWHomunData const& hd) const; // The learned actives in tree order
    void HomBuildPetBar(Player* sd, ROWOWHomunData& hd, Creature* md); // Its bar, m_spells, stance and command state, then TakeFrame
    void HomUpdatePetBar(Player* sd, ROWOWHomunData& hd, Creature* md, uint64 tick); // The 1 s poll: a rebuild on a new skill set or a frame change
    void HomDismiss(Player* sd); // The pet frame's Dismiss: the master's own Vaporize (AM_REST) through the skill engine
    // MW-DEV4 21a fix batch (Lane Core's C-1 race rule): the HP and SP a homunculus had when the core removed it (HomOnCoreDespawn), by identity ID.  The
    // character database's async statements are pooled in production, so its UPDATE may land after a later save: the next summon or save of that
    // identity takes this entry over its memory or row and erases it (HomTakeCoreDespawnVitals), and every HomSave erases it, so the newest value
    // wins; the UPDATE only persists it.  Any thread, under the mutex
    struct ROWOWHomCoreDespawnVitals
    {
        uint32 HP = 0;
        uint32 SP = 0;
        uint64 Sequence = 0; // The removal's order (HomCoreDespawnSequence)
    };
    mutable std::mutex HomCoreDespawnVitalsMutex;
    mutable std::unordered_map<ObjectGuid::LowType, ROWOWHomCoreDespawnVitals> HomCoreDespawnVitalsByIdentityID;
    uint64 HomCoreDespawnSequence = 0; // Under HomCoreDespawnVitalsMutex
    void HomTakeCoreDespawnVitals(ROWOWHomunData& hd, ObjectGuid::LowType identityID); // The entry into hd.HP and hd.SP, then erased
    void HomDropCoreDespawnVitals(ObjectGuid::LowType identityID) const; // HomSave and HomDelete: the entry erased
    bool IsHomunculusRespawnHeld(Player* sd) const; // A class switch or its identity re-select is under way: no auto-respawn yet
    ROWOWHomunculusDB const* GetHomunculusDB(uint32 classID) const; // homun_search
    uint64 HomGetNextExp(int32 level) const; // homun_exp_db.get_nextexp
    void FollowerSpawn(Player* sd, ROWOWFollower& fd); // map_addblock and clif_spawn: its creature beside the master
    void FollowerUnspawn(Player* sd, ROWOWFollower& fd); // Its HP and SP back from the creature, and the creature gone
    void FollowerSaveVitals(Player* sd, ROWOWFollower& fd); // Its HP and SP from the creature
    void FollowerSetSpeed(Creature* md, int32 speed);
    void FollowerAI(Player* sd, ROWOWFollower& fd, Creature* md, uint64 tick); // ai.lua's AI()
    void FollowerAttackTimerSub(Player* sd, ROWOWFollower& fd, Creature* md, ROWOWMobData* mob, uint64 tick); // unit_attack_timer_sub
    void FollowerTeleportCheck(Player* sd, ROWOWFollower& fd, Creature* md, uint64 tick); // unit_check_start_teleport_timer
    void FollowerNaturalHeal(Player* sd, ROWOWFollower& fd, Creature* md, ROWOWMobData const* mob, uint64 tick); // status_natural_heal
    void FollowerMoveToOwner(Player* sd, ROWOWFollower& fd, Creature* md); // clif_parse_HomMoveToMaster
    Unit* FollowerGetOwnerEnemy(Player* sd, Creature* md) const; // GetOwnerEnemy
    Unit* FollowerGetMyEnemy(ROWOWFollower const& fd, Creature* md) const; // GetMyEnemy
    bool FollowerIsInSight(Creature* md, Unit const* target, int32 range) const; // IsInAttackSight's distance
    void FollowerSkillUseID(Player* sd, ROWOWFollower& fd, Creature* md, uint16 skillID, uint16 skillLevel, Unit* target); // clif_parse_UseSkillToId_homun and _mercenary
    void FollowerSkillUsePos(Player* sd, ROWOWFollower& fd, Creature* md, uint16 skillID, uint16 skillLevel, int32 x, int32 y, float z); // clif_parse_UseSkillToPos_homun and _mercenary
    bool FollowerSkillIsNotOk(Player* sd, ROWOWFollower& fd, uint16 skillID); // skill_isNotOk_hom, skill_isNotOk_mercenary
    void StatusCalcHomunculus(ROWOWHomunData& hd, bool isFirst); // status_calc_homunculus_
    void StatusCalcMercenary(Player* sd, ROWOWMercData& md, bool isFirst); // status_calc_mercenary_
    void HomCalcSkillTree(ROWOWHomunData& hd); // hom_calc_skilltree
    void HomCreate(Player* sd, ROWOWHomunData& hd, ROWOWHomunculusDB const& db); // hom_create_request and hom_recv_data
    void HomDelete(Player* sd); // hom_delete
    void HomSave(ROWOWHomunData const& hd, ObjectGuid::LowType charGUID, CharacterDatabaseTransaction trans) const; // hom_save
    void HomHungry(Player* sd, ROWOWHomunData& hd, uint32 diff); // hom_hungry
    void HomDeadOwn(Player* sd, ROWOWHomunData& hd); // hom_dead
    void MercSave(ROWOWMercData const& md, ObjectGuid::LowType charGUID, CharacterDatabaseTransaction trans) const; // mercenary_save
    void MercenaryUpdate(Player* sd, ROWOWMercData& md, uint32 diff); // The contract timer

    // RO taming pets (ROWOW_Pet.cpp)
    std::unordered_map<uint32, ROWOWPetDB> PetsByMobID; // pet_db (startup only)
    std::unordered_map<uint64, uint32> PetLookEntriesByKey; // By mob << 32 | accessory: its creature (startup only)
    std::unordered_map<uint64, std::vector<std::string>> PetTalkLinesByKey; // By mob, hunger and act (startup only)
    std::atomic<uint32> LastPetID { 0 }; // The char server's pet id
    std::atomic<uint32> LastIdentityID { ROWOW_IDENTITY_ID_SLOT_START - 1 }; // The last ID given a new identity (from ROWOW_IDENTITY_ID_SLOT_START up; MW-DEV R3: a class's)
    bool ReadPetRow(Field const* fields, ROWOWPet& petOut) const;
    void PetDataInit(ROWOWIdentity& identity, ROWOWPet const& pet); // pet_data_init, without the placing
    void SavePet(ROWOWPet const& pet, CharacterDatabaseTransaction trans) const;
    Creature* GetPetCreature(Player* sd, ROWOWPetData const& pd) const;
    // MW-DEV stage 10 chunk 10.11's fix batch: the pet, homunculus and mercenary and whether each has its creature on the map, for the log
    std::string GetCompanionsText(Player* player) const;
    uint32 GetPetLookEntry(uint32 mobID, uint32 equipItemID) const;
    static int32 PetHungryVal(ROWOWPetData const& pd); // pet_hungry_val
    static uint32 GetEggPetID(Item const* item); // The pet an egg holds, 0 for none
    void ClifPetTalk(Player* sd, ROWOWPetData& pd, uint8 act); // clif_pet_emotion
    void PetSetIntimate(Player* sd, ROWOWPetData& pd, int32 value); // pet_set_intimate
    void PetHungry(Player* sd, ROWOWPetData& pd, uint32 diff); // pet_hungry
    int32 PetGetWalkSpeed(Player const* sd) const; // get_pet_walk_speed
    void PetSetSpeed(Player* sd, ROWOWPetData& pd, int32 speed);
    void PetSpawn(Player* sd, ROWOWPetData& pd);
    void PetUnspawn(Player* sd, ROWOWPetData& pd);
    void PetRefreshName(Player* sd, ROWOWPetData const& pd);
    void PetRefreshLook(Player* sd, ROWOWPetData const& pd);
    void PetFree(Player* sd); // unit_free of a lost pet
    bool PetCreateEgg(Player* sd, ROWOWPetDB const& db); // pet_create_egg and pet_get_egg
    void PetCatchProcessEnd(Player* sd, Creature* md, uint32 itemID, uint8 flag); // pet_catch_process_end
    void PetFood(Player* sd, ROWOWPetData& pd); // pet_food
    bool IsItemInGroup(std::string const& groupName, uint32 itemID) const; // itemdb_group.item_exists
    void PetPerformance(Player* sd, ROWOWPetData& pd); // pet_performance
    void PetUnequipItem(Player* sd, ROWOWPetData& pd); // pet_unequipitem
    void PetLootItemDrop(Player* sd, ROWOWPetData& pd, Player* receiver); // pet_lootitem_drop
    ROWOWFloorItem const* PetLootSearch(Player const* sd, Creature* md, ROWOWPetData const& pd, int32 range) const; // pet_ai_sub_hard_lootsearch
    void PetRandomWalk(Creature* md, ROWOWMobData* mob, ROWOWPetData& pd, uint64 tick); // pet_randomwalk
    void PetAISubHard(Player* sd, ROWOWPetData& pd, uint64 tick); // pet_ai_sub_hard
    std::vector<ROWOWNpcEvent> PendingNpcEvents;
    std::set<uint32> NpcVisibilityChangedIDs; // NPCs whose creatures the next world update shows or hides
    std::set<uint32> RunningNpcTimerIDs;
    std::vector<std::unique_ptr<ROWOWScriptContext>> SleepingNpcRuns; // Runs with no player waiting on sleep (world update only)
    std::vector<ROWOWNpcAnnouncement> PendingNpcAnnouncements; // Under NpcStateMutex
    std::unordered_map<ObjectGuid, ROWOWScriptMob> ScriptMobsByGUID; // Living script monsters, under NpcStateMutex
    std::vector<ROWOWScriptMobKill> PendingScriptMobKills; // Under NpcStateMutex
    // monster: on the map's thread (or with maps idle).  A cell below 0 is a random free one of the map (with a part of a stitched map, of the part)
    Creature* SpawnScriptMob(Map* map, uint32 mobID, int32 x, int32 y, std::string const& name, std::string const& event, ROWOWMapPart const* part = nullptr);
    bool OnScriptMobDeath(Creature* creature, Unit* killer); // The event its death runs, with the killer attached (false: it had none)
    std::vector<ROWOWPendingScriptMob> PendingScriptMobs; // Under NpcStateMutex: monsters for maps not loaded yet
    std::vector<ROWOWNpcMapWarp> PendingNpcMapWarps; // Under NpcStateMutex: mapwarp and areawarp, for the world update
    std::unordered_map<uint32, uint32> MapUserCounts; // Under NpcStateMutex: the players on each RO map as of the last world update (getmapusers), by map key on its plane (MapWorlds::GetMapOfPlane)
    void WarpPlayerToCell(Player* player, std::string const& mapName, int32 x, int32 y); // The warp command's destination: a cell, SavePoint or Random
    std::unordered_map<uint32, std::vector<uint32>> TouchNpcIDsByMapID; // The NPCs with an OnTouch area, by WoW map (startup data)
    // The portals on each WoW map, in its cells (startup data): the scripts' warps (the converter's zone lines) and the OnTouch NPCs drawn as a
    // portal (WARPNPC, HIDDEN_WARP_NPC), for GetWarpArrivalOrientation.  x, y, span x, span y
    std::unordered_map<uint32, std::vector<std::array<int32, 4>>> PortalAreasByMapID;
    std::unordered_map<uint32, std::vector<uint32>> NpcIDsByMapID; // Every NPC on a WoW map (startup data), for npc_isnear
    std::vector<ROWOWNpcEvent> PlayerEventLabels[ROWOW_NPC_EVENT_COUNT]; // script_event: each player event's labels (startup data)
    std::unordered_map<std::string, std::vector<ROWOWNpcEvent>> ClockEventsByLabel; // OnClock/OnHour/OnMinute/On<day>/OnDay labels, lowercase
    int64 LastClockMinute = 0; // The minute (since the epoch) npc_event_do_clock last ran for
    // The quest log (ROWOW_Quest.cpp, R8): rAthena's quest.cpp.  quest_db is startup data; a character's quest log is its identity's, only
    // touched in its own thread (its runs, its session's commands, kills on its map)
    void LoadQuestData();
    ROWOWQuestData const* QuestSearch(uint32 questID) const; // quest_search
    int32 QuestAdd(Player* sd, uint32 questID); // quest_add: 0, or -1 when it can't
    int32 QuestChange(Player* sd, uint32 qid1, uint32 qid2); // quest_change
    int32 QuestDelete(Player* sd, uint32 questID); // quest_delete
    int32 QuestUpdateStatus(Player* sd, uint32 questID, uint8 status); // quest_update_status
    int32 QuestCheck(ROWOWIdentity const& identity, uint32 questID, uint8 type) const; // quest_check: -1 when it doesn't have it
    void QuestUpdateObjective(Player* sd, Creature* md); // quest_update_objective: a kill counted for its hunting quests
    void QuestKillUpdate(Creature* md, Player* sd); // mob_dead's part: the killer's (or each party member's in range) hunting
    void SendQuestsToClient(Player* player); // The quest window's list (ROWOWQUEST)
    void LoadIdentityQuests(Player* player, ROWOWIdentity& identity);
    void SaveIdentityQuests(Player* player, ROWOWIdentity& identity, CharacterDatabaseTransaction trans);
    std::unordered_map<uint32, ROWOWQuestData> QuestsByID;
    // Kafra storage (ROWOW_Storage.cpp, R8.2): rAthena's storage.cpp opens the account's Ragnarok bank tab, and its guild's bank when the guild has
    // one (plan section 8 items 7 and 14), each with the player as its own banker as AzerothCore's bank command does
    void StorageStorageOpen(Player* player); // storage_storageopen: the bank window, on the Ragnarok tab
    InventoryResult StorageCanAddItem(Player* player, Item const* item, uint8 world); // storage_additem's checks, on a bank tab
    bool IsAdventurersBagRefusedInBank(Item const* item, uint8 world) const; // MW-DEV W3b (D586): an Adventurer's Bag, at world 0 (Character, Account tab)
    void SendAdventurersBagRefusal(Player* player) const; // MW-DEV W3b (D586, fix batch N1/N2): the refusal's text, once a second at most
    void SendStorageRefusal(Player* player, char const* text = "This item cannot be stored.") const; // MW-DEV W4 (T253): the Ragnarok tab's line, once a second at most (G4: another line may be given)
    uint32 StorageGetZeny(Player* player);              // In the form or out of it (MW-DEV chunk W4: GetZeny)
    std::string StorageCurrencyText(Player* player);    // The Ragnarok tab's corner
    int32 StorageGuildStorageOpen(Player* player); // storage_guild_storageopen: ROWOW_GSTORAGE_*; the guild bank window opens at the next world update
    void StorageClose(Player* player); // Leaving the map: the storage ends (storage_storageclose, storage_guild_storageclose)
    void OpenPendingGuildStorages(); // The world update, with the maps idle: the guild bank windows asked for
    std::set<ObjectGuid> PendingGuildStorageOpens; // Under NpcStateMutex
    void StorageFillBagSlots(Player* player); // Each bought bag slot of the Ragnarok tab that's empty gets an Adventurer's Bag
    bool StorageIsFixedBag(Player* player, Item const* item) const; // An Adventurer's Bag in a bag slot of the Ragnarok tab, which stays there
    bool IsStorageBagMoveRefused(Player* player, uint8 sourceBag, uint8 sourceSlot, uint8 destinationBag, uint8 destinationSlot) const; // Either place holds one
    bool StorageIsRagnarokTabPosition(Player* player, uint8 bag, uint8 slot) const; // A place for an item in the Ragnarok tab: its vaults, or in its bags (NULL_SLOT: anywhere)
    // Rooms (ROWOW_WaitingRoom.cpp, R8.3 and R11): rAthena's chat.cpp, the rooms NPCs own (the job tests' queues) and those players make.  The
    // rooms are under NpcStateMutex; a player's join and leave run in its thread or the world update, the rooms' events in the world update
    void RegisterWaitingRoomCommands(); // From RegisterNpcScriptCommands
    void ChatCreateNpcChat(ROWOWNpc const* npc, std::string const& title, int32 limit, int32 trigger, std::string const& event, int64 zeny, int32 minLevel,
        int32 maxLevel); // chat_createnpcchat
    void ChatDeleteNpcChat(ROWOWNpc const* npc); // chat_deletenpcchat
    bool ChatCreatePCChat(Player* player, std::string const& title, std::string const& password, int32 limit, bool isPublic); // chat_createpcchat
    int32 ChatJoinChat(Player* player, uint32 roomID, std::string const& password = std::string()); // chat_joinchat: rAthena's e_refuse_enter_room (3 ENTERROOM_SUCCESS), saying why not
    int32 ChatJoinChatSub(Player* player, uint32 roomID, std::string const& password);
    bool ChatLeaveChat(Player* player, bool isKicked); // chat_leavechat: false when it was in none
    void ChatChangeChatOwner(Player* player, std::string const& nextOwnerName); // chat_changechatowner
    void ChatChangeChatStatus(Player* player, std::string const& title, std::string const& password, int32 limit, bool isPublic); // chat_changechatstatus
    void ChatKickChat(Player* player, std::string const& kickUserName); // chat_kickchat
    void ChatRoomSay(Player* player, std::string const& text); // clif_chat_message: what's said in a room goes to the room alone
    bool PCCanMoveAt(Player* player) const; // unit_can_move's part for the rooms and shops: false while it's in a room or keeps a shop
    void PCUpdateMoveLock(Player* player); // After that changes: the WoW root that stands for it
    bool NpcIsNear(Player* player); // npc_isnear: an NPC within min_npc_vendchat_distance
    void SetShopSign(Player* player, std::string const& title, bool isBuyingStore); // A shop opened: its sign is shown to the players around
    void RemoveShopSign(Player* player);
    void ChatTriggerEvent(ROWOWNpc const* npc); // chat_triggerevent
    void ChatSetEventEnabled(ROWOWNpc const* npc, bool isEnabled); // chat_enableevent and chat_disableevent
    void ChatNpcKickAll(ROWOWNpc const* npc); // chat_npckickall
    void WarpWaitingPlayer(ObjectGuid const& playerGUID, int64 zeny, std::string const& mapName, int32 x, int32 y); // warpwaitingpc's, maps idle
    void WarpPendingWaitingPlayers(); // The world update: warpwaitingpc's warps from map threads
    void UpdatePlayerWaitingRooms(Player* player, uint32 diff); // Its update: the rooms in sight to its client, and walking out of its room
    std::map<uint32, ROWOWWaitingRoom> WaitingRoomsByNpcID; // By room id, an NPC's or a player's.  Under NpcStateMutex
    uint32 NextPlayerRoomID = ROWOW_PLAYER_ROOM_ID_START; // Under NpcStateMutex
    std::map<ObjectGuid::LowType, ROWOWShopSign> ShopSignsByPlayerGUID; // Under NpcStateMutex
    std::vector<ROWOWWaitingRoomWarp> PendingWaitingRoomWarps; // Under NpcStateMutex
    static thread_local bool IsInNpcWorldUpdate; // The world update's NPC part is running on this thread (the maps are idle)

    ROWOWChatScriptDialog ChatScriptDialog; // For GM testing (.ro npc talk -chat)
    ROWOWWindowScriptDialog WindowScriptDialog; // The RO NPC window: every player run's dialog
    uint32 GlobalVariableSaveTimer = 0;

private:
    // MW-DEV4 T1261 (gap G4, ruling Q1 option (i)): a stored twin plane (a timer's, a queued event's, a sleeping run's) is kept while any RO twin
    // map has a player.  World thread, maps idle (MapWorlds::AnyPlayerOnAstralMaps's contract).  cache is the caller's, one per world update
    // pass: the core scan runs at most once per cache, and only when a stored plane is astral
    bool IsAnyRoTwinPlayer(std::optional<bool>& cache);
    uint8 FoldPlane(uint8 plane, std::optional<bool>& cache); // An astral plane with no RO twin player anywhere becomes physical

    // The rest of the status change port (ROWOW_StatusChange.cpp)
    bool StatusChangeStartPostDelay(Unit* src, Unit* bl, int32 type, int32 val1, int32 val2, int32 val3, int32 val4, int32 tick, uint8 flag); // status_change_start_post_delay
    bool StatusChangeStartValues(Unit* src, Unit* bl, int32 type, int32& val1, int32& val2, int32& val3, int32& val4, int32& tick, int32& tickTime,
        uint8 flag); // status_change_start_post_delay's switch of each status's values
    Player* GetMercenaryDevotedMaster(Unit const* bl) const; // The master a mercenary is devoted to, or null
    void StatusChangeStartDevoted(Unit* src, Unit* bl, int32 type, int32 val1, int32 val2, int32 val3, int32 val4, int64 tick, uint8 flag); // A Crusader's status passed on to its devoted
    void StatusChangeTimer(Unit* bl, int32 type, uint64 tick); // status_change_timer
    void StatusCalcState(Unit* bl, ROWOWStatusChange& sc, ROWOWStatusChangeDB const& scdb, bool start); // status_calc_state
    void UpdateStatusChangeOptions(Unit* bl, ROWOWStatusChange& sc); // The states and options of the statuses on the unit, through WoW
    void ShowStatusChangeIcon(Unit* bl, ROWOWStatusChangeDB const& scdb, ROWOWStatusChangeEntry const& sce); // clif_status_change (on)
    void HideStatusChangeIcon(Unit* bl, ROWOWStatusChangeDB const& scdb); // clif_status_change (off)
    void StatusChangeSaveNeeded(Player* player);

    // The rest of the RO battle port (ROWOW_Battle.cpp), with rAthena's function names
    ROWOWDamage InitializeWeaponData(Unit const* src, Unit const* target, uint16 skillID, uint16 skillLevel, int32 wflag) const; // initialize_weapon_data
    // is_attack_critical (ends Auto Counter).  MW-DEV4 30-M5: chanceOut (GM .ro meta, MetaCritChancePreview) gets the final chance and nothing is rolled
    // or ended
    bool IsAttackCritical(ROWOWDamage& wd, Unit* src, Unit const* target, uint16 skillID, uint16 skillLevel, bool firstCall, int32* chanceOut = nullptr);
    bool IsAttackHitting(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel, bool firstCall); // is_attack_hitting
    bool AttackIgnoresDef(ROWOWDamage& wd, Unit* src, Unit const* target, uint16 skillID, uint16 skillLevel, bool isRightHand); // attack_ignores_def
    int32 IsAttackPiercing(ROWOWDamage& wd, Unit* src, Unit const* target, uint16 skillID, uint16 skillLevel, bool isRightHand); // is_attack_piercing
    bool IsInfiniteDefense(Unit const* target, int32 flag) const; // is_infinite_defense
    bool IsAttackRightHanded(Unit const* src, uint16 skillID) const; // is_attack_right_handed
    bool IsAttackLeftHanded(Unit const* src, uint16 skillID) const; // is_attack_left_handed
    int32 BattleGetWeaponElement(ROWOWDamage const& wd, Unit const* src, Unit const* target, uint16 skillID, uint16 skillLevel, bool isRightHand,
        bool isCalcForDamageOnly) const; // battle_get_weapon_element
    void BattleCalcMultiAttack(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel) const; // battle_calc_multi_attack
    void BattleCalcSkillBaseDamage(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel); // battle_calc_skill_base_damage
    int64 BattleCalcBaseDamage(Unit const* src, ROWOWStatus const& status, bool isLeftHand, uint8 targetSize, int32 flag) const; // battle_calc_base_damage
    void BattleCalcDefenseReduction(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel); // battle_calc_defense_reduction
    void BattleCalcAttackPostDefense(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel) const; // battle_calc_attack_post_defense
    void BattleCalcAttackMasteries(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel) const; // battle_calc_attack_masteries
    int64 BattleAddMastery(Unit const* src, Unit const* target, int64 damage, bool isLeftHand) const; // battle_addmastery
    void BattleCalcElementDamage(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel); // battle_calc_element_damage
    void BattleCalcAttackPlant(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel); // battle_calc_attack_plant
    void BattleApplyDivFix(ROWOWDamage& wd, uint16 skillID) const; // battle_apply_div_fix
    void BattleCalcAttackLeftRightHands(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel) const; // battle_calc_attack_left_right_hands
    int64 BattleCalcDamage(Unit* src, Unit* target, ROWOWDamage& d, int64 damage, uint16 skillID, uint16 skillLevel); // battle_calc_damage
    bool BattleStatusBlockDamage(Unit* src, Unit* target, ROWOWStatusChange* sc, ROWOWDamage& d, int64& damage, uint16 skillID, uint16 skillLevel); // battle_status_block_damage
    void BattleCalcWeaponFinalAtkModifiers(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel); // battle_calc_weapon_final_atk_modifiers
    int64 BattleCalcReturnDamage(Unit* tbl, Unit* src, int64 damage, int32 flag, uint16 skillID, bool isStatusReflect) const; // battle_calc_return_damage
    void BattleVanishDamage(Player* sd, Unit* target, int32 flag); // battle_vanish_damage (bHPVanishRate, bSPVanishRate)
    void UpdateIntravision(Player* player, ROWOWIdentity& identity) const; // bIntravision: hidden and cloaked ones are seen while it's worn
    void BattleDrain(Player* sd, Unit* tbl, int64 rdamage, int64 ldamage, int32 race, int32 class_); // battle_drain
    void BattleDoReflect(int32 attackType, ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel); // battle_do_reflect
    int32 BattleGetAtkPercent(Unit const* bl, uint16 skillID, ROWOWStatusChange const& sc) const; // battle_get_atkpercent
    void BattleAttackSCBonus(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel) const; // battle_attack_sc_bonus
    void BattleMinDamage(ROWOWDamage& wd, Unit const* src, uint16 skillID, int64 minimum) const; // battle_min_damage
    int32 BattleRangeType(Unit const* src, Unit const* target, uint16 skillID, uint16 skillLevel) const; // battle_range_type
    int32 BattleBlewCountBonus(Unit const* src, uint16 skillID) const; // battle_blewcount_bonus
    std::bitset<ROWOW_NK_MAX> BattleSkillGetDamageProperties(uint16 skillID, int32 isSplash) const; // battle_skill_get_damage_properties
    int32 BattleCalcAttackSkillRatio(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel); // battle_calc_attack_skill_ratio (uses Poison React up)
    int64 BattleCalcSkillConstantAddition(ROWOWDamage& wd, Unit* src, Unit* target, uint16 skillID, uint16 skillLevel) const; // battle_calc_skill_constant_addition
    static bool BattleSkillStacksMasteriesVVS(uint16 skillID, bool isRefineOrStar); // battle_skill_stacks_masteries_vvs (BCHK_REFINE/BCHK_STAR, or BCHK_ALL)
    int32 BattleGetMagicElement(ROWOWDamage const& d, Unit const* src, Unit const* target, uint16 skillID, uint16 skillLevel) const; // battle_get_magic_element
    int32 BattleGetMiscElement(ROWOWDamage const& d, Unit const* src, Unit const* target, uint16 skillID, uint16 skillLevel) const; // battle_get_misc_element

    // On an RO map (with cell pathing on), the path goes from cell center to cell center as an RO monster walks: diagonally until
    // in line with the target's cell, then straight, stepping around what's in the way where it can

    // Whether a creature can step from one spot to another on the ground (no wall, cliff or missing ground), and the ground height there

    // The ground height under a creature to start a path from
};

#define ROWOW ROWOWMod::instance()

#endif
