CREATE TABLE IF NOT EXISTS everward_participants (
    entity_id INTEGER PRIMARY KEY,
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
);
