CREATE TABLE IF NOT EXISTS everward_quest_world (
    singleton BIGINT PRIMARY KEY CHECK (singleton=1),
    catalog_id VARCHAR(80) NOT NULL
) ENGINE=InnoDB;
