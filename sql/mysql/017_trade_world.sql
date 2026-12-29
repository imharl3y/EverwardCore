CREATE TABLE IF NOT EXISTS everward_trade_world (
    singleton BIGINT PRIMARY KEY CHECK (singleton=1),
    catalog_id VARCHAR(36) NOT NULL
) ENGINE=InnoDB;
