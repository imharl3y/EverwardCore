CREATE TABLE IF NOT EXISTS everward_jobs (
    entity_id INTEGER PRIMARY KEY,
    node_id INTEGER NOT NULL,
    due_tick INTEGER NOT NULL,
    tool_uuid TEXT NOT NULL,
    origin_x REAL NOT NULL,
    origin_y REAL NOT NULL,
    origin_z REAL NOT NULL,
    fishing INTEGER NOT NULL,
    cast_x REAL NOT NULL,
    cast_y REAL NOT NULL,
    definition_id INTEGER NOT NULL,
    skill_xp INTEGER NOT NULL,
    duration INTEGER NOT NULL,
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
);
