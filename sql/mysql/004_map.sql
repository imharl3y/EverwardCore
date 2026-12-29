CREATE TABLE IF NOT EXISTS everward_map (
    singleton BIGINT PRIMARY KEY CHECK (singleton = 1),
    asset_ids VARCHAR(80) NOT NULL
) ENGINE=InnoDB
