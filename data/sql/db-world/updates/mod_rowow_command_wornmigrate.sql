-- MW-DEV4 chunk R8b-5 (D763): the help row of GM .ro wornmigrate (mod-rowow ROWOW_IdentityScripts.cpp, ROWOW_WornMigration.cpp), so .help ro wornmigrate works.
-- Safe to run twice: its own row only.
DELETE FROM `command` WHERE `name` = 'ro wornmigrate';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('ro wornmigrate', 3, 'Syntax: .ro wornmigrate $characterName|all [dry]\nThe migration of old Ragnarok Online worn sets into the class equipment. With dry: one line per item and a summary (an online character from memory; an offline one from its rows, its places and wear rules checked at login); all dry prints the server''s totals. Without dry: marks the online character (or every online one for all) so its migration runs now; an offline character migrates at its next login. Refused without dry while the Ragnarok classes have no equipment groups (E1 off).');
