-- The carried-set cut (mod-rowow, MW-DEV chunk W3a; MWDevNotes research 19 section 3.4, D588).  One row per Ragnarok identity whose old carried set
-- left mod_rowow_identity.carried_set and mod_rowow_identity_stowed_item: a row here means those are a record of this identity and are never read again
-- (they are kept, never altered or deleted, but with the character).  Written once by the cut (step 1, at a start with ROWOW.CarriedSetCut = 1), in the
-- same transaction as the move; class_id and adopted_at by step 2 (chunk W3b).  New table only: no other table is altered.  Safe to run again (CREATE
-- TABLE IF NOT EXISTS, no data statement).  Never edit this file once it has been applied anywhere: a later change goes in a new file, itself safe to
-- run again
CREATE TABLE IF NOT EXISTS `mod_rowow_identity_carried_migration` (
	`identity` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The identity''s ID (mod_rowow_identity.guid)',
	`guid` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'The character''s GUID',
	`state_found` TINYINT(3) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'carried_set at the cut: 0, 1 or 2',
	`items_moved` SMALLINT(5) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'Rows put into mod_rowow_identity_carried_pending',
	`items_returned` SMALLINT(5) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'State 2: the character''s own put away rows written back to character_inventory',
	`items_left_out` SMALLINT(5) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'Put away rows not moved: no item, another owner, or in another place (logged)',
	`outcome` TINYINT(3) UNSIGNED NOT NULL DEFAULT '0' COMMENT '1 cut whole, 2 cut with rows left out, 3 state 0 with put away rows copied',
	`migrated_at` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'Unix time of the cut',
	`class_id` SMALLINT(5) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'Step 2 (W3b): the Ragnarok class whose inventory adopted the set',
	`adopted_at` INT(10) UNSIGNED NOT NULL DEFAULT '0' COMMENT 'Step 2 (W3b): Unix time, 0 not adopted',
	PRIMARY KEY (`identity`) USING BTREE,
	KEY `idx_guid` (`guid`)
);
