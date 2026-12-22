-- The options an RO identity keeps (mod-rowow): rAthena's status.option, saved with the character (char.option): a Knight's or Crusader's Peco (OPTION_RIDING 0x20)
-- RO-GSQL (Lane RO 2026-12-20): guarded on information_schema (the module's procedure pattern); safe to run again, a no-op once applied.
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_option`;

DELIMITER //

CREATE PROCEDURE `mod_rowow_gsql_option`()
BEGIN
    IF (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mod_rowow_identity' AND COLUMN_NAME = 'option') = 0 THEN
        ALTER TABLE `mod_rowow_identity` ADD COLUMN `option` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'rAthena status.option (OPTION_RIDING)' AFTER `in_form`;
    END IF;
END //

DELIMITER ;

CALL `mod_rowow_gsql_option`();
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_option`;
