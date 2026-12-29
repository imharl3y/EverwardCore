CREATE TABLE IF NOT EXISTS everward_actors (
    entity_id INTEGER PRIMARY KEY,
    home_x REAL NOT NULL,
    home_y REAL NOT NULL,
    home_z REAL NOT NULL,
    yaw REAL NOT NULL,
    intent INTEGER NOT NULL,
    waypoint_index INTEGER NOT NULL,
    due_tick INTEGER NOT NULL
);
