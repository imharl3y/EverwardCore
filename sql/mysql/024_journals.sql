CREATE TABLE IF NOT EXISTS everward_journals (
    entity_id BIGINT PRIMARY KEY,
    azoth BIGINT NOT NULL,
    auto_pin VARCHAR(64) NOT NULL,
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
) ENGINE=InnoDB;
