# Single-player client preview

Use the private host checkout on Windows with EverwardCore nested directly under it. A standalone clone supports the native CLI and synthetic tests. The interactive preview also needs the host's existing local test client, standalone gateway, account service modules and Python environment.

## Start a session

1. Build the Release worldserver. Use a local SQLite configuration with terrain, population, trades and quests enabled and a migrated Phase 9 world with no active participants. The default is `configs/phase9.local.conf`.
2. Put a closed copy of the same Python world backup used for the character import at `var/client-profile.sqlite`. The launcher also accepts `--profile-source PATH`. Keep the private backup, configuration, assets and rules off GitHub.
3. Leave the normal game session. The Python simulation service can stay running. Open `Play-EverwardCore.bat` and enter a character name, then sign in locally with its launcher account. Use `--character NAME` to preselect a character or `--check` for a signed-in native startup check without launching the game.
4. Wait for the console to report entry. Try walking, stopping and turning on open ground. Check the console for the native tick and nearby actor count. On exit, wait for the console to close. Reopen the normal launcher to play the saved Python world.

## What runs

The normal local login issues a token. The host's standalone launcher owns the game lease and heartbeat. Account activity, rate limits and playtime use the regular account database. The preview does not create accounts, transfer ownership or change client configuration. The C++ child reads the token once over its inherited pipe, verifies ownership and rechecks authorization at each response. It opens no network listener.

The host's existing standalone gateway connects through its RuntimeLink queue to a temporary world. The adapter checks the owner, lease, character and activation. Each launch starts from a fresh SQLite backup of each world and clears old queue entries. The C++ server verifies the existing schema without applying upgrades. Entry, the 30 Hz clock, player position, ground contact, collision, vitals and nearby actors run in C++. A destination steers the character horizontally. Terrain determines height. The 8 m/s speed cap and destination bounds are preview limits. Differences from the client's movement prediction can trigger position corrections.

When a level movement request reaches a steep drop without mesh support, tracking stops at the lip and the console reports an unsupported edge. This can block a crossing if a surface is missing from the collision export. Jumping and tracking down to lower ground still use gravity.

Profile appearance, inventory, progression and loadouts use the original import's metadata. Identity and level must still match. Subsequent inventory edits in either saved world do not sync. Actor display metadata and animations are incomplete. The adapter handles movement, world views and temporary preferences. Combat commands, respawning, territory discovery, home actions, storage, quests and other gameplay writes are unsupported. The gateway can report those requests as unavailable. Exit and start again to reset the simulation.

World changes are discarded on exit. A forced shutdown can leave an `everward-*.sqlite` temporary queue beside the account database. Treat it as private data. Keep the launcher open while playing and let it finish cleanup.

## Verification

From the nested checkout run

```powershell
ctest --test-dir build-win -C Release -R native_session --output-on-failure
..\.venv-win\Scripts\python.exe -I -B tests\client_gateway.py build-win\Release\worldserver.exe
```

The first test uses synthetic terrain and identities to check entry, denial, revocation, collision, jumping and shutdown. The second drives the host's StandaloneBridge and RuntimeLink through the same queue and native child as the interactive launcher, then checks both synthetic save files byte for byte. Neither test starts a graphical client or needs recordings.
