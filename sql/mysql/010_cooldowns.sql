CREATE TABLE IF NOT EXISTS everward_cooldowns (
    entity_id BIGINT NOT NULL,
    ability VARCHAR(255) NOT NULL,
    ready_tick BIGINT NOT NULL,
    PRIMARY KEY (entity_id,ability),
    FOREIGN KEY (entity_id) REFERENCES everward_vitals(entity_id)
) ENGINE=InnoDB;
