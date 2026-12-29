# Local C++ client world

The desktop launcher in the private host checkout starts EverwardCore using the current login. The character setting is optional. A blank value selects the first owned character by ID. The desktop launcher and original client are external to this repository.

## Start a session

1. Build the Release worldserver with the chosen database driver. Install a [MySQL world](mysql-world.md) or configure a migrated SQLite world at `configs/phase9.local.conf` with terrain, population, trades and quests enabled. The source world must have no active participants.
2. Put a closed copy of the same local world backup used for the character import at `var/client-profile.sqlite`. Keep the private backup, credentials, configuration, assets and rules off GitHub.
3. Close any previous client. Use Play in the updated desktop launcher or open `Play-EverwardCore.bat` and sign in locally. The console accepts `--character NAME` and `--check`. The latter verifies startup without opening the game. MySQL takes precedence when `configs/mysql.local.conf` exists. A connection failure stops startup.
4. Log out on solid ground and wait for the session to finish. Use `--preview` for a disposable SQLite session or `--legacy-bridge` for the old adapter with a disposable C++ world. The private host's `Play-Python.bat` opens the separate baseline after closing the current launcher and game.

## What runs

By default `worldserver --gateway-save ID QUEUE` reads the host's version 6 application queue. C++ owns dispatch, activation, movement, the clock and client views. The host supervises the native process. An authenticated leave checkpoints an alive, grounded character after participants have left. A disconnect before leave can lose the current session. No periodic gateway checkpoints are taken. MySQL commits directly at leave. SQLite publishes a staged world on clean shutdown using the slot selected by `var/client-world/index.sqlite`.

The original graphical client still requires the host's Python account login, startup, company lookup, HTTP endpoints and game transport. The standalone C++ gateway serves a local application queue. It cannot accept the client's network connection directly.

The normal local login issues a token. The host's standalone launcher owns the game lease and heartbeat. Account activity, rate limits and playtime use the regular account database. The preview does not create accounts, transfer ownership or change client configuration. The C++ child reads the token once over its inherited pipe, verifies ownership and rechecks authorization at each response. It opens no network listener.

The host's existing standalone gateway connects through its RuntimeLink queue to the C++ world. The adapter checks the owner, lease, character and activation. Each launch creates a fresh SQLite queue and clears old requests. The C++ server verifies the existing schema without applying upgrades. Entry, the 30 Hz clock, player position, ground contact, collision, vitals and nearby actors run in C++. A destination steers the character horizontally. Terrain determines height. The 8 m/s speed cap and destination bounds are preview limits. Differences from the client's movement prediction can trigger position corrections.

When a level movement request reaches a steep drop without mesh support, tracking stops at the lip and the native view marks `motion.edgeHeld`. Repeated reports for at least half a second can reconcile to a supported landing across a shallow cut. The server checks distance, elapsed time, elevation and full body clearance. This is a preview recovery policy. The missing deck still has no collision surface, so stopping midway or leaving the path can still trigger a correction. Jumping and tracking down to lower ground use gravity.

## Recovery and diagnostics

Use `.help`, `.gps` or `.server info` in chat. Moderators can also use `.debug position`, `.debug collision` and `.debug combat`. An active GM or administrator can enter `.teleport login` to return to the session's original position or `.teleport windsward` to go to the named settlement. The server checks the active lease, permissions and ground support before moving the current character. Raw coordinates and targeting another player are unsupported. If the client closes, the next session starts at the saved position.

The C++ gateway reads inventory display handles, loadouts and trade skill records from the private import. It checks identity, XP and coins against the native profile and computes level and attributes from native rules. Subsequent edits in either saved world do not sync. Home status comes from the profile copy. Territory discoveries and preferences use a separate local profile snapshot published after successful shutdown. This step is independent of the MySQL commit. Actor display metadata and animations are incomplete. Combat commands, respawning, recall, storage, quests and other gameplay writes still need client integration.

A forced shutdown can leave an `everward-*.sqlite` temporary queue beside the account database. Treat it as private data. Keep the launcher open while playing and let it finish cleanup.

## Verification

From the nested checkout run

```powershell
ctest --test-dir build-win -C Release -R "native_session|native_gateway|preview_travel" --output-on-failure
..\.venv-win\Scripts\python.exe -I -B tests\client_gateway.py build-win\Release\worldserver.exe
```

CTest uses synthetic terrain and identities to check entry, denial, revocation, collision, jumping and shutdown. The gateway suite also tests lease binding, stale activations, malformed requests, NPCs and preferences directly against the executable. The optional host test runs StandaloneBridge and RuntimeLink through both implementations and checks the synthetic saves byte for byte. These tests need no graphical client or recordings.
