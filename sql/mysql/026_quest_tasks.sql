CREATE TABLE IF NOT EXISTS everward_quest_tasks (
    entity_id BIGINT NOT NULL,
    quest_id BIGINT NOT NULL,
    task_index BIGINT NOT NULL,
    progress_value BIGINT NOT NULL,
    PRIMARY KEY (entity_id,quest_id,task_index),
    FOREIGN KEY (entity_id,quest_id) REFERENCES everward_quests(entity_id,quest_id)
) ENGINE=InnoDB;
