CREATE TABLE IF NOT EXISTS everward_dormant (
    entity_id INTEGER PRIMARY KEY,
    health INTEGER NOT NULL,
    respawn_tick INTEGER NOT NULL,
    attack_ready INTEGER NOT NULL,
    waypoint_index INTEGER NOT NULL
);
