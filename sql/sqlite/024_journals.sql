CREATE TABLE IF NOT EXISTS everward_journals (
    entity_id INTEGER PRIMARY KEY,
    azoth INTEGER NOT NULL,
    auto_pin TEXT NOT NULL,
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
);
