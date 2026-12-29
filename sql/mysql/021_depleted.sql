CREATE TABLE IF NOT EXISTS everward_depleted (
    node_id BIGINT PRIMARY KEY,
    ready_tick BIGINT NOT NULL
) ENGINE=InnoDB;
