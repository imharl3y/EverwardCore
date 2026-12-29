CREATE TABLE IF NOT EXISTS everward_loot (
    bag_id INTEGER NOT NULL,
    ordinal_id INTEGER NOT NULL,
    owner_id INTEGER NOT NULL,
    expires_tick INTEGER NOT NULL,
    x REAL NOT NULL,
    y REAL NOT NULL,
    z REAL NOT NULL,
    definition_id INTEGER NOT NULL,
    quantity INTEGER NOT NULL,
    gear_score INTEGER NOT NULL,
    PRIMARY KEY (bag_id,ordinal_id),
    FOREIGN KEY (owner_id) REFERENCES everward_characters(entity_id)
);
