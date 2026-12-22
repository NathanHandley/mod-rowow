-- Which carried set an RO identity's character has on it (mod-rowow): 0 none set apart yet (an identity from before, its RO items mixed in with the
-- character's), 1 the character's own, 2 the RO form's.  The other one is in mod_rowow_identity_stowed_item
-- RO-GSQL (Lane RO 2026-12-20): guarded on information_schema (the module's procedure pattern); safe to run again, a no-op once applied.
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_carried_set`;

DELIMITER //

CREATE PROCEDURE `mod_rowow_gsql_carried_set`()
BEGIN
    IF (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mod_rowow_identity' AND COLUMN_NAME = 'carried_set') = 0 THEN
        ALTER TABLE `mod_rowow_identity` ADD COLUMN `carried_set` TINYINT(3) UNSIGNED NOT NULL DEFAULT '0' COMMENT '0 none apart yet, 1 the character''s, 2 the form''s';
    END IF;
END //

DELIMITER ;

CALL `mod_rowow_gsql_carried_set`();
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_carried_set`;
