-- A character's viewer setting "Hide other worlds' identities" (mod-rowow, MW-DEV4 chunk 18.32b; MWDevNotes research 18 R4.6, D749-D752, D37).  One
-- row per character that hides other players' identities from other worlds (it sees them in the map's world's own look); no row is off.  Keyed
-- by the character's GUID, never by a Ragnarok identity's ID.  New table only: no other table is altered.  Safe to run again (CREATE TABLE IF NOT
-- EXISTS, no data statement).  Applied before the binary that reads it starts, as every module characters table.  A missing table: the server
-- checks for it once at the start (one error line) and then never names it, so nobody hides and .identity hideothers is refused (a query naming
-- a missing table would abort the server).  Never edit this file once it has been applied anywhere: a later change goes in a new file, itself
-- safe to run again.
CREATE TABLE IF NOT EXISTS `mod_rowow_world_identity_hide` (
	`guid` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The character''s GUID',
	`hide` TINYINT(3) UNSIGNED NOT NULL DEFAULT '1' COMMENT '1 hides other worlds'' identities (0, off, is never stored: no row)',
	PRIMARY KEY (`guid`) USING BTREE
);
