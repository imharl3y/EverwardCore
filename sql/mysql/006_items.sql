CREATE TABLE IF NOT EXISTS everward_items (
    entity_id BIGINT NOT NULL,
    location_kind BIGINT NOT NULL CHECK (location_kind BETWEEN 0 AND 2),
    slot_id BIGINT NOT NULL CHECK (slot_id >= 0),
    instance_uuid VARCHAR(36) NOT NULL UNIQUE,
    definition_id BIGINT NOT NULL CHECK (definition_id > 0),
    quantity BIGINT NOT NULL CHECK (quantity > 0),
    durability BIGINT NOT NULL,
    gear_score BIGINT NOT NULL,
    item_flags BIGINT NOT NULL,
    perk0 BIGINT NOT NULL,
    perk1 BIGINT NOT NULL,
    perk2 BIGINT NOT NULL,
    perk3 BIGINT NOT NULL,
    perk4 BIGINT NOT NULL,
    appearance BIGINT NOT NULL,
    PRIMARY KEY (entity_id, location_kind, slot_id),
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
) ENGINE=InnoDB;
