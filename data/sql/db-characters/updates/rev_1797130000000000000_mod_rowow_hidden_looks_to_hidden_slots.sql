-- MW-DEV4 66g-2 (Lane RO; 66g2-PLAN section 5; O-292 b; G7 server half): the Ragnarok hide-look bits become world 1's hidden slots on the core.
-- mod_rowow_identity_character.hidden_looks (per character; the retired .ro hidelook and ROWOWLOOKHIDE) bits 0x01 upper, 0x02 middle and 0x04 lower
-- headgear and 0x08 garment become hidden rows of mw_character_appearance_applied (world 1 Midgard, slots 0, 1, 2 and 14; item 0, hidden 1: D804).
-- The costume bits 0x10-0x80 are dropped, not converted (O-292 b: a hidden slot hides the item and the costume in it alike); they stay in the column,
-- which nothing reads or writes any more.
-- The file name orders it (T693, SHARED): it writes the table made by the core's 66c rev_1797130000000000000.sql, so it is named after that stem and
-- runs right after it (the updater sorts every update file of a database by its file name alone; '_' sorts after '.').
-- Guarded (G-SQL): does nothing unless both tables (and the column) exist.  Safe to run twice: bits 0x0F are cleared once copied, so a second run
-- inserts nothing, and a hide the player has since cleared in game is never brought back; INSERT IGNORE on the key (guid, world, slot) keeps any
-- row a player already has in that slot.
-- ONE-WAY: clearing bits 0x0F loses the old hide bits from the column (the applied rows hold the same facts).  The rollback is the pre-activate
-- backup restore (D20), not a reverse script.
DROP PROCEDURE IF EXISTS `mod_rowow_sql_hidden_looks_to_hidden_slots`;

DELIMITER //

CREATE PROCEDURE `mod_rowow_sql_hidden_looks_to_hidden_slots`()
BEGIN
    IF (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mod_rowow_identity_character' AND COLUMN_NAME = 'hidden_looks') = 1
        AND (SELECT COUNT(*) FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_character_appearance_applied') = 1 THEN
        INSERT IGNORE INTO `mw_character_appearance_applied` (`guid`, `world`, `slot`, `item`, `hidden`)
            SELECT `guid`, 1, 0, 0, 1 FROM `mod_rowow_identity_character` WHERE (`hidden_looks` & 0x01) <> 0;
        INSERT IGNORE INTO `mw_character_appearance_applied` (`guid`, `world`, `slot`, `item`, `hidden`)
            SELECT `guid`, 1, 1, 0, 1 FROM `mod_rowow_identity_character` WHERE (`hidden_looks` & 0x02) <> 0;
        INSERT IGNORE INTO `mw_character_appearance_applied` (`guid`, `world`, `slot`, `item`, `hidden`)
            SELECT `guid`, 1, 2, 0, 1 FROM `mod_rowow_identity_character` WHERE (`hidden_looks` & 0x04) <> 0;
        INSERT IGNORE INTO `mw_character_appearance_applied` (`guid`, `world`, `slot`, `item`, `hidden`)
            SELECT `guid`, 1, 14, 0, 1 FROM `mod_rowow_identity_character` WHERE (`hidden_looks` & 0x08) <> 0;
        UPDATE `mod_rowow_identity_character` SET `hidden_looks` = `hidden_looks` & 0xF0 WHERE (`hidden_looks` & 0x0F) <> 0;
    END IF;
END //

DELIMITER ;

CALL `mod_rowow_sql_hidden_looks_to_hidden_slots`();
DROP PROCEDURE IF EXISTS `mod_rowow_sql_hidden_looks_to_hidden_slots`;
