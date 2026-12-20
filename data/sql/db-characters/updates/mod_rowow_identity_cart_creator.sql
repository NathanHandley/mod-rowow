-- Who made a cart item (a forged weapon, a brewed potion), which the item's ITEM_FIELD_CREATOR holds in the bags (rAthena's card[2] and card[3])
-- RO-GSQL (Lane RO 2026-12-20): guarded on information_schema (the module's procedure pattern); safe to run again, a no-op once applied.
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_cart_creator`;

DELIMITER //

CREATE PROCEDURE `mod_rowow_gsql_cart_creator`()
BEGIN
    IF (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mod_rowow_identity_cart' AND COLUMN_NAME = 'creator') = 0 THEN
        ALTER TABLE `mod_rowow_identity_cart` ADD COLUMN `creator` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'guid of its maker';
    END IF;
END //

DELIMITER ;

CALL `mod_rowow_gsql_cart_creator`();
DROP PROCEDURE IF EXISTS `mod_rowow_gsql_cart_creator`;
