CREATE TABLE IF NOT EXISTS everward_trades (
    entity_id BIGINT NOT NULL,
    skill_id BIGINT NOT NULL,
    rank_value BIGINT NOT NULL,
    xp BIGINT NOT NULL,
    PRIMARY KEY (entity_id,skill_id),
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
) ENGINE=InnoDB;
