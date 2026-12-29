# EverwardCore 0.1

EverwardCore is a standalone C++23 simulation. The C++ process listens on no network ports and needs no game client, packet captures or recordings. The existing launcher still uses the Python server. The two worlds have separate databases and progress never syncs between them.

For a fresh clone, start with [Build from source](#build-from-source) or [Docker](#docker). The Windows launcher is included. Executables and private world data stay local.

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

The design follows TrinityCore's separation of common utilities, persistence, game logic and a thin worldserver executable. This implementation has its own schema and behavior. No TrinityCore sources or game assets are needed.

The scheduler runs at 30 Hz with up to five catch-up steps per update. It reports dropped steps and saves every five seconds and on orderly shutdown. Each save replaces the full population in a transaction. Regions are 256 m squares in XY. Radius queries use XYZ. The catch-up limit, region size and save interval are implementation choices. Velocity is linear and transient. Position, identity and world tick persist. There is no terrain collision, gameplay, login, client transport or account ownership in this build.

## Baseline and import

This optional section assumes EverwardCore is checked out inside the original Python server project. Only the backup utility needs the parent project's `ops.recovery` module. Run these examples from the **parent project root**. The native server and its tests work in an independent clone.

Use the existing Python environment to create a **new** private backup outside the checkout. Reuse an existing path only for verification or rehearsal.

```powershell
$b = Join-Path $env:USERPROFILE ("nw-preserve-backups/core-" + (Get-Date -Format yyyyMMdd-HHmmss))
.\.venv-win\Scripts\python.exe -B EverwardCore/tools/baseline.py $b
.\.venv-win\Scripts\python.exe -B EverwardCore/tools/baseline.py $b --rehearse
```

The archive contains selected working source files, including untracked modules. Each SQLite snapshot is consistent individually. Writes between the two snapshots can span different moments. Keep the backup private because it includes account data. It excludes the installed client, external world assets and build environments. Rehearsal verifies a temporary extraction and database restores without launching or changing the existing service. To return to normal play, stop EverwardCore and use the usual launcher. No restore is necessary.

To import, use a closed, standalone world backup without SQLite sidecars and a fresh EverwardCore database. Run the following commands from the parent project with the backup path in `$b`.

```powershell
@('backend=sqlite','database=../var/import.sqlite') | Set-Content -Encoding ascii EverwardCore/configs/import.local.conf
.\EverwardCore\Start-EverwardCore.bat --config configs/import.local.conf --import-snapshot "$b\terrain-world.sqlite"
.\EverwardCore\Start-EverwardCore.bat --config configs/import.local.conf --status
```

The importer reads the tick, active character IDs, names and saved positions. Missing positions use the saved spawn. Archived characters are skipped. The importer rejects malformed positions and a populated or advanced destination. Imported entities carry no credentials, account links, inventory or combat state. Never point the new database at the original server's files.

## Build from source

Run from EverwardCore. Use CMake 3.25 or newer, a C++23 compiler and Python 3.10+ for the lifecycle test. For Windows use a recent Windows SDK with WinSQLite. For Debian the tested toolchain is GCC 14 with SQLite 3.38+ including JSON functions.

```powershell
cmake -S . -B build-win -A x64
cmake --build build-win --config Release --parallel
ctest --test-dir build-win -C Release --output-on-failure
```

```sh
# Debian with cmake, g++, make, python3, libsqlite3-dev and libmariadb-dev
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DEVERWARD_MYSQL=ON
cmake --build build -j 4
ctest --test-dir build --output-on-failure
./build/worldserver --status
```

For SQLite alone omit `-DEVERWARD_MYSQL=ON` and the MariaDB connector. For MySQL use a dedicated empty schema and a local config containing `backend=mysql` with no database line. Supply `EVERWARD_MYSQL_HOST`, `EVERWARD_MYSQL_USER`, `EVERWARD_MYSQL_PASSWORD` and `EVERWARD_MYSQL_DATABASE` through the environment. The optional `EVERWARD_MYSQL_PORT` defaults to 3306. Keep migration files immutable once applied. Add consecutive scripts in both dialects. MySQL DDL can commit separately, so make each DDL step repeatable.

## Docker

```sh
docker build -t everwardcore:local .
docker run --rm --network none -v everward-data:/core/var everwardcore:local --run-for 10
docker run --rm --network none -v everward-data:/core/var everwardcore:local --status
```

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
