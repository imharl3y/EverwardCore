CREATE TABLE IF NOT EXISTS everward_jobs (
    entity_id BIGINT PRIMARY KEY,
    node_id BIGINT NOT NULL,
    due_tick BIGINT NOT NULL,
    tool_uuid VARCHAR(36) NOT NULL,
    origin_x DOUBLE NOT NULL,
    origin_y DOUBLE NOT NULL,
    origin_z DOUBLE NOT NULL,
    fishing BIGINT NOT NULL,
    cast_x DOUBLE NOT NULL,
    cast_y DOUBLE NOT NULL,
    definition_id BIGINT NOT NULL,
    skill_xp BIGINT NOT NULL,
    duration BIGINT NOT NULL,
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
) ENGINE=InnoDB;
