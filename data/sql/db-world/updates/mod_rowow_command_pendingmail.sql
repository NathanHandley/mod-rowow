-- MW-DEV4 O-295 (2), TODO T749/T843: the help row of GM .ro pendingmail (mod-rowow ROWOW_IdentityScripts.cpp), so .help ro pendingmail works.
-- Safe to run twice: its own row only.
DELETE FROM `command` WHERE `name` = 'ro pendingmail';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('ro pendingmail', 3, 'Syntax: .ro pendingmail $characterName\nMails an offline character''s waiting Ragnarok Online items (the carried-set rows not adopted yet) to the character itself, 12 per mail, so a player dump keeps them. Rows that cannot be adopted stay, and their identity is marked adopted. Refused while the character is online.');
