CREATE TABLE IF NOT EXISTS everward_recipes (
    entity_id INTEGER NOT NULL,
    recipe_id INTEGER NOT NULL,
    has_crafted INTEGER NOT NULL,
    used_count INTEGER NOT NULL,
    resets_at INTEGER NOT NULL,
    PRIMARY KEY (entity_id,recipe_id),
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
);
