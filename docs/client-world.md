# Local C++ client world

The desktop launcher in the private host checkout starts EverwardCore using the current login. The character setting is optional. A blank value selects the first owned character by ID. The desktop launcher and original client are external to this repository.

## Unified private launcher

The private host uses one published executable at `release/worldserver.exe`. With the split MySQL world installed, **Play** starts a persistent native session. The **Tools** page offers a no-save session against the same executable. Test on a disposable world before enabling persistence. The standalone build in this repository can run the simulation without the launcher.

The following sections document the older host adapter, which remains available for installations without the split world. Its startup and save behavior differ from the native launcher.

## Start a session with the older adapter

1. Build the Release worldserver with the chosen database driver. Install a [MySQL world](mysql-world.md) or configure a migrated SQLite world at `configs/phase9.local.conf` with terrain, population, trades and quests enabled. The source world must have no active participants.
2. Put a closed copy of the same local world backup used for the character import at `var/client-profile.sqlite`. Keep the private backup, credentials, configuration, assets and rules off GitHub.
3. Close any previous client. Use Play in the updated desktop launcher or open `tools/start/Play-EverwardCore.bat` and sign in locally. The console accepts `--character NAME` and `--check`. The latter verifies startup without opening the game. MySQL takes precedence when `configs/mysql.local.conf` exists. A connection failure stops startup.
4. Log out on solid ground and wait for the session to finish. Use `--preview` for a disposable SQLite session or `--legacy-bridge` for the old adapter with a disposable C++ world. The private host's `tools/start/Play-Python.bat` opens the separate baseline after closing the current launcher and game.

## How the older adapter runs

By default `worldserver --gateway-save ID QUEUE` reads the host's version 6 application queue. C++ owns dispatch, activation, movement, the clock and client views. The host supervises the native process. An authenticated leave checkpoints an alive, grounded character after participants have left. MySQL also attempts a checkpoint every 30 seconds following a fresh authenticated view. It defers during unsupported or blocked movement, combat with an active pursuer, pending impacts, gathering and crafting. The database receives an offline copy with no participant or active spawn. The live simulation continues with its own actors. A disconnect can still lose progress since the last safe checkpoint. The separate host profile, including home and discoveries, publishes only on a clean close. MySQL also commits at safe leave. SQLite publishes a staged world on clean shutdown using the slot selected by `var/client-world/index.sqlite`.

The original graphical client still requires the host's Python account login, startup, company lookup, HTTP endpoints and game transport. The standalone C++ gateway serves a local application queue. It cannot accept the client's network connection directly.

The normal local login issues a token. The host's standalone launcher owns the game lease and heartbeat. In split mode, account activity, rate limits and playtime use `everward_auth`. The Python baseline keeps its SQLite accounts. Sign in again after migration. Password changes and playtime diverge after the split. The preview does not create accounts, transfer ownership or change client configuration. The C++ child reads the token once over its inherited pipe, verifies ownership and rechecks authorization at each response. It opens no network listener.

The host's existing standalone gateway connects through its RuntimeLink queue to the C++ world. The adapter checks the owner, lease, character and activation. Each launch creates a fresh SQLite queue and clears old requests. The C++ server verifies the existing schema without applying upgrades. Entry, the 30 Hz clock, player position, ground contact, collision, vitals and nearby actors run in C++. A destination steers the character horizontally. Terrain determines height. The 8 m/s on-foot cap and destination bounds are preview limits. A mounted character uses a bounded session speed and the same collision checks. Differences from the client's movement prediction can trigger position corrections.

When a level movement request reaches a steep drop without mesh support, tracking stops at the lip and the native view marks `motion.edgeHeld`. Repeated reports for at least half a second can reconcile to a supported landing across a shallow cut. The server checks distance, elapsed time, elevation and full body clearance. This is a preview recovery policy. The missing deck still has no collision surface, so stopping midway or leaving the path can still trigger a correction. Jumping and tracking down to lower ground use gravity.

A grounded stride can cross consecutive mesh treads if each riser is at most 30 cm and the body clears the steps and ceiling. Where only steep terrain is available, fresh movement reports after a half-second stall allow a short climb onto supported ground. The controller checks the elapsed travel budget and body clearance, looks for a nearby landing and resumes walking beyond the crest. A change of direction, floor or stale input invalidates the saved route. This is a reconciliation policy. Missing stair surfaces can still cause visible separation during a climb.

When tracking a grounded player blocked by a low obstacle, the gateway looks for a fresh rise and descent in the same direction. It checks takeoff, overhead clearance, intervening terrain, elapsed travel and the first supported landing using the full standing body. It resumes walking from the landing. The motion view counts these crossings in `vaults`. This is a server recovery policy using the existing jump envelope. Level reports alone do not trigger it. A camera-derived height can still miss the rise.

The native launcher sets `EVERWARD_NATIVE_SESSION=1` for the private host process. The matching host uses the full 16 m recovery range. The host unsheathes the selected weapon and compatible shield at draw start, then attaches their meshes at the local animation markers. Native sessions use the original UI in local storage mode. The private host disables the remote settlement selector before entering the world. It does not yet forward the native directory to the original selector. In remote mode, a missing destination can interrupt the list refresh after the UI updates the weight but before it draws item icons. Transfers still require an accepted interaction at the physical shed.

The host waits for delivery of the player and town interactions before validating the open and sending the transfer flag and full layout. The world supplies the physical settlement's localization key for the interaction title. An empty shed starts with zero entries. Once the client acknowledges the layout, the host sends one current slot update to refresh the list, using a vacancy for an empty shed. Pending item changes take precedence. Closing clears previously displayed slots.

The optional private `storage-destinations.json` catalog belongs beside `stations.json`. Generate it from the same installed map with the private project's `python3 -B -m ops.storage_destinations client/test/Assets PATH`. A supplied catalog must cover all physical sheds, with unique actors and territory IDs and matching sites to the nearest millimetre. A mismatch prevents loading the catalog. Older installations without it keep the physical interaction label.

A successful `storage-open` returns the physical `location`, the selected `territory` and `destination`, and the verified `destinations` list when installed. Each entry maps a storage actor key to a territory ID and a localization token. In Windsward the physical name is Corinth, the storage destination is Windsward (6) and the streaming phase is 40186. The original local panel reads the HUD interaction name and still showed Storage Shed in the last live test. The original selector needs the directory and a matching territory from the engine before it can refresh safely. A successful open alone does not prove that the selector was populated.

Item updates use the server's remaining durability in `v[0]` and the durability limit in `e8001` across inventory, equipment and storage. Legacy non-tool items without a durability value keep their previous unset convention. Test with a fresh session, a single shed open, deposit, close, reopen and individual withdrawal. Check the icon and current durability at every step.

The active weapon's `mastery.pool` and ability slots come from one combat refresh. The host uses the pool to publish the bar on entry and weapon changes. To check camera behavior, draw the sword, lock a target, switch to bow and back, and check the client log for `Camera Target Lock Combat Profile is invalid`. The weapon bar can be tested through the gateway. The camera profile itself is selected by the client.

## Recovery and diagnostics

A native session belongs to one world process. The host watches its service marker and, on Windows, the process itself. If the world exits, the bridge interrupts outstanding requests and disconnects instead of waiting for a replacement. The Python baseline retains its reconnect behavior.

Check the launcher log for the last successful MySQL checkpoint, the native exit code and elapsed time. A caught gateway exception reports its operation, a bounded reason and the world tick. An abrupt process exit may have no exception detail. The native host also logs container screen reports separately from shed acknowledgments and timestamps weapon selection and attachment updates for comparison with the client log.

Use `.help`, `.gps` or `.server info` in chat. Moderators can also use `.debug position`, `.debug collision` and `.debug combat`. An active GM or administrator can enter `.teleport login` to return to the session's original position or `.teleport windsward` to go to the named settlement. The server checks the active lease, permissions and ground support before moving the current character. Raw coordinates and targeting another player are unsupported. If the client closes, the next session starts at the saved position.

## Client coverage

This describes the version 6 application queue. The executable tests exercise the requests and responses. Rendering, animation timing, menu behavior and camera lock need a separate test in the original client.

| Area | Native path | Important limits |
| --- | --- | --- |
| Characters | Rebuild inventory, equipped gear, attributes, mastery, coins and skills from the native save. Reuse private display metadata by item identity. | The host still selects existing imported characters. Secondary gear set editing is incomplete. |
| Combat | Wield, engage, melee swings, aimed direct casts, misses that spend resources, cooldowns, impacts, death, respawn and stamina-based defense | Basic ranged shots, sustained areas, many passive effects, buffs and healing abilities remain incomplete. See [combat coverage](../README.md). |
| Exploration | Nearby actors, resources, discovery, check-in, camps, mount pace, shrine travel and inn recall | No complete water simulation, road model or verified full travel cost calculation. |
| Items | Equip, move, lock, discard, instant health and mana potions, coin-only salvage and personal loot | Timed consumables, material salvage and extending a drop's lifetime on inspection remain open. |
| Professions | Gather, cancel work, craft, first crafts, storage list and transfers by item or category with existing settlement bonuses | Verify first-open UI and labels in the client. Imported bonuses are read-only. |
| Quests | NPC conversation, accept, track, abandon, complete, rewards, lore and chest cooldown queries | Faction missions, boards, cutscenes, chest rewards and some objective types remain open. |
| Administration | Self-targeted recovery, item lookup, grants, removals, XP, level, currency, healing, attribute and cooldown resets | Use `.help` for the current role. The baseline dashboard controls the Python world. |

Blocking uses the baseline's estimated forward arc and fallback guard cost when a rule is unavailable. Stamina and potion cooldowns are session-local. A process restart clears those timers. The gateway serves one active player and sends a full snapshot for each requested view.

The host stages local rule data once per private queue. Generate `client-world.sqlite` with `python tools/client_world_rules.py RULES` in a prepared rules directory. Regenerate `mastery.sqlite` with `python tools/mastery_rules.py RULES/mastery.sqlite` to include rank costs. Use a fresh output directory or back up the old exports first. Keep these catalogs private.

Final Stand uses the local sword rules for startup, duration, cooldown, damage reduction and blocking cost. It requires the sword and shield. Switching weapons, dying or leaving ends the active effect. The effect icon, upgrades and gem taunt are outside this implementation.

When matching local ability and upgrade catalogs are available, the gateway stages supported direct-hit shapes and tests current creature positions and reach at impact. Reap uses the documented 5 m reach or 8 m with the range upgrade. The hook volume approximates contact and does not implement pulling. Unsupported shapes retain the existing targeting path.

Shield Bash checks contact at tick 10. Shield Rush checks ticks 16 through 24, once per creature. An enemy outside reach at activation may move into contact during those ticks. The server checks the current shield instance, body positions, reach and obstruction. It approximates shield contact with the authored radius along the forward direction. It does not have the exact animated shield pose or add automatic displacement.

On first import or first use of an older profile, an equipped gathering tool with unset current and maximum durability can inherit its catalog durability. This requires an exact item instance and definition match. A saved migration marker prevents repeating the repair. A worn or broken tool with a known maximum is left alone.

Preferences, home, lore and discoveries use a separate profile snapshot published on clean shutdown. This publication is independent of the MySQL transaction. World and profile backups should be taken together while offline.

A forced shutdown can leave an `everward-*.sqlite` temporary queue beside the account database. Treat it as private data. Keep the launcher open while playing and let it finish cleanup.
If Windows still has the temporary queue open after a successful save, cleanup reports a warning and keeps the published profile.

## Verification

From the nested checkout run

```powershell
ctest --test-dir build-win -C Release -R "native_session|native_gateway|preview_travel" --output-on-failure
..\.venv-win\Scripts\python.exe -I -B tests\client_gateway.py build-win\Release\worldserver.exe
..\.venv-win\Scripts\python.exe -I -B tests\corinth.py build-win\Release\worldserver.exe
```

CTest uses synthetic terrain and identities to check entry, denial, revocation, collision, jumping and shutdown. The gateway suite also tests lease binding, stale activations, malformed requests, NPCs and preferences directly against the executable. The optional host test runs StandaloneBridge and RuntimeLink through both implementations and checks the synthetic saves byte for byte. These tests need no graphical client or recordings.

The optional split MySQL integration test in `tests/domain_gateway.py` requires Docker. It uses a disposable instance and interrupts a session after an interim save. The next login must restore exactly the checkpoint position, excluding movement after the checkpoint.

The optional Corinth test requires the private terrain and collision exports. It creates disposable characters, approaches the stairs on three paths, measures the maximum horizontal gap and verifies grounded arrival without GM movement. A synthetic shed must reject access from below and permit two successive opens on the landing. Three generated paths also cross the sloping log fence near Windsward. A level approach must stay blocked, then walk back to supported ground before logout.
