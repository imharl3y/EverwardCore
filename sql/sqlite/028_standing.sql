CREATE TABLE IF NOT EXISTS everward_standing (
    entity_id INTEGER NOT NULL,
    territory_id INTEGER NOT NULL,
    rank_value INTEGER NOT NULL,
    xp INTEGER NOT NULL,
    PRIMARY KEY (entity_id,territory_id),
    FOREIGN KEY (entity_id) REFERENCES everward_journals(entity_id)
);
