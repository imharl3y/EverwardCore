CREATE TABLE everward_map (
    singleton INTEGER PRIMARY KEY CHECK (singleton = 1),
    asset_ids TEXT NOT NULL
)
