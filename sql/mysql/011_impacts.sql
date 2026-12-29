CREATE TABLE IF NOT EXISTS everward_impacts (
    ordinal_id BIGINT PRIMARY KEY,
    source_id BIGINT NOT NULL,
    target_id BIGINT NOT NULL,
    due_tick BIGINT NOT NULL,
    pool_id BIGINT NOT NULL,
    weapon_slot BIGINT NOT NULL,
    damage BIGINT NOT NULL,
    reach DOUBLE NOT NULL,
    threshold_value DOUBLE NOT NULL,
    bonus DOUBLE NOT NULL,
    FOREIGN KEY (source_id) REFERENCES everward_vitals(entity_id),
    FOREIGN KEY (target_id) REFERENCES everward_enemies(entity_id)
) ENGINE=InnoDB;
