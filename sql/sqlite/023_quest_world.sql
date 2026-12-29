CREATE TABLE IF NOT EXISTS everward_quest_world (
    singleton INTEGER PRIMARY KEY CHECK (singleton=1),
    catalog_id TEXT NOT NULL
);
