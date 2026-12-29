CREATE TABLE IF NOT EXISTS everward_achievements (
    entity_id BIGINT NOT NULL,
    achievement VARCHAR(255) NOT NULL,
    PRIMARY KEY (entity_id,achievement),
    FOREIGN KEY (entity_id) REFERENCES everward_journals(entity_id)
) ENGINE=InnoDB;
