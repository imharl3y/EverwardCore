# EverwardCore

EverwardCore is an independent C++23 world server for the preservation of **New World: Aeternum**. It simulates a persistent world at 30 ticks per second and stores progress in SQLite or MySQL.

[Quick start](#quick-start) · [Movement demo](#movement-demo) · [Configuration](#configuration) · [Project guides](#project-guides) · [License](#license)

**In a fresh clone**, you can start an empty world, move entities between regions and reload their saved positions. The default simulation needs no game installation, recordings or Python. Playing through the original client requires a separate launcher, local world data and additional services.

## AI-Assisted Development

EverwardCore is developed with the assistance of AI tools, including OpenAI Codex and Anthropic Claude. These tools are used extensively throughout the project to assist with research, code generation, debugging, documentation, and software architecture.

AI-generated code is not inherently accurate and may contain bugs, incorrect assumptions, or incomplete implementations. Features should be considered experimental unless explicitly verified through testing.

The goal of this project is to preserve New World and provide an open foundation that anyone can study, modify, fork, and improve upon. We believe AI-assisted development can accelerate preservation efforts and make projects of this scale more accessible to independent developers.

Transparency is important to us. We make no attempt to conceal the use of AI in this project and welcome contributions, corrections, and improvements from the community.

**The use of AI does not replace human oversight, accountability, or the need for thorough testing.**

## Quick start

Run the commands from the repository root. Pick one setup below. Each runs the world for ten seconds, saves it and reads the checkpoint back.

### Docker

```sh
docker build -t everwardcore:local .
docker run --rm --network none -v everward-data:/core/var everwardcore:local --run-for 10
docker run --rm --network none -v everward-data:/core/var everwardcore:local --status
```

The `everward-data` volume keeps the SQLite database between containers. Omit `--run-for 10` to run continuously.

### Windows

Install CMake 3.25 or newer, Visual Studio with **Desktop development with C++**, and a recent Windows SDK with WinSQLite. Run these commands in PowerShell.

```powershell
cmake -S . -B build-win -A x64
cmake --build build-win --config Release --parallel
.\Start-EverwardCore.bat --run-for 10
.\Start-EverwardCore.bat --status
```

Use `Start-EverwardCore.bat` for the standalone server. The separate `Play-EverwardCore.bat` script requires the private launcher environment.

### Debian

Use Debian 13 with GCC 14, CMake, Make, SQLite and OpenSSL development libraries. This build also enables MySQL through MariaDB Connector/C.

```sh
sudo apt-get install cmake g++ make libsqlite3-dev libssl-dev libmariadb-dev
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DEVERWARD_MYSQL=ON
cmake --build build -j 4
./build/worldserver --run-for 10
./build/worldserver --status
```

For SQLite alone, omit `libmariadb-dev` and `-DEVERWARD_MYSQL=ON`.

### Check the first run

Look for `world.started`, `world.saved` and then `world.status`. On a new database, expect about 300 ticks and zero entities. The saved tick should match the status report. A second run continues from that tick.

Use `--run` for continuous simulation and **Ctrl+C** to stop. The server saves every five seconds and on orderly shutdown. Stop the running server before issuing commands that write to the same database.

## Movement demo

This PowerShell example uses a separate SQLite world. It places Scout one metre west of a region boundary and moves it east at two metres per second for 30 ticks.

```powershell
$demo = "scout-$([guid]::NewGuid())"
$cfg = "configs/$demo.local.conf"
@('backend=sqlite', "database=../var/$demo.sqlite") | Set-Content -Encoding ascii $cfg
.\Start-EverwardCore.bat --config $cfg --spawn 101 Scout 255 0 2
.\Start-EverwardCore.bat --config $cfg --velocity 101 2 0 0 30
.\Start-EverwardCore.bat --config $cfg --region 1 0
.\Start-EverwardCore.bat --config $cfg --nearby 257 0 2 1
.\Start-EverwardCore.bat --config $cfg --despawn 101
```

Both queries should find Scout at `(257, 0, 2)`. Each command starts a new process, so the two queries also confirm that the position survived a restart. The last command removes Scout from the demo world.

## Configuration

The [default configuration](configs/worldserver.conf) stores the world in `var/everward.sqlite`. Paths inside a configuration file resolve relative to that file. Put overrides in `configs/*.local.conf` and pass `--config FILE` before the action. For the full command list, run `.\Start-EverwardCore.bat --help` on Windows or `./build/worldserver --help` on Debian.

| To enable | What you need |
| --- | --- |
| Terrain and collision | Set `terrain` to the local elevation file and `scene` to its collision index. Use a separate database for each map. |
| Characters and combat | Configure `accounts`, `levels` and `equipment`. Point `combat` to the matching rules directory. |
| Creatures, trade skills and quests | After setting up combat and installing local catalogs, enable `population=on`, then `trades=on`, then `quests=on`. Each depends on the preceding system. |
| MySQL | Build with `-DEVERWARD_MYSQL=ON`, set `backend=mysql` and remove the `database` line. Supply the connection settings through the environment. |

For MySQL, set `EVERWARD_MYSQL_HOST`, `EVERWARD_MYSQL_USER`, `EVERWARD_MYSQL_PASSWORD` and `EVERWARD_MYSQL_DATABASE`. The port defaults to 3306. Override it with `EVERWARD_MYSQL_PORT`. Back up existing data before applying [schema migrations](sql/).

## Project guides

| Guide | Topics |
| --- | --- |
| [Database layout](docs/mysql-world.md) | Checkpoints, character ownership and the four-database configuration |
| [Client integration](docs/client-world.md) | Local launcher requirements, character selection and session lifecycle |
| [Player runtime](docs/PLAYER-RUNTIME.md) | Server-side actions, movement and verification notes |
| [Movement rework](docs/MOVEMENT-REWORK.md) | Movement inputs, collision and known limitations |
| [Multiplayer design](docs/MULTIPLAYER-PLAN.md) | Historical design for a shared simulation and separate player sessions |
| [Trade skills](docs/trades.md) | Gathering, fishing, crafting and settlement storage |
| [Quests](docs/quests.md) | NPC dialogue, objectives, journals and rewards |

Some guides describe private development workflows. Git ignores `tests/` and `tools/`. Back up those folders before updating an older checkout that tracked them. Keep account data, credentials, maps and rule exports local.

EverwardCore is a community project unaffiliated with Amazon Games.

## License

EverwardCore is free software. You may redistribute it and modify it under the terms of the [GNU Affero General Public License](LICENSE) as published by the Free Software Foundation, either version 3 of the License or, at your option, any later version (`AGPL-3.0-or-later`).

EverwardCore comes without any warranty, including the implied warranties of merchantability or fitness for a particular purpose.

This license covers the project's original code, build scripts and SQL files. Third-party software retains its own licenses. No rights to the New World client, game assets, trademarks or proprietary game data are granted here.
