-- The equipment window's hide buttons (mod-rowow, Nathan 2026-11-18; .ro hidelook): the visual slots whose items aren't drawn on the RO sprite,
-- ROWOW_HIDDEN_LOOK_* bits (upper, middle and lower headgear and garment, then the same four costume slots).  0 (the default) shows them all.  The
-- character's choice, shared by its save slots as autoloot is.  (This file's name sorts after mod_rowow_identity_slot_look_peco_autoloot_regen.sql.)
-- RO-GSQL (Lane RO 2026-12-20): guarded on information_schema (the module's procedure pattern); safe to run again, a no-op once applied.
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_slot_look_peco_autoloot_regen_hidelook`;

DELIMITER //

CREATE PROCEDURE `mod_rowow_gsql_slot_look_peco_autoloot_regen_hidelook`()
BEGIN
    IF (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mod_rowow_identity_character' AND COLUMN_NAME = 'hidden_looks') = 0 THEN
        ALTER TABLE `mod_rowow_identity_character`
        	ADD COLUMN `hidden_looks` TINYINT(3) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The RO visual slots not drawn: ROWOW_HIDDEN_LOOK_* bits';
    END IF;
END //

DELIMITER ;

CALL `mod_rowow_gsql_slot_look_peco_autoloot_regen_hidelook`();
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_slot_look_peco_autoloot_regen_hidelook`;
