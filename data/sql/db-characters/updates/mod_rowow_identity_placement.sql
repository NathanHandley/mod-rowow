-- Ragnarok identities placed on classes at login while the save slots still exist (mod-rowow, MW-DEV chunk R1; MWDevNotes research 15e sections 3
-- and 4).  One row per identity: the character it belongs to (the identity -> character index: an identity in no save slot and with no class link,
-- after a GM's .ro placement unlink, is found only here), its last outcome and why.  New table only: no other table is altered, and the placement
-- never writes mod_rowow_identity_slot or mod_rowow_identity_character.slot.  Safe to run again (CREATE TABLE IF NOT EXISTS, no data statement).  Never
-- edit this file once it has been applied anywhere: a later change goes in a new file, itself safe to run again
CREATE TABLE IF NOT EXISTS `mod_rowow_identity_placement` (
	`identity` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The identity''s ID (mod_rowow_identity.guid)',
	`guid` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The character''s GUID',
	`outcome` TINYINT(3) UNSIGNED NOT NULL DEFAULT '0' COMMENT '1 placed, 2 linked before, 3 waits: no open line, 4 waits: no roles or alignment, 5 waits: lines held by other identities, 6 waits: job on no line, 7 not made, 8 GM linked, 9 GM unlinked',
	`class_id` SMALLINT(5) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'mw_class.class_id of world 1, 0 none',
	`job` SMALLINT(5) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The job as seen',
	`base_level` SMALLINT(5) UNSIGNED NOT NULL DEFAULT '0',
	`job_level` SMALLINT(5) UNSIGNED NOT NULL DEFAULT '0',
	`step` TINYINT(3) NOT NULL DEFAULT '-1' COMMENT 'The step of the job''s adult job on its lines, -1 on none',
	`advjob` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The Valkyrie''s ADVJOB memo, 0 none',
	`reason` VARCHAR(255) NOT NULL DEFAULT '',
	`updated_at` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'Unix time',
	`changed_by` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT '0 the pass at login, else the GM''s account ID',
	PRIMARY KEY (`identity`) USING BTREE,
	KEY `guid` (`guid`)
);
