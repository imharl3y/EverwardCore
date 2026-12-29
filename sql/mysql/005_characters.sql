CREATE TABLE IF NOT EXISTS everward_characters (
    entity_id BIGINT PRIMARY KEY CHECK (entity_id > 0),
    character_uuid VARCHAR(36) NOT NULL UNIQUE,
    owner_key VARCHAR(32) NOT NULL,
    account_ref VARCHAR(40) NOT NULL,
    xp BIGINT NOT NULL CHECK (xp >= 0),
    rested_xp BIGINT NOT NULL CHECK (rested_xp >= 0),
    copper BIGINT NOT NULL CHECK (copper >= 0),
    constitution BIGINT NOT NULL CHECK (constitution BETWEEN 0 AND 495),
    focus_points BIGINT NOT NULL CHECK (focus_points BETWEEN 0 AND 495),
    strength_points BIGINT NOT NULL CHECK (strength_points BETWEEN 0 AND 495),
    dexterity BIGINT NOT NULL CHECK (dexterity BETWEEN 0 AND 495),
    intelligence BIGINT NOT NULL CHECK (intelligence BETWEEN 0 AND 495),
    has_reset BIGINT NOT NULL CHECK (has_reset IN (0,1))
) ENGINE=InnoDB;
