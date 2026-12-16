-- MW-DEV4 chunk 18.16: the help row of GM .ro looksnapshot (mod-rowow ROWOW_IdentityScripts.cpp, ROWOW_LookSnapshot.cpp), so .help ro looksnapshot works.
-- Safe to run twice: its own row only.
DELETE FROM `command` WHERE `name` = 'ro looksnapshot';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('ro looksnapshot', 2, 'Syntax: .ro looksnapshot [$playerName]\nThe Midgard look snapshot of a character (the named one, else the target, else yourself), decoded: version, sex, job, body display, hair style and color, cloth color, and the six look slots (0, 1, 2, 14, 15, 16) with their source (worn, hidden, applied), view key and item. Online: the bytes built now when it is in a Midgard session (the RO form on an RO map), and whether this session''s last write matches the stored row. Always: the stored row the character list sends as its world 1 look.');
