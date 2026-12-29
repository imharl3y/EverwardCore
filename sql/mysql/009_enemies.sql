CREATE TABLE IF NOT EXISTS everward_enemies (
    entity_id BIGINT PRIMARY KEY,
    creature VARCHAR(255) NOT NULL,
    enemy_level BIGINT NOT NULL,
    health BIGINT NOT NULL,
    target_id BIGINT NOT NULL,
    attack_ready BIGINT NOT NULL,
    respawn_tick BIGINT NOT NULL,
    weapon_slot BIGINT NOT NULL
) ENGINE=InnoDB;
