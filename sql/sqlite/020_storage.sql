CREATE TABLE IF NOT EXISTS everward_storage (
    entity_id INTEGER NOT NULL,
    settlement TEXT NOT NULL,
    slot_id INTEGER NOT NULL,
    instance_uuid TEXT NOT NULL UNIQUE,
    definition_id INTEGER NOT NULL,
    quantity INTEGER NOT NULL,
    durability INTEGER NOT NULL,
    gear_score INTEGER NOT NULL,
    item_flags INTEGER NOT NULL,
    perk0 INTEGER NOT NULL,
    perk1 INTEGER NOT NULL,
    perk2 INTEGER NOT NULL,
    perk3 INTEGER NOT NULL,
    perk4 INTEGER NOT NULL,
    appearance INTEGER NOT NULL,
    PRIMARY KEY (entity_id,settlement,slot_id),
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
);
