CREATE TABLE IF NOT EXISTS everward_population (
    singleton BIGINT PRIMARY KEY CHECK (singleton = 1),
    catalog_id VARCHAR(36) NOT NULL,
    loot_id VARCHAR(36) NOT NULL,
    next_bag BIGINT NOT NULL
) ENGINE=InnoDB;
