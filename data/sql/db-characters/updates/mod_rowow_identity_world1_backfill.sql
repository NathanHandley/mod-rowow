-- MergedWorlds research 18 chunk 18.3 (MW-DEV; Lane Core): the Midgard identity row of every character with a Ragnarok character.  The core's own backfill
-- (pending characters rev_1797050000000000000) sees only core tables, so a character whose Ragnarok character is only in mod-rowow's records got no
-- world 1 row.  The core writes one at every save for a seated class's world; this covers the rest (characters that don't log in before 18.15's list).
-- World 1 is the core's numbering (MapWorlds: Midgard), never mod_rowow_world_identity's.  Gender = characters.gender (R.6.1, D551; the same as the
-- core's save path, Player::GetNativeGender).  Flags 6 = backfilled + set up.  Runs after the core's file (module updates run after core pending).
-- Additive and safe to run again: INSERT IGNORE, so an existing row is never changed
INSERT IGNORE INTO `mw_character_identity` (`guid`, `world`, `gender`, `flags`)
SELECT DISTINCT c.`guid`, 1, c.`gender`, 6
FROM `characters` c JOIN `mod_rowow_identity_slot` s ON s.`guid` = c.`guid`;

INSERT IGNORE INTO `mw_character_identity` (`guid`, `world`, `gender`, `flags`)
SELECT DISTINCT c.`guid`, 1, c.`gender`, 6
FROM `characters` c JOIN `mod_rowow_class_identity` ci ON ci.`guid` = c.`guid`;
