-- MW-DEV4 chunk R8b-5 (D763; scratch/lane/r8b5/R8b-5-PLAN.md section 8, design check S5): the worn-gear migration's audit (mod-rowow
-- ROWOW_WornMigration.cpp).  One row per old world-1 worn item (character_world_item kind 0, world 1, set_key = identity), its LAST outcome:
-- 1 into the class equipment (the core inbox), 2 to the bags, 3 mailed (closed class), 4 left in its row (a fault), 5 waiting (bags full).  Written with
-- ON DUPLICATE KEY UPDATE; a character delete removes its rows.  The kind 0 rows themselves are the truth; this is the record (C4).
-- Safe to run twice: CREATE TABLE IF NOT EXISTS, no data statement.  It reads no core pending table, so no core stem in its name (T693)
CREATE TABLE IF NOT EXISTS `mod_rowow_identity_worn_migration` (
	`item` INT(10) UNSIGNED NOT NULL,
	`guid` INT(10) UNSIGNED NOT NULL DEFAULT '0',
	`identity` INT(10) UNSIGNED NOT NULL DEFAULT '0',
	`class_id` SMALLINT(5) UNSIGNED NOT NULL DEFAULT '0',
	`from_slot` TINYINT(3) UNSIGNED NOT NULL DEFAULT '0',
	`entry` INT(10) UNSIGNED NOT NULL DEFAULT '0',
	`grp` TINYINT(3) UNSIGNED NOT NULL DEFAULT '255',
	`outcome` TINYINT(3) UNSIGNED NOT NULL DEFAULT '0',
	`reason` VARCHAR(64) NOT NULL DEFAULT '',
	`done_at` INT(10) UNSIGNED NOT NULL DEFAULT '0',
	PRIMARY KEY (`item`) USING BTREE,
	KEY `idx_guid` (`guid`),
	KEY `idx_identity` (`identity`)
);
