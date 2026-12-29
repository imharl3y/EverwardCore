# EverwardCore database layout

The C++ world uses one InnoDB schema, `everward_world`. The application separates login, character state and content, but only the changing world and character state currently live in MySQL. The server loads a checkpoint into memory and simulates at 30 Hz. MySQL is outside the per-frame movement loop.

## Where to look

Each name in this table has the prefix `everward_`. The [SQL migrations](../sql/mysql/) define all keys and types.

| Area | Tables | Contents |
| --- | --- | --- |
| Checkpoint | world, map, entities, migrations | Clock, revision, map identity, names, positions and schema history |
| Character | characters, items, mastery, vitals | Owner binding, experience, attributes, coins, inventory, equipment, skills, hotbar and health |
| Combat | enemies, cooldowns, impacts | Enemy state, timers and pending hits |
| Population | population, participants, actors, dormant, loot | Spawn state, participants, active and sleeping actors, personal drops |
| Professions | trade_world, trades, recipes, storage, depleted, jobs | Catalog binding, skill progression, known recipes, settlement slots, resource timers and work in progress |
| Quest progression | quest_world, journals, quests, quest_tasks, achievements, standing | Catalog binding, journal preferences, quest status, objectives and reputation |

### Character relationships

```mermaid
flowchart LR
  Login["SQLite login and permissions"] -. "owner_key + account_ref" .-> C["characters"]
  E["entities"] -. "id = entity_id" .-> C
  C --> I["items and storage"]
  C --> M["mastery"]
  C --> V["vitals"]
  V --> B["cooldowns and impacts"]
  C --> T["trades, recipes and jobs"]
  C --> P["participants and loot"]
  C --> J["journals"]
  J --> Q["quests"]
  Q --> O["quest_tasks"]
  J --> A["achievements and standing"]
```

Solid lines group foreign key relationships. Dashed lines are checks in application code. Items have instance UUIDs and definition IDs. A storage slot is keyed by character, settlement and slot. The account database remains authoritative for ownership checks, login policy and leases. It contains no MySQL password.

The world clock and profile changes commit together. A revision check prevents an older writer from replacing a newer checkpoint. The current writer replaces the entity position table and skips unchanged profiles and inventories. The launcher allows one local world session at a time. Client sessions checkpoint on a validated safe leave. The separate continuous server mode uses its own timer. Do not run both writers against one schema.

## How this compares to the three-database design

| Responsibility | Current implementation | Remaining work |
| --- | --- | --- |
| Auth | Host SQLite accounts, permissions, tokens and leases | Separate auth service or schema with a tested migration that preserves identity and revocation |
| Characters | Tables inside the MySQL world schema | Isolate character writes, including item transfers, without breaking transaction boundaries |
| World | Mutable entities and population in MySQL, static content in local rule catalogs and spatial files | Introduce versioned content tables where editing and querying help. Keep large geometry in streamed files |

The client still uses a private SQLite application queue, inventory display metadata and a local copy of preferences and territory discoveries. Publishing that copy is separate from the MySQL checkpoint. A table in the database does not establish that the corresponding client UI or command is wired up.

## Start or migrate a private host

1. Build with `EVERWARD_MYSQL=ON` and a MySQL-compatible C connector. On Windows provide `MYSQL_INCLUDE_DIR` and `MYSQL_LIBRARY` to CMake and place the matching runtime DLL beside worldserver.exe.
2. Restrict `var/mysql` to the local host user and system. For a new instance create independent random passwords in `root.secret` and `world.secret` there. Keep existing secrets for an existing volume. Create `connection.local.json` with host `127.0.0.1`, numeric port `13306`, user and database `everward_world`, and password matching `world.secret`. Keep these private files outside Git.
3. Run `docker compose -f compose.world.yaml up -d --wait`. The service binds to loopback. Its named volume survives container replacement. Back up the database and the local profile separately.
4. Prepare a private config beside the SQLite config. Set `backend=mysql`, remove the database line and retain paths to accounts, map and rules. For CLI operations supply the five `EVERWARD_MYSQL_*` variables described in the [README](../README.md). The launcher supplies them to the native process from the connection file.
5. Run the server with `--config configs/mysql-stage.local.conf --sql sql --migrate`. For the initial import use the same options followed by `--seed-sqlite PATH` with a closed copy of the native SQLite world. Use an offline checkpoint with no participants. Repeating the seed verifies identical state and refuses a different existing checkpoint. Never pass the Python world as a native seed.
6. Verify `--status` and place the tested config at `configs/mysql.local.conf` to activate the [launcher](client-world.md). The Python baseline and the MySQL world progress independently.

For an isolated verification use `tests/native_gateway.py EXE sql --mysql` and `tests/client_gateway.py EXE --mysql` with **different empty disposable schemas** and test-only credentials. Use database names starting with `check_`. The second test additionally requires the private host checkout. Neither suite belongs on the live database.
