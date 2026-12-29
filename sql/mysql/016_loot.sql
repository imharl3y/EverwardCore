CREATE TABLE IF NOT EXISTS everward_loot (
    bag_id BIGINT NOT NULL,
    ordinal_id BIGINT NOT NULL,
    owner_id BIGINT NOT NULL,
    expires_tick BIGINT NOT NULL,
    x DOUBLE NOT NULL,
    y DOUBLE NOT NULL,
    z DOUBLE NOT NULL,
    definition_id BIGINT NOT NULL,
    quantity BIGINT NOT NULL,
    gear_score BIGINT NOT NULL,
    PRIMARY KEY (bag_id,ordinal_id),
    FOREIGN KEY (owner_id) REFERENCES everward_characters(entity_id)
) ENGINE=InnoDB;
