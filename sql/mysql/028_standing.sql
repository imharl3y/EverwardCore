CREATE TABLE IF NOT EXISTS everward_standing (
    entity_id BIGINT NOT NULL,
    territory_id BIGINT NOT NULL,
    rank_value BIGINT NOT NULL,
    xp BIGINT NOT NULL,
    PRIMARY KEY (entity_id,territory_id),
    FOREIGN KEY (entity_id) REFERENCES everward_journals(entity_id)
) ENGINE=InnoDB;
