-- Fame points (rAthena's char.fame): the Blacksmith, Alchemist and Taekwon rankings
-- RO-GSQL (Lane RO 2026-12-20): guarded on information_schema (the module's procedure pattern); safe to run again, a no-op once applied.
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_fame`;

DELIMITER //

CREATE PROCEDURE `mod_rowow_gsql_fame`()
BEGIN
    IF (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mod_rowow_identity' AND COLUMN_NAME = 'fame') = 0 THEN
        ALTER TABLE `mod_rowow_identity` ADD COLUMN `fame` INT(10) NOT NULL DEFAULT '0' COMMENT 'status.fame';
    END IF;
END //

DELIMITER ;

CALL `mod_rowow_gsql_fame`();
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_fame`;
