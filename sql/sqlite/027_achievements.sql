CREATE TABLE IF NOT EXISTS everward_achievements (
    entity_id INTEGER NOT NULL,
    achievement TEXT NOT NULL,
    PRIMARY KEY (entity_id,achievement),
    FOREIGN KEY (entity_id) REFERENCES everward_journals(entity_id)
);
