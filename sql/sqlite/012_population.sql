CREATE TABLE IF NOT EXISTS everward_population (
    singleton INTEGER PRIMARY KEY CHECK (singleton = 1),
    catalog_id TEXT NOT NULL,
    loot_id TEXT NOT NULL,
    next_bag INTEGER NOT NULL
);
