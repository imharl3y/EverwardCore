CREATE TABLE IF NOT EXISTS everward_vitals (
    entity_id BIGINT PRIMARY KEY,
    health DOUBLE NOT NULL,
    mana DOUBLE NOT NULL,
    attack_ready BIGINT NOT NULL,
    respawn_tick BIGINT NOT NULL,
    heal_tick BIGINT NOT NULL,
    mana_tick BIGINT NOT NULL,
    kills BIGINT NOT NULL,
    deaths BIGINT NOT NULL,
    home_x DOUBLE NOT NULL,
    home_y DOUBLE NOT NULL,
    home_z DOUBLE NOT NULL,
    FOREIGN KEY (entity_id) REFERENCES everward_characters(entity_id)
) ENGINE=InnoDB;
