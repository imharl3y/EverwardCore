# EverwardCore 0.7

EverwardCore is a standalone C++23 simulation. The C++ process listens on no network ports and needs no game client, packet captures or recordings. The private desktop launcher defaults to the native simulation and offers a separate Python baseline. See [client coverage](docs/client-world.md#client-coverage) for the current limits. The two worlds have separate databases and progress never syncs between them.

For a fresh clone, start with [Build from source](#build-from-source) or [Docker](#docker). The Windows launcher is included. Executables and private world data stay local.

> **Local development files** — Git ignores the root `tests/` and `tools/` folders. The standalone server builds and runs without them. The private launcher, export scripts and test commands below need the matching local files. Back up both folders before updating a checkout that previously tracked them.

For an existing local host checkout, [Play-EverwardCore.bat](Play-EverwardCore.bat) opens the [saved C++ client world](docs/client-world.md). The desktop launcher can use the same server with its existing login. See [MySQL layout and migration](docs/mysql-world.md). Python still handles startup, sign-in and the original client's network transport.

## Try the Windows build

Open PowerShell in the EverwardCore directory or the extracted Windows package.

```powershell
.\Start-EverwardCore.bat --status
.\Start-EverwardCore.bat --run-for 10
.\Start-EverwardCore.bat --status
```

Double-click **Start-EverwardCore.bat** to run continuously. Press Ctrl+C to stop. The last successful save emits `world.saved`. The source tree uses `build-win/Release/worldserver.exe` and the package uses `bin/worldserver.exe`. The Windows build uses the Windows SQLite library and needs the matching x64 MSVC runtime.

A fresh install starts empty. To seed from a backup, import **before** running the clock. For a separate experiment use a local config with a unique database path. Paths inside a config are relative to that file.

```powershell
@('backend=sqlite','database=../var/demo.sqlite') | Set-Content -Encoding ascii configs/demo.local.conf
$cfg = 'configs/demo.local.conf'
.\Start-EverwardCore.bat --config $cfg --spawn 101 Scout 255 0 2
.\Start-EverwardCore.bat --config $cfg --velocity 101 2 0 0 30
.\Start-EverwardCore.bat --config $cfg --region 1 0
.\Start-EverwardCore.bat --config $cfg --nearby 257 0 2 1
.\Start-EverwardCore.bat --config $cfg --despawn 101
```

The scout travels two metres in 30 ticks and crosses a region boundary. Both queries should find it at (257, 0, 2). For all commands run `--help`. Use one writer per database. Stop continuous simulation before issuing another mutation. Queries read the last committed checkpoint. Startup applies migrations even for `--status`. By default the database is `var/everward.sqlite` and JSON lines go to stdout. To log to disk, set `log=../var/worldserver.jsonl`.

## Phase boundaries

| Phase | Delivered | Where to look |
| --- | --- | --- |
| 0 | Baseline archive, SQLite online backups, hash checks and temporary restore rehearsal | tools/baseline.py |
| 1 | CMake build, validated configuration, structured logging, console entry point and tests | src/common, src/worldserver, tests |
| 2 | SQLite and optional MySQL drivers, ordered migrations, transactional checkpoints and stale writer detection | src/database, sql |
| 3 | Single-owner world, deterministic stepping, real-time clock, entity creation and removal, movement and spatial queries | src/game |
| 4 | Ground movement, gravity, jumping, swept collision, streamed terrain and static geometry, per-observer visibility | src/game, tests/physics.py |
| 5 | Account-owned characters, persistent inventory, equipment and attributes | src/worldserver/Characters.cpp, src/game, src/database/Profiles.cpp |
| 6 | PvE combat, direct abilities, mastery, health, death and respawn | src/game/Combat.cpp, src/database/BattleStore.cpp, tests/combat.py |
| 7 | Population streaming, navigation, enemy decisions, respawns and personal loot | src/game/Encounters.cpp, src/game/Decisions.cpp, tests/encounters.py |

The design follows TrinityCore's separation of common utilities, persistence, game logic and a thin worldserver executable. The schema and implementation are independent. The build, default linear world and automated tests need no external game assets.

The scheduler runs at 30 Hz with up to five catch-up steps per update. Continuous mode reports dropped steps and saves every five seconds and on orderly shutdown. Each save replaces the full population in a transaction. Regions are 256 m squares in XY. Radius queries use XYZ. The catch-up limit, region size and save interval are implementation choices. Position, identity and world tick persist. Velocity resets at process exit. The local account service handles login. The C++ server validates sessions for its CLI. The client gateway checkpoints on an authenticated safe logout. Use `--preview` with the client launcher for a disposable session.

## Phase 9 quests and dialogue

See the [quest guide](docs/quests.md) for private rule exports, commands and coverage. Set `quests=on` in a separate Phase 9 world with trades enabled. Enter the simulation, locate a speaker with `npcs`, then use `talk` to see the topics and quests available to that character. Journal commands use the same owner session as combat and trades. Migrations 023–028 save objective progress, pins, completion history, achievements, Azoth and standing alongside inventory and XP.

The native console operates on a separate save. Catalog counts include mission templates, gated quests and objectives with unsupported tasks. A fresh level-one character can speak to NPCs but has no verified starting quest in the current export.

## Phase 8 trade skills

See the [trade guide](docs/trades.md) for setup, commands, tests and limits. Set `trades=on` in a separate population world with local rule exports. Use `tools/character.py` for owner-authorized gathering, skinning, ordinary fishing, crafting, refining and settlement storage. Migrations 017–022 save trade XP, recipe history, local storage, reservations and regrowth deadlines. A timed job survives a restart. Moving, leaving or dying interrupts it.

The helper selects the newest compatible local configuration. Use the same configuration for manual ticks.

## Phase 7 population

Run `ctest --test-dir build-win -C Release -R "population|navigation|loot|encounters" --output-on-failure` for a complete synthetic encounter. This covers detection, pursuit, evading an incoming blow, defeating an enemy, claiming a personal bag, unloading the area, returning and respawning. The test client is the native CLI.

### Prepare local data

In the nested checkout, use a fresh directory and independent database. Start with the Phase 6 rules described below. These commands read the existing converted files and local datasheets. Keep game data and account files outside Git.

```powershell
$py = '..\.venv-win\Scripts\python.exe'
$rules = 'var/phase7-rules'
New-Item -ItemType Directory $rules
Copy-Item var/phase6-rules/*.json,var/phase6-rules/mastery.sqlite,var/phase6-rules/ability-rules.sqlite -Destination $rules
Copy-Item ../data/local/geometry/loot.json -Destination $rules
& $py -B tools/population_rules.py "$rules/population.sqlite"
```

Save the following settings in `configs/phase7.local.conf` and include your Phase 4 terrain and scene settings for physical navigation. Without a map, movement uses straight lines. Set `$b` to your closed backup directory and run the import once before advancing this new world. For an empty test world you can create a character instead.

```ini
backend=sqlite
database=../var/phase7.sqlite
accounts=../../data/local/accounts.sqlite
levels=../var/phase7-rules/levels.json
equipment=../var/phase7-rules/equipment.json
combat=../var/phase7-rules
population=on
```

```powershell
$cfg = 'configs/phase7.local.conf'
.\Start-EverwardCore.bat --config $cfg --import-characters "$b\terrain-world.sqlite"
.\Start-EverwardCore.bat --config $cfg --status
& $py -B tools/character.py characters
```

### Play through the native console

Select your character ID. **Participation persists until you leave.** An entered character remains a possible target whenever the operator advances the clock, including after a restart. An imported character starts outside the population simulation. The helper prompts for sign-in on each request. Use one writer at a time.

```powershell
$actor = 1
& $py -B tools/character.py enter $actor
& $py -B tools/character.py population $actor
.\Start-EverwardCore.bat --config $cfg --ticks 30
& $py -B tools/character.py combat $actor
& $py -B tools/character.py loot $actor
& $py -B tools/character.py leave $actor
```

While entered, use the IDs from the population list with `attack` or `cast`. Movement, manual ticks and the real-time clock advance the same AI. After a kill, inspect `loot ID` and use `pickup ID BAG` within three metres and clear sight. A kill can yield no items. Collection checks ownership and capacity for the entire bag before committing the inventory changes and removing the bag. Operator-created Phase 6 training targets stay stationary and yield no bags.

### Behavior and limits

- The local export used for testing contained 33,690 creature placements, 726 standing civilians, 10,933 patrol routes and 26,995 attack contact times. A placement still needs valid support on the selected map. Civilians have no shop or quest interactions.
- A shared budget admits 16 actors within 192 horizontal metres of participants, giving each player a turn. Active pursuits and pending strikes retain priority. IDs above one trillion represent authored actors. Migrations 012–016 persist catalog bindings, participation, active decisions, dormant health and respawns, and rolled items. Temporary paths are recalculated after loading.
- Hostiles require a sight profile to acquire players. Decisions use facing, level adjustments, static cover and home ranges. Neutral creatures can retaliate, and prey flee. Contact checks range and cover again after windup. This version models melee attacks. Specialized ranged attacks, group tactics and boss scripts remain outside its scope.
- The controller checks each stride against the movement system. It budgets two local path searches per tick and retries blocked paths. A bounded search can fail even if a longer route exists. Patrol points cycle in authored order.
- Local defaults include a 36 m leash, 1.5 and 3.5 m/s walking and running speeds, the Phase 6 enemy cooldown for missing windups, and 60 seconds for unspecified respawns. Personal bags expire after 180 simulation seconds. These are server policies. No recordings are used.

## Phase 6 combat

Run `ctest --test-dir build-win -C Release -R "damage|mastery|abilities|combat" --output-on-failure` for a self-contained demonstration with synthetic rules and accounts. The combat test starts a new process for every command, including between casting and impact. It checks ownership, cooldowns, mastery spending, damage, interrupted attacks, regeneration, death, both respawn paths and backup import.

### Prepare a separate world

In the nested checkout, first prepare the Phase 5 rule files described below. Use a fresh directory for each export. These commands read converted data from the parent project. The optional damage export supplies health perks, trinkets and ranged ability damage. Keep these files local.

```powershell
$py = '..\.venv-win\Scripts\python.exe'
$rules = 'var/phase6-rules'
New-Item -ItemType Directory $rules
Copy-Item var/phase5-rules/*.json -Destination $rules
Copy-Item ../data/local/geometry/combat.json -Destination $rules
& $py -B tools/mastery_rules.py "$rules/mastery.sqlite"
& $py -B tools/ability_rules.py "$rules/ability-rules.sqlite"
& $py -B tools/damage_rules.py "$rules/damage-extra.json"
```

Save this as `configs/phase6.local.conf`. Add the terrain and scene lines from your existing map config for collision and terrain checks.

```ini
backend=sqlite
database=../var/phase6.sqlite
accounts=../../data/local/accounts.sqlite
levels=../var/phase6-rules/levels.json
equipment=../var/phase6-rules/equipment.json
combat=../var/phase6-rules
```

Use `--import-characters` once with a closed backup and an empty database to restore weapon ranks, XP, purchases, saved bars, health, respawn timers and counters along with profiles. Missing bars stay empty. Newly created characters start at full health. Enabling combat on a Phase 5 database initializes missing vitals at current positions and cannot recover data omitted from the original import. Keep the rules directory consistent across restarts.

### Run a fight

Use `tools/character.py --help` for command syntax. Use the same config for manual ticks. For example, with character 1 using a melee weapon in slot 24, select a valid creature key, level and clear coordinates within reach. The commands below assume those PowerShell variables are set and enemy ID 101 is unused.

```powershell
$cfg = 9,8,7,6 | ForEach-Object { "configs/phase$_.local.conf" } | Where-Object { Test-Path $_ } | Select-Object -First 1
& $py -B tools/character.py combat 1
& $py -B tools/character.py mastery 1 24
& $py -B tools/character.py spawn-enemy 101 $creature $level $x $y $z
& $py -B tools/character.py attack 1 101 24 light
.\Start-EverwardCore.bat --config $cfg --ticks 30
& $py -B tools/character.py enemy 101
```

| Helper action | Behavior |
| --- | --- |
| `spawn-enemy ID BASE LEVEL X Y Z`, `enemy ID` | Rank 3 operators can spawn and inspect stationary enemies. Use a typed entry in combat.json. |
| `combat ID`, `respawn ID` | Check vitals and timers or return a dead character to spawn before its automatic revival. |
| `mastery ID SLOT`, `learn ID SLOT NODE` | Inspect progress and available nodes or spend a point. An active purchase fills the first empty bar slot. |
| `bind ID SLOT INDEX NODE` | Bind or swap learned attacks. Weapon slots are 24 and 25. Bar indices are 0 through 2. Node 0 clears the slot. |
| `attack ID TARGET SLOT KIND`, `cast ID TARGET SLOT INDEX` | Strike with light, heavy or charged melee attacks, or commit a learned direct ability. |

The clock advances through movement, `--ticks`, `--run-for` or `--run`. Combat and movement share each 30 Hz step. Stop the continuous writer before issuing another command. Migrations 007–011 store mastery, vitals, enemies, cooldowns and pending strikes in the same transaction as equipment, XP and world position. Damage rolls and weapon credit are fixed at cast. Delayed strikes check range and static cover at impact. Death cancels pending attacks. Reviving restores health and mana while ability cooldowns continue.

The local export tested with this version produced 69 direct attacks across 16 weapon sets. Its 226 plans include upgrade combinations that currently share the same direct strikes. The 611 mastery nodes describe purchase rules. Many passive and status effects still need execution logic. The simulation handles one selected enemy per command. It omits basic ranged fire, sustained areas, healing spells, status effects and client animation playback. Coverage and timing depend on local data. These tests establish native server behavior only.

## Phase 5 characters

The default config still supports the original standalone simulation. For owned characters, create a separate `configs/phase5.local.conf`. An example for an EverwardCore checkout inside the parent project follows. Include the terrain and scene settings from your working physics config to use the same map. Keep account data, map files, rules and private configs local.

```ini
backend=sqlite
database=../var/phase5.sqlite
accounts=../../data/local/accounts.sqlite
levels=../var/phase5-rules/levels.json
equipment=../var/phase5-rules/equipment.json
```

Copy the converted `levels.json` and `equipment.json` into the configured rules directory. Adjacent `gear.json` supplies fallback gear scores. Adjacent `crafting.json` supplies material stack limits. Generate optional flat equipment bonuses using `python -B tools/attribute_perks.py var/phase5-rules/attribute-perks.json` from this checkout inside the parent project. This uses the parent's local datasheets. No recordings are needed.

For a fresh migration, select a new database and run the following once with a trusted closed backup. The importer verifies each active owner's key against the configured account database. Missing owners, unresolved active equipment handles and malformed records stop the import. Archived characters are skipped.

```powershell
.\Start-EverwardCore.bat --config configs/phase5.local.conf --import-characters "$b\terrain-world.sqlite"
.\Start-EverwardCore.bat --config configs/phase5.local.conf --status
```

Migrations 005 and 006 add profile and item tables to SQLite and MySQL. Older entities retain their existing meaning. No owner can claim a position-only entity by name or ID. Use a fresh database for character import. The simulation and each character edit share one revision-checked transaction. Saves reject dropped profiles, reassigned owners and duplicate item instances. A character's owner key, account ID and creation timestamp must still match the configured account store.

### Using a launcher account

In a nested Windows checkout with the existing Python account service, the optional helper prompts for the launcher account and password, signs in locally, pipes a short-lived session to a single native command, and logs that session out on exit. This uses the normal account service's login, rate limiting and token writes. The native server opens the account database read-only. The helper requires a Release build and checks local configurations from Phase 9 down to Phase 5 for earlier commands. Stop any continuous **EverwardCore** writer before making edits. The separate Python game server can stay running.

```powershell
..\.venv-win\Scripts\python.exe -B tools/character.py characters
..\.venv-win\Scripts\python.exe -B tools/character.py profile 1
..\.venv-win\Scripts\python.exe -B tools/character.py inventory 1
```

Use the character IDs and item UUIDs returned by those commands. For an independent integration call `worldserver --config FILE --ACTION ...` and pipe a valid launcher session token as one line on standard input. Keep tokens out of arguments, logs and config files. Protect local config, databases, rule files and executable access on the host. The CLI is for a trusted operator and provides no network endpoint or game lease.

| Helper action | Effect |
| --- | --- |
| `characters`, `profile ID`, `inventory ID` | Show the signed-in account's characters, progression and item instances |
| `create NAME X Y Z` | Create a fresh character with a generated ID and UUID at a valid location |
| `bag-move ID FROM TO COUNT UUID` | Move, split, merge or swap by bag index and expected source instance |
| `equip ID BAG SLOT UUID`, `unequip ID SLOT UUID` | Check slot and level requirements and return replaced gear to a free bag slot |
| `spend ID ATTRIBUTE COUNT` | Spend earned points. Indices 0–4 are constitution, focus, strength, dexterity and intelligence |
| `respec ID` | Refund all allocated points and charge the level's reset price in copper |
| `grant-item ID DEFINITION COUNT`, `grant-xp ID AMOUNT` | Rank 3 only, limited to the caller's own characters |
| `body ID`, `walk ID VX VY TICKS`, `jump ID VX VY TICKS` | Inspect or simulate a character with terrain enabled |

The native model retains XP, rested XP, copper, spent attributes, active equipment, unused owned items, stack counts, binding and lock flags, durability, score, five perk IDs and the appearance value. Displayed level and unspent points come from the XP rules. Missing item rules preserve existing items and block new equipment assignments for those definitions. Inactive gear-set mappings, storage sheds, combat effects, consumables and client UI are outside this phase.

Run `ctest --test-dir build-win -C Release -R "accounts|inventory|levels|database|characters" --output-on-failure` for synthetic tests including two accounts, stale operations, permission failures, migration and process restarts.

## Phase 4 movement and streaming

Enable physics by pointing a **local** configuration at a format 1 tiled elevation file. Add a format 2 SQLite collision index for static mesh contacts. Both inputs are read-only. Keep them outside Git. A terrain-only world has no mesh collision. A config without either field retains the original linear simulation.

Create `configs/phase4.local.conf` with the following settings, adjusting the asset paths for your installation. Use a dedicated database. Relative paths start at the directory containing the config.

```ini
backend=sqlite
database=../var/phase4.sqlite
terrain=../maps/world.terrain
scene=../maps/world-collision.sqlite
```

On a new world, import a closed snapshot using `--config configs/phase4.local.conf --import-snapshot FILE` or spawn an entity at a clear position on the map. The first save binds the terrain and scene UUIDs to that database. A missing or different binding will stop subsequent loads. To try a different map or add a scene to a terrain-only world, select another database. Migration 004 adds the binding table to 0.1 databases and preserves entities.

These PowerShell examples assume entity 1 exists and is standing on the ground. The movement commands change the selected simulation database.

```powershell
$cfg = 'configs/phase4.local.conf'
.\Start-EverwardCore.bat --config $cfg --status
.\Start-EverwardCore.bat --config $cfg --body 1
.\Start-EverwardCore.bat --config $cfg --watch 1 60 --walk 1 3 0 30
.\Start-EverwardCore.bat --config $cfg --jump 1 2 0 45
```

| Control | Behavior |
| --- | --- |
| `--height X Y` | Bilinear ground elevation, including across tile seams |
| `--walk ID VX VY TICKS` | Initial horizontal velocity in metres per second for a fixed simulation interval |
| `--jump ID VX VY TICKS` | Requires support, then applies upward speed and gravity |
| `--body ID` | Current feet, velocity and contact flags. Movement commands also print the final tick before velocity resets |
| `--move ID X Y Z` | Administrative teleport with destination validation. Use walk for a swept path |
| `--watch ID RADIUS` | Precede a simulation action to log nearby entity enter, update and leave events. The observer is excluded |

Motion uses the dry-ground constants from the existing Python simulator. Feet are Z-up. The upright box is 0.7 m wide and 1.8 m high. Gravity is 9.81 m/s² and jump speed is 5 m/s. The controller samples terrain at quarter-cell intervals or closer, follows walkable slopes up to a 1:1 grade and sweeps against two-sided triangles and optional in-memory boxes. It rejects initial penetration and limits sliding to eight passes. These are baseline simulation choices. Water, underground layers, changing destructibles and collision between characters are outside this implementation.

The terrain reader retains up to 16 tiles within a 256 MiB budget. Static meshes use 8 m cells with a 128-cell cache, projected triangle reuse and a direct spatial query for large sweeps. The `world.stream` log reports resident tiles, cells and loads for the current process. The entity index remains in memory. Each observer receives a separate set of visibility changes after manual ticks or real-time scheduler updates.

Run `ctest --test-dir build-win -C Release -R "movement|terrain|collision|scene|physics" --output-on-failure` to exercise Phase 4 with synthetic data, including a two-tile crossing, a wall, a jump and a restart.

## Baseline and import

This optional section assumes EverwardCore is checked out inside the original Python server project. Only the backup utility needs the parent project's `ops.recovery` module. Run these examples from the **parent project root**. The native server and its tests work in an independent clone.

Use the existing Python environment to create a **new** private backup outside the checkout. Reuse an existing path only for verification or rehearsal.

```powershell
$b = Join-Path $env:USERPROFILE ("nw-preserve-backups/core-" + (Get-Date -Format yyyyMMdd-HHmmss))
.\.venv-win\Scripts\python.exe -B EverwardCore/tools/baseline.py $b
.\.venv-win\Scripts\python.exe -B EverwardCore/tools/baseline.py $b --rehearse
```

The archive contains selected working source files, including untracked modules. Each SQLite snapshot is consistent individually. Writes between the two snapshots can span different moments. Keep the backup private because it includes account data. It excludes the installed client, external world assets and build environments. Rehearsal verifies a temporary extraction and database restores without launching or changing the existing service. To return to the baseline, close the game and the desktop launcher and run the private host’s `Play-Python.bat`. No restore is necessary.

To import, use a closed, standalone world backup without SQLite sidecars and a fresh EverwardCore database. Run the following commands from the parent project with the backup path in `$b`.

```powershell
@('backend=sqlite','database=../var/import.sqlite') | Set-Content -Encoding ascii EverwardCore/configs/import.local.conf
.\EverwardCore\Start-EverwardCore.bat --config configs/import.local.conf --import-snapshot "$b\terrain-world.sqlite"
.\EverwardCore\Start-EverwardCore.bat --config configs/import.local.conf --status
```

The position-only `--import-snapshot` reads the tick, active character IDs, names and saved positions. Missing positions use the saved spawn. Archived characters are skipped. The importer rejects malformed positions and a populated or advanced destination. Use `--import-characters` for account links, inventory and attributes. Never point the new writable database at the original server's files.

## Build from source

Run from EverwardCore. Use CMake 3.25 or newer, a C++23 compiler and the platform dependencies below. For Windows use a recent Windows SDK with WinSQLite. For Debian the tested toolchain is GCC 14 with SQLite 3.38+. Enable SQLite JSON functions and RTree support for physics. If you supply the local test suite, CMake enables it by default and requires Python 3.10+ with SQLite RTree support. Use `-DBUILD_TESTING=OFF` to build only the server.

```powershell
cmake -S . -B build-win -A x64
cmake --build build-win --config Release --parallel
```

```sh
# Debian with cmake, g++, make, libsqlite3-dev, libssl-dev and libmariadb-dev
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DEVERWARD_MYSQL=ON
cmake --build build -j 4
./build/worldserver --status
```

For SQLite alone omit `-DEVERWARD_MYSQL=ON` and the MariaDB connector. For MySQL use a dedicated empty schema and a local config containing `backend=mysql` with no database line. Supply `EVERWARD_MYSQL_HOST`, `EVERWARD_MYSQL_USER`, `EVERWARD_MYSQL_PASSWORD` and `EVERWARD_MYSQL_DATABASE` through the environment. The optional `EVERWARD_MYSQL_PORT` defaults to 3306. For the four-database layout, finish the [offline split](docs/mysql-world.md#split-an-existing-world) before enabling `EVERWARD_MYSQL_SPLIT=1`. Keep migration files immutable once applied. Add consecutive scripts in both dialects. MySQL DDL can commit separately, so make each DDL step repeatable.

## Docker

```sh
docker build -t everwardcore:local .
docker run --rm --network none -v everward-data:/core/var everwardcore:local --run-for 10
docker run --rm --network none -v everward-data:/core/var everwardcore:local --status
```

### Optional local checks

With the local `tests/` and `tools/` folders present, run `ctest --test-dir build-win -C Release --output-on-failure` on Windows or `ctest --test-dir build --output-on-failure` on Debian after building with `-DBUILD_TESTING=ON`.

Run the full MySQL 8.4 suite in its own temporary project. The database tests write and delete test rows. Use only a disposable database. No host ports or host data mounts are needed.

```powershell
$env:EVERWARD_TEST_PASSWORD = [guid]::NewGuid().ToString('N')
$project = 'ewtest-' + [guid]::NewGuid().ToString('N')
try {
    docker compose -p $project -f compose.test.yaml run --build --rm checks
} finally {
    docker compose -p $project -f compose.test.yaml down -v
    Remove-Item Env:EVERWARD_TEST_PASSWORD
}
```

## License

EverwardCore is free software. You may redistribute it and modify it under the terms of the [GNU Affero General Public License](LICENSE) as published by the Free Software Foundation, either version 3 of the License or, at your option, any later version (`AGPL-3.0-or-later`).

EverwardCore comes without any warranty, including the implied warranties of merchantability or fitness for a particular purpose.

This license covers the project's original code, build scripts and SQL files. Third-party software retains its own licenses. No rights to the New World client, game assets, trademarks or proprietary game data are granted here.
