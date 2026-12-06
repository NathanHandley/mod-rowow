-- A character's Ragnarok classes and the identity each one plays (mod-rowow, MW-DEV stage 10 chunk 10.3; MWDevNotes research 15 section 3.2).  A Ragnarok
-- class is a class of the core's class system (mw_class, world 1: the end of a job line); its record (mw_character_class, class_key = class_id) says
-- which class and how far, and the identity linked here keeps the build and is the one played.  The identity's rows stay in the identity tables, keyed
-- by its ID: a save slot's (mod_rowow_identity_slot) or, for a class taken with no identity on its line, one of its own from 2147483648 up in no save
-- slot.  An identity with no row here is unaligned and plays as before.  New table only: no other table is altered
CREATE TABLE IF NOT EXISTS `mod_rowow_class_identity` (
	`guid` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The character''s GUID',
	`class_id` SMALLINT(5) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'mw_class.class_id of world 1: the rAthena job id of the line''s end',
	`identity` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The identity''s ID, its rows'' guid',
	`linked_at` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'Unix time',
	`source` TINYINT(3) UNSIGNED NOT NULL DEFAULT '0' COMMENT '1 the fill at a login, 2 a class taken new, 3 a class taken: an unaligned identity adopted',
	PRIMARY KEY (`guid`, `class_id`) USING BTREE,
	UNIQUE KEY `identity` (`identity`)
);
