CREATE TABLE IF NOT EXISTS everward_actors (
    entity_id BIGINT PRIMARY KEY,
    home_x DOUBLE NOT NULL,
    home_y DOUBLE NOT NULL,
    home_z DOUBLE NOT NULL,
    yaw DOUBLE NOT NULL,
    intent BIGINT NOT NULL,
    waypoint_index BIGINT NOT NULL,
    due_tick BIGINT NOT NULL
) ENGINE=InnoDB;
