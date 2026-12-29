CREATE TABLE IF NOT EXISTS everward_mastery (
    entity_id BIGINT NOT NULL,
    pool_id BIGINT NOT NULL,
    rank_value BIGINT NOT NULL,
    xp BIGINT NOT NULL,
    slot0 BIGINT NOT NULL,
    slot1 BIGINT NOT NULL,
    slot2 BIGINT NOT NULL,
    purchased TEXT NOT NULL,
    PRIMARY KEY (entity_id,pool_id),
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
) ENGINE=InnoDB;
