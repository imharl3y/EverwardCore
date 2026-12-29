CREATE TABLE IF NOT EXISTS everward_quest_tasks (
    entity_id INTEGER NOT NULL,
    quest_id INTEGER NOT NULL,
    task_index INTEGER NOT NULL,
    progress_value INTEGER NOT NULL,
    PRIMARY KEY (entity_id,quest_id,task_index),
    FOREIGN KEY (entity_id,quest_id) REFERENCES everward_quests(entity_id,quest_id)
);
