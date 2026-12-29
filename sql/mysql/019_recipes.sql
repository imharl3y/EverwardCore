CREATE TABLE IF NOT EXISTS everward_recipes (
    entity_id BIGINT NOT NULL,
    recipe_id BIGINT NOT NULL,
    has_crafted BIGINT NOT NULL,
    used_count BIGINT NOT NULL,
    resets_at BIGINT NOT NULL,
    PRIMARY KEY (entity_id,recipe_id),
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
) ENGINE=InnoDB;
