CREATE TABLE IF NOT EXISTS everward_world (
    singleton INTEGER PRIMARY KEY CHECK (singleton = 1),
    tick INTEGER NOT NULL CHECK (tick >= 0),
    revision INTEGER NOT NULL CHECK (revision >= 0)
) STRICT;
