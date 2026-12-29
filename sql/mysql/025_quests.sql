CREATE TABLE IF NOT EXISTS everward_quests (
    entity_id BIGINT NOT NULL,
    quest_id BIGINT NOT NULL,
    active_flag BIGINT NOT NULL,
    completed_flag BIGINT NOT NULL,
    pin_order BIGINT NOT NULL,
    PRIMARY KEY (entity_id,quest_id),
    FOREIGN KEY (entity_id) REFERENCES everward_journals(entity_id)
) ENGINE=InnoDB;
