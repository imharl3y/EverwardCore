CREATE TABLE IF NOT EXISTS everward_storage (
    entity_id BIGINT NOT NULL,
    settlement VARCHAR(32) NOT NULL,
    slot_id BIGINT NOT NULL,
    instance_uuid VARCHAR(36) NOT NULL UNIQUE,
    definition_id BIGINT NOT NULL,
    quantity BIGINT NOT NULL,
    durability BIGINT NOT NULL,
    gear_score BIGINT NOT NULL,
    item_flags BIGINT NOT NULL,
    perk0 BIGINT NOT NULL,
    perk1 BIGINT NOT NULL,
    perk2 BIGINT NOT NULL,
    perk3 BIGINT NOT NULL,
    perk4 BIGINT NOT NULL,
    appearance BIGINT NOT NULL,
    PRIMARY KEY (entity_id,settlement,slot_id),
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
) ENGINE=InnoDB;
