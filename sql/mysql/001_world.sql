CREATE TABLE IF NOT EXISTS everward_world (
    singleton BIGINT PRIMARY KEY CHECK (singleton = 1),
    tick BIGINT NOT NULL CHECK (tick >= 0),
    revision BIGINT NOT NULL CHECK (revision >= 0)
) ENGINE=InnoDB;
