# Player action and movement runtime

Written 2026-12-30. The code is new. BlightedEmu (AGPL-3.0) and TrinityCore were read for facts and structure only, and no code was taken from either.

Status words: Implemented, Compiles, Automated checks passed, Awaiting real-client verification, Verified in real client. **Nothing here is verified in the real client yet.**

## Architecture review

| Part | Finding | Decision |
|---|---|---|
| `World`, 30 Hz step | Sound, deterministic, at most 5 catch-up steps | Kept |
| `PhysicalMap` | Sweeps, stairs, vault, ledge, water. Real-map tests pass | Kept, unchanged |
| `Session` steer, contact, reconcile | Applies every step, bounded by time and collision | Kept, unchanged |
| `MovementRecovery` | Checks support, space and time budget, remembers recent corrections | Kept, one accessor added |
| `ClientTraversal` | Jump and ledge following | Kept, now receives the better position |
| `ClientMotion` position | Took the camera distance as 4 m until measured, and could never measure under 2 m | Replaced when the switch is on |
| `ClientMotion` strides | Moved only along the held keys, so sideways error stayed until the stop | Bypassed when the switch is on |
| Action tracking | Combat, dodge and traversal each read keys. The client's own action name was thrown away | New `PlayerActionRuntime` |
| Own-position reply to the client | The server sends a record number divided by four and no place, so the game never reconciles gently | Not changed, see limitations |

**From BlightedEmu:** the original server moves the body for each input record from keys, facing and frame time, plus the action's own motion and the level. The camera is only a look direction. Their maintainers rejected trusting a client-side capsule, and this runtime does not either.

**From TrinityCore:** movement is validated, given a counter, and ignored while a teleport is not acknowledged. The same rule holds here: after a correction, records are ignored until it is acknowledged.

## What was measured

Source: 12 of the owner's own recordings of the original game, with the original server's position for each input record. They stay outside the repository and the server never reads them.

- The camera is 4.0 m from the character when sheathed, 3.0 m with a weapon drawn, 2.2 m or 3.0 m with ranged weapons, 1.0 m when aiming, about 4.8 m mounted. The great axe uses 4.0 m.
- With melee weapons the aim keys are a guard and the camera stays.
- Dodge: 0.5 s, about 4.4 m. The action flag is clear during it.
- Action names in the input equal the original server's animation state: 7 dodge, 8 ability, 10 attack, 26 fast move, 27 slow move or stop, 31 idle. The client named 28 of 77 attacks, 7 of 33 abilities, 6 of 68 dodges. The rest are inferred from keys.

## Result on the real map

Horizontal distance between the server body and the original server's position, 35,086 steps, both versions in the same build:

| | Median | 75% | 90% | 99% |
|---|---|---|---|---|
| Before, all | 0.62 m | 1.03 | 1.92 | 8.51 |
| Now, all | 0.08 m | 0.29 | 0.47 | 3.99 |
| Before, moving | 0.80 m | 1.32 | 2.40 | 11.22 |
| Now, moving | 0.11 m | 0.28 | 0.75 | 3.35 |
| Before, in an action | 0.86 m | 1.29 | 2.39 | 8.51 |
| Now, in an action | 0.21 m | 0.43 | 0.72 | 2.19 |

Corrections 12 before, 7 now. Blocked steps 468 before, 382 now. The runtime costs about 0.13 microseconds per input record. The world step is unchanged: about 1.3 microseconds typical, under 0.2 ms at 99%.

Limits of this test: it uses the world step and the stair retry, not the session's vault and climb recovery. The constants were tuned on these same recordings, so new play may do worse. More than 1 m off in height: 2,803 records before, 2,570 now. Two recordings (hatchet, spear) make up most of both, and the cause was not looked into.

Repeat it with `player_motion_score --map TERRAIN SCENE RULES FILES`.

## Files

`src/game/PlayerActions.*` action runtime. `src/game/PlayerMovement.*` input-led position. `tests/player_tests.cpp` regression tests. `tools/PlayerMotionScore.cpp` comparison tool. Small edits in `ClientMotion`, `MovementRecovery`, `WorldEntry`, `Gateway`, `InspectorFeed`, `WorldInspector`, `CMakeLists.txt`.

## Rules it keeps

- Keys, an action, a jump or fall, or a hit from the server let the body move. Turning, menus and Escape do not.
- Steps are limited to 5.8 m/s on foot and 9.5 m/s in an action, and a gap in the input counts for at most half a second. The session's own 8 m/s limit still applies, so a dodge trails by up to about 0.3 m.
- A client more than 16 m away is corrected as before.
- Only the simulated body is saved. An estimate never is.

## Try it and go back

- New movement: `tools/start/Play-Native-Slayer.bat`. It uses `build-slayer`, and nothing from the session is saved.
- Previous movement, same build: set `EVERWARD_PLAYER_RUNTIME=0` in that file. The log says `Native movement implementation=` at the start.
- Codex's build: `tools/start/Play-Native-Test.bat`, unchanged.
- Baseline from before this work: `var/baseline-slayer-20261230-1957` has the exe, sources, patch and hashes. Do not unpack the sources over newer work.
- Inspector for this build: `build-slayer\Release\World-Inspector.exe`. The channel is now v3, so older viewers do not connect to it.

## Real-client checklist

All of it is **Awaiting real-client verification**. Keep the Inspector open and note the time of anything wrong.

Actions
- [ ] Stop suddenly 10 times or more. Drift should settle under about 0.3 m.
- [ ] Turn the camera while standing still. The capsule must not move.
- [ ] Open inventory, map, storage and Escape. The capsule must not move.
- [ ] Standing jump, running jump
- [ ] Land on a fence and walk off
- [ ] Cage to roof
- [ ] Stairs up and down, then mounted
- [ ] Into and out of water
- [ ] Attack while moving, dodge in each direction, swap weapon while moving
- [ ] Fight moving enemies. Compare missed swings with the last session (42 landed, 34 missed)
- [ ] Take a heavy hit that pushes you. The capsule should follow.

Places
- [ ] Windsward and Corinth: stone stairs, log fences, hanging iron cage, storehouse roof, trading post cart, supply boxes, doorways, bridges
- [ ] Edengrove: tower, staircases, fences, platforms, crafting, storage
- [ ] Mourningdale: bridges, uneven ground, inland water, cliffs, slopes, mounted

## First real-client session, 2026-12-30 20:42

**Failed on one point:** the body stood on a log fence for 15 seconds, then the player was pulled back 24 m. The estimate was also 0.4 to 1.4 m too high. Both are changed since and await a new session. Look for `Native camera` and `Native obstacle left` in `native.log`.

## Second session and the original server, 2026-12-30

- **Second real-client session failed at a fence.** The player stood on it while the body stayed below. A wrong height correction after dismounting caused it. It is changed and awaits a new session.
- **A new recording of the original server at the same fence** showed that the wheel moves the camera by 4 m in two clicks, on foot and mounted. The runtime now follows it. Median body error in that recording went from 2.42 m to 0.25 m.
- **The body now follows the player's path every tick** (`PlayerCatchUp.hpp`), on the ground and in the air, without waiting. It never passes a solid, a step over 1 m must end on a surface, and saving still needs solid ground. In replays of that recording the body stays about 0.4 to 0.5 m from the original server's at the median, with no pull-back. `EVERWARD_MOVEMENT_LIMITS=1` brings back the stricter rule that waited half a second. Awaiting a real-client session.
- **Fast scrolling** (`CameraTrack.hpp`): after a wheel click the camera distance is worked out continuously from the keys, the camera line and the ground height, not from an assumed click length. On recorded movement with made-up steady scrolling the median error went from 16 to 0.34 m. A distance that changes without the wheel key is not detected. Awaiting a real-client session.
- **Falling while scrolling**: the tracker follows the player's own height with gravity and the camera line, so the body no longer hangs in the air after leaving a roof. Awaiting a real-client session.
- **Standing still after scrolling**: the height of the camera above the ground gives its distance. Awaiting a real-client session.
- **Open: walls and ground behind the player pull the camera in.** Confirmed in the recordings, not handled yet.

## Known limitations

- While the client may be on another level than the body, after a jump or fall, the height is not corrected until both agree again.

- **Vault, ledge climb, swimming and mounted physics are the existing code.** They get a better position, but no new traversal states were written. Mounted has one recording behind it and swimming none.
- The game still receives no gentle position updates. Sending correct record numbers and places must change together, and an earlier attempt at the numbers alone caused rubber-banding. It needs its own test with the real client.
- Contact and recovery phases read `active` until combat supplies its timings.
- Movement during an action follows the camera with a speed limit. The clips' own motion data is not used.
- Position can be several metres off for a moment after a long push or an unusual camera.
