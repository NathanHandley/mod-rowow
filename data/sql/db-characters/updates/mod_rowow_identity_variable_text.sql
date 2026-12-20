-- An RO identity's character variables (mod-rowow) for the NPC scripts (R7): rAthena's char_reg_num and char_reg_str by name and array
-- index (a string variable's name ends in $ and keeps its text)
-- RO-GSQL (Lane RO 2026-12-20): guarded on information_schema (the module's procedure pattern); safe to run again, a no-op once applied.
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_variable_text`;

DELIMITER //

CREATE PROCEDURE `mod_rowow_gsql_variable_text`()
BEGIN
    IF (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mod_rowow_identity_variable' AND COLUMN_NAME = 'index') = 0 THEN
        ALTER TABLE `mod_rowow_identity_variable`
        	ADD COLUMN `index` INT(10) UNSIGNED NOT NULL DEFAULT '0' AFTER `name`,
        	ADD COLUMN `text` VARCHAR(255) NOT NULL DEFAULT '' AFTER `value`,
        	DROP PRIMARY KEY,
        	ADD PRIMARY KEY (`guid`, `name`, `index`) USING BTREE;
    END IF;
END //

DELIMITER ;

CALL `mod_rowow_gsql_variable_text`();
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_variable_text`;
