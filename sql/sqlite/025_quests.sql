CREATE TABLE IF NOT EXISTS everward_quests (
    entity_id INTEGER NOT NULL,
    quest_id INTEGER NOT NULL,
    active_flag INTEGER NOT NULL,
    completed_flag INTEGER NOT NULL,
    pin_order INTEGER NOT NULL,
    PRIMARY KEY (entity_id,quest_id),
    FOREIGN KEY (entity_id) REFERENCES everward_journals(entity_id)
);
