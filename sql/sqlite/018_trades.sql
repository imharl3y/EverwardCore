CREATE TABLE IF NOT EXISTS everward_trades (
    entity_id INTEGER NOT NULL,
    skill_id INTEGER NOT NULL,
    rank_value INTEGER NOT NULL,
    xp INTEGER NOT NULL,
    PRIMARY KEY (entity_id,skill_id),
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
);
