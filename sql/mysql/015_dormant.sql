CREATE TABLE IF NOT EXISTS everward_dormant (
    entity_id BIGINT PRIMARY KEY,
    health BIGINT NOT NULL,
    respawn_tick BIGINT NOT NULL,
    attack_ready BIGINT NOT NULL,
    waypoint_index BIGINT NOT NULL
) ENGINE=InnoDB;
