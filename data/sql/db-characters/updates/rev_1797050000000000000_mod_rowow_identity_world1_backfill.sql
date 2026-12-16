-- MergedWorlds research 18 chunk 18.3 (MW-DEV; Lane Core): the Midgard identity row of every character with a Ragnarok character.  The core's own backfill
-- (pending characters rev_1797050000000000000) sees only core tables, so a character whose Ragnarok character is only in mod-rowow's records got no
-- world 1 row.  The core writes one at every save for a seated class's world; this covers the rest (characters that don't log in before 18.15's list).
-- World 1 is the core's numbering (MapWorlds: Midgard), never mod_rowow_world_identity's.  Gender = characters.gender (R.6.1, D551; the same as the
-- core's save path, Player::GetNativeGender).  Flags 6 = backfilled + set up.
-- The file name orders it: the updater sorts every update file of a database by its file name alone (UpdateFetcher::PathCompare), core and module
-- alike, so this file is named after the core's rev_1797050000000000000.sql it needs ('_' sorts after '.') and runs right after it (IDBF-PROOF case 1).
-- A save slot counts only with its identity's row (mod_rowow_identity: written only for an identity that exists, SaveIdentity), so an emptied or
-- placeholder slot gives none; a class record (mod_rowow_class_identity) is a Ragnarok class of the core's class system, so it always counts.
-- Additive and safe to run again: INSERT IGNORE, so an existing row is never changed
INSERT IGNORE INTO `mw_character_identity` (`guid`, `world`, `gender`, `flags`)
SELECT DISTINCT c.`guid`, 1, c.`gender`, 6
FROM `characters` c JOIN `mod_rowow_identity_slot` s ON s.`guid` = c.`guid`
JOIN `mod_rowow_identity` i ON i.`guid` = s.`identity`;

INSERT IGNORE INTO `mw_character_identity` (`guid`, `world`, `gender`, `flags`)
SELECT DISTINCT c.`guid`, 1, c.`gender`, 6
FROM `characters` c JOIN `mod_rowow_class_identity` ci ON ci.`guid` = c.`guid`;
