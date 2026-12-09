-- A character's identity override mode (mod-rowow, MW-DEV chunk 18.32; MWDevNotes research 18 R4.6, D748).  One row per character that shows its
-- picked identities only out of combat; no row is Always (the pick shows in combat too).  The picks themselves are mod_rowow_world_identity's.
-- Keyed by the character's GUID, never by a Ragnarok identity's ID.  New table only: no other table is altered.  Safe to run again (CREATE TABLE
-- IF NOT EXISTS, no data statement).  Applied before the binary that reads it starts, as every module characters table.  A missing table: the
-- server checks for it once at the start (one error line) and then never names it, so every mode is Always and .identity mode is refused (a query
-- naming a missing table would abort the server).  Never edit this file once it has been applied anywhere: a later change goes in a new file,
-- itself safe to run again.  (This file's name sorts after mod_rowow_world_identity.sql.)
CREATE TABLE IF NOT EXISTS `mod_rowow_world_identity_mode` (
	`guid` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The character''s GUID',
	`mode` TINYINT(3) UNSIGNED NOT NULL DEFAULT '1' COMMENT '1 only out of combat (0 Always is never stored: no row)',
	PRIMARY KEY (`guid`) USING BTREE
);
