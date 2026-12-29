# Single-player client preview

Use the private host checkout on Windows with EverwardCore nested directly under it. A standalone clone supports the native CLI and synthetic tests. The interactive preview also needs the host's existing local test client, standalone gateway, account service modules and Python environment.

## Start a session

1. Build the Release worldserver. Use a local SQLite configuration with terrain, population, trades and quests enabled and a migrated Phase 9 world with no active participants. The default is `configs/phase9.local.conf`.
2. Put a closed copy of the same Python world backup used for the character import at `var/client-profile.sqlite`. The launcher also accepts `--profile-source PATH`. Keep the private backup, configuration, assets and rules off GitHub.
3. Leave the normal game session. The Python simulation service can stay running. Open `Play-EverwardCore.bat` and enter a character name, then sign in locally with its launcher account. Use `--character NAME` to preselect a character or `--check` for a signed-in native startup check without launching the game.
4. Wait for the console to report entry. Try walking, stopping and turning on open ground. Check the console for the native tick and nearby actor count. On exit, wait for the console to close. Reopen the normal launcher to play the saved Python world.

## What runs

By default `worldserver --gateway ID QUEUE` reads the host's version 6 application queue directly. The C++ process owns queue dispatch, activation, movement, the clock, temporary preference changes and client views. The launcher supervises the process and closes its input pipe to end the session. The server reports total views and movement orders on exit. To compare the previous adapter on the same machine, use `Play-EverwardCore.bat --legacy-bridge`.

The original graphical client still requires the host's Python account login, startup, company lookup, HTTP endpoints and game transport. The standalone C++ gateway serves a local application queue. It cannot accept the client's network connection directly.

The normal local login issues a token. The host's standalone launcher owns the game lease and heartbeat. Account activity, rate limits and playtime use the regular account database. The preview does not create accounts, transfer ownership or change client configuration. The C++ child reads the token once over its inherited pipe, verifies ownership and rechecks authorization at each response. It opens no network listener.

The host's existing standalone gateway connects through its RuntimeLink queue to a temporary world. The adapter checks the owner, lease, character and activation. Each launch starts from a fresh SQLite backup of each world and clears old queue entries. The C++ server verifies the existing schema without applying upgrades. Entry, the 30 Hz clock, player position, ground contact, collision, vitals and nearby actors run in C++. A destination steers the character horizontally. Terrain determines height. The 8 m/s speed cap and destination bounds are preview limits. Differences from the client's movement prediction can trigger position corrections.

When a level movement request reaches a steep drop without mesh support, tracking stops at the lip and the native view marks `motion.edgeHeld`. Repeated reports for at least half a second can reconcile to a supported landing across a shallow cut. The server checks distance, elapsed time, elevation and full body clearance. This is a preview recovery policy. The missing deck still has no collision surface, so stopping midway or leaving the path can still trigger a correction. Jumping and tracking down to lower ground use gravity.

## Recovery and diagnostics

Use `.help`, `.gps` or `.server info` in chat. Moderators can also use `.debug position`, `.debug collision` and `.debug combat`. An active GM or administrator can enter `.teleport login` to return to the session's original position or `.teleport windsward` to go to the named settlement. The server checks the active lease, permissions and ground support before moving the current character. Raw coordinates and targeting another player are unsupported. If the client closes, the next session starts at the saved position.

The C++ gateway reads inventory display handles, loadouts and trade skill records from the private import. It checks identity, XP and coins against the native profile and computes level and attributes from native rules. Subsequent edits in either saved world do not sync. Home status and territory discoveries use the disposable profile copy. Actor display metadata and animations are incomplete. Combat commands, respawning, recall, storage, quests and other gameplay writes still need client integration. Exit and start again to reset the simulation.

World changes are discarded on exit. A forced shutdown can leave an `everward-*.sqlite` temporary queue beside the account database. Treat it as private data. Keep the launcher open while playing and let it finish cleanup.

## Verification

From the nested checkout run

```powershell
ctest --test-dir build-win -C Release -R "native_session|native_gateway|preview_travel" --output-on-failure
..\.venv-win\Scripts\python.exe -I -B tests\client_gateway.py build-win\Release\worldserver.exe
```

CTest uses synthetic terrain and identities to check entry, denial, revocation, collision, jumping and shutdown. The gateway suite also tests lease binding, stale activations, malformed requests, NPCs and preferences directly against the executable. The optional host test runs StandaloneBridge and RuntimeLink through both implementations and checks the synthetic saves byte for byte. These tests need no graphical client or recordings.
