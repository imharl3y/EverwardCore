CREATE TABLE IF NOT EXISTS everward_participants (
    entity_id BIGINT PRIMARY KEY,
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
) ENGINE=InnoDB;
