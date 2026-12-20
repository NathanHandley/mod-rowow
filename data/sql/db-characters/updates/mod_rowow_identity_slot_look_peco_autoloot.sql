-- Autoloot (mod-rowow, Nathan 2026-11-10; Options > Interface > Ragnarok, .ro autoloot).  1: a monster's drops the character has the loot priority on go
-- straight into its bags when they fit (in a party, to the member the group's loot method picks); 0 (the default): on the ground.  The character's
-- choice, shared by its save slots as the Peco look is.  (This file's name sorts after mod_rowow_identity_slot_look_peco.sql.)
-- RO-GSQL (Lane RO 2026-12-20): guarded on information_schema (the module's procedure pattern); safe to run again, a no-op once applied.
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_slot_look_peco_autoloot`;

DELIMITER //

CREATE PROCEDURE `mod_rowow_gsql_slot_look_peco_autoloot`()
BEGIN
    IF (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mod_rowow_identity_character' AND COLUMN_NAME = 'autoloot') = 0 THEN
        ALTER TABLE `mod_rowow_identity_character`
        	ADD COLUMN `autoloot` TINYINT(3) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'A monster''s drops the character has the loot priority on: 1 into the bags when they fit, 0 on the ground';
    END IF;
END //

DELIMITER ;

CALL `mod_rowow_gsql_slot_look_peco_autoloot`();
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_slot_look_peco_autoloot`;
