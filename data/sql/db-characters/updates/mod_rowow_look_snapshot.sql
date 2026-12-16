-- MW-DEV4 chunk 18.16 (RO-QUEUE row 15; Integrator ruling 2026-12-15): the Midgard look snapshot (mod-rowow ROWOW_LookSnapshot.cpp).  One row per
-- character: the look of its Ragnarok body as last seen in a Midgard session (the RO form on, on an RO map), the 62 bytes of v1 that the framed
-- character list sends as the character's world 1 look.  Written at the save, the logout and the trip off the RO world; removed with the character.
-- Safe to run twice.
CREATE TABLE IF NOT EXISTS `mod_rowow_look_snapshot` (
	`guid` INT(10) UNSIGNED NOT NULL DEFAULT '0',
	`version` TINYINT(3) UNSIGNED NOT NULL DEFAULT '1',
	`look` VARBINARY(64) NOT NULL,
	`updated_at` INT(10) UNSIGNED NOT NULL DEFAULT '0',
	PRIMARY KEY (`guid`) USING BTREE
);
