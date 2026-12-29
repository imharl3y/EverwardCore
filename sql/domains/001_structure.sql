CREATE DATABASE IF NOT EXISTS everward_auth CHARACTER SET utf8mb4 COLLATE utf8mb4_bin;
CREATE DATABASE IF NOT EXISTS everward_characters CHARACTER SET utf8mb4 COLLATE utf8mb4_bin;
CREATE DATABASE IF NOT EXISTS everward_logs CHARACTER SET utf8mb4 COLLATE utf8mb4_bin;
USE everward_auth;
CREATE TABLE IF NOT EXISTS account_writer (id INT PRIMARY KEY CHECK(id=1)) ENGINE=InnoDB;
INSERT IGNORE INTO account_writer VALUES(1);
CREATE TABLE IF NOT EXISTS accounts (
 id BIGINT PRIMARY KEY AUTO_INCREMENT, name VARCHAR(20) CHARACTER SET ascii COLLATE ascii_general_ci UNIQUE NOT NULL,
 owner VARCHAR(32) CHARACTER SET ascii COLLATE ascii_bin UNIQUE NOT NULL,
 salt VARBINARY(64) NOT NULL, hash VARBINARY(64) NOT NULL, created_at BIGINT NOT NULL
) ENGINE=InnoDB;
CREATE TABLE IF NOT EXISTS account_policy (
 account BIGINT PRIMARY KEY, `rank` INT NOT NULL CHECK(`rank` BETWEEN 0 AND 3),
 banned INT NOT NULL DEFAULT 0 CHECK(banned IN (0,1)), suspended_until BIGINT,
 playtime DOUBLE NOT NULL DEFAULT 0, FOREIGN KEY(account) REFERENCES accounts(id)
) ENGINE=InnoDB;
CREATE TABLE IF NOT EXISTS tokens (
 hash BINARY(32) PRIMARY KEY, account BIGINT NOT NULL, expires_at BIGINT NOT NULL,
 FOREIGN KEY(account) REFERENCES accounts(id), INDEX(expires_at)
) ENGINE=InnoDB;
CREATE TABLE IF NOT EXISTS game_leases (
 account BIGINT PRIMARY KEY, token BINARY(32) NOT NULL, lease BINARY(32) UNIQUE NOT NULL,
 expires_at DOUBLE NOT NULL, playing_since DOUBLE,
 FOREIGN KEY(account) REFERENCES accounts(id), FOREIGN KEY(token) REFERENCES tokens(hash) ON DELETE CASCADE
) ENGINE=InnoDB;
CREATE TABLE IF NOT EXISTS operator_tickets (
 ticket BINARY(32) PRIMARY KEY, token BINARY(32) NOT NULL, expires_at DOUBLE NOT NULL,
 FOREIGN KEY(token) REFERENCES tokens(hash) ON DELETE CASCADE
) ENGINE=InnoDB;
CREATE TABLE IF NOT EXISTS login_attempts (
 name_hash BINARY(32) PRIMARY KEY, tries INT NOT NULL, last_try DOUBLE NOT NULL
) ENGINE=InnoDB;
CREATE TABLE IF NOT EXISTS everward_logs.checkpoints (
 id BIGINT PRIMARY KEY AUTO_INCREMENT, recorded_at TIMESTAMP(6) DEFAULT CURRENT_TIMESTAMP(6),
 tick BIGINT NOT NULL, revision BIGINT NOT NULL, entities BIGINT NOT NULL, INDEX(recorded_at)
) ENGINE=InnoDB;
CREATE TABLE IF NOT EXISTS everward_logs.account_events (
 id BIGINT PRIMARY KEY AUTO_INCREMENT, recorded_at TIMESTAMP(6) DEFAULT CURRENT_TIMESTAMP(6),
 event VARCHAR(32) NOT NULL, INDEX(recorded_at)
) ENGINE=InnoDB;
GRANT SELECT, INSERT, UPDATE, DELETE, CREATE, INDEX, ALTER, REFERENCES ON everward_characters.* TO 'everward_world'@'%';
GRANT SELECT (id,owner,created_at) ON everward_auth.accounts TO 'everward_world'@'%';
GRANT SELECT ON everward_auth.account_policy TO 'everward_world'@'%';
GRANT SELECT ON everward_auth.tokens TO 'everward_world'@'%';
GRANT SELECT ON everward_auth.game_leases TO 'everward_world'@'%';
GRANT INSERT ON everward_logs.checkpoints TO 'everward_world'@'%';
GRANT SELECT, INSERT, UPDATE, DELETE ON everward_auth.* TO 'everward_login'@'%';
GRANT INSERT ON everward_logs.account_events TO 'everward_login'@'%';
