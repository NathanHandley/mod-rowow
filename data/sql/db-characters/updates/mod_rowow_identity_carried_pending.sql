-- A Ragnarok identity's carried set that left the old tables at the carried-set cut (mod-rowow, MW-DEV chunk W3a; MWDevNotes research 19 section 3.4)
-- and waits for its class's inventory (step 2, chunk W3b).  The old put away table's shape: bag 255 with slot 19-22 a bag place and 23-38 a backpack
-- place, bag 19-22 a place inside the bag at that bag place.  The items keep their item_instance rows and guids.  This module's own table: a row goes
-- when its item is adopted, or with its identity (a reset, a character delete).  New table only: no other table is altered.  Safe to run again
-- (CREATE TABLE IF NOT EXISTS, no data statement).  Never edit this file once it has been applied anywhere: a later change goes in a new file, itself
-- safe to run again
CREATE TABLE IF NOT EXISTS `mod_rowow_identity_carried_pending` (
	`identity` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The identity''s ID (mod_rowow_identity.guid)',
	`item` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'item_instance guid',
	`bag` TINYINT(3) UNSIGNED NOT NULL DEFAULT '0' COMMENT '255 the backpack and the bag places, 19-22 the bag at that place',
	`slot` TINYINT(3) UNSIGNED NOT NULL DEFAULT '0',
	PRIMARY KEY (`item`) USING BTREE,
	KEY `idx_identity` (`identity`)
);
