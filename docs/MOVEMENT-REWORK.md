# Movement rework: findings and proposed plan (2026-12-30, updated 12-31)

Status: **Investigating. Client reading finished, no code changed, nothing tested live.** The camera path stays the default and stays selectable.

## What is wrong
- **Measured, original server:** each input record moves the player by its keys, yaw and frame time. About 95 % of records are answered with the full record number and the resulting place, about 52 ms later. The camera in record n shows the body after record n-1.
- **Code, ours:** the feet are estimated from the camera, whose distance is never sent. The reply carries `sequence_/4` and no place (`WorldEntry::tick`). Nothing brings client and server back together except a hard teleport.
- **Inferred:** this is the root of the falls and slow settling. Not proven.

## What the client does with our reply (client code, build 25810808, rechecked by a second reader, 2026-12-31)
Nothing here was tested in a running game.
- It keeps its last 60 records and looks ours up by the exact 16-bit number. Not found: no place or action comparison. That is our normal case today.
- **Place:** it takes our place for record n minus its own stored place for n. Up to .01 m is ignored. Standing, up to .3 m flat and .5 m vertical waits until the next step. Otherwise it is eased by 20 % per record (30 % when `dataBits` bit 5 is set). Over 1 m (up to 3 m after skipped numbers) it is applied at once.
- **Action:** state and sequence must match per layer, for some states also the start record. A difference can roll the player back to our place and replay the later inputs, even if the place is right. Whether that is switched on in normal play is unknown (`+0x16D3`).
- A reply with 0 action layers has no layer to compare. Possible shortcut for a test; the original did not use it in normal play, and a rollback for another reason could then leave the player without an action.
- A new number without a place means "you are still at the last place I sent". Number and place always go together.
- A changed teleport id (low 4 bits) empties the history and places the player directly.
- Never build the place from the camera each record: a fixed offset pushes the player without end.
- Suspected, not seen: `sequence_/4` can match again when the number wraps, after about 36 to 55 minutes, and pull the player to an old place.

Walking states can be computed from keys: 26 run, 27 slow, backwards or stopping, 31 idle, 14 jump, 11 vault or climb. At real changes the rules are right in 88 % of cases, so not yet good enough to send.

## Other players (12 own recordings and Claude-Capture, 13 community ones)
The original sends each nearby player's record number, time, place, facing, action state, start record and sequence in the same movement fragment. 19 vaults or climbs of 12 other players all came this way. In 8 of 8 own vaults the client named the ledge once, at the start. How the client draws other players (`0x144873BF0`) has not been read.

## How good keys alone are (recordings not used for fitting)
| Case | Median | 90 % |
|---|---|---|
| Walking and running, over .1 s | .017 m | .10 m |
| Walking and running, after 1 s | .19 m | .75 m |
| All play on foot with actions, after 1 s | .41 m | 2.43 m |

Drift after 1 s matters less once the client follows our place. Attacks, abilities and riding need their own motion data. Walls and slopes have not been tested from keys alone.

## Plan
1. Done: read the client's reply handling.
2. **Built 2026-12-31, passed in the real game 2026-12-31 (`tools/start/Play-Reply-Test.bat`), standing still only.** **Standing test in the real client, about 2 minutes, spare character, behind `EVERWARD_REPLY_PROBE=1`.** Old reply first as a baseline, then one stored place, then that place .6 m to one side and to the other, with 0 action layers. The place is stored once and never read from the live body, which follows the camera. Expected: the camera moves .25 to .45 m and stops. The probe switches itself off after an unexplained jump over .5 m. After a teleport, hold the exact place that the teleport sent. **Stop if the camera does not move, or if the pose breaks.**
3. **Walking done 2026-12-31 (`PlayerSim`), falls and walls still weak.** Offline: walking, slopes, walls and falling from keys. The simple walker in the first draft was .4 m ahead at every start, so starts and stops must be fitted first (under .1 m).
4. **Run in the real game 2026-12-31 (`tools/start/Play-Walk-Test.bat`): plain walking and running agree to .01 to .07 m. Turning from left to right did not; the missing turn-about clip went in and passed the next run (.11 m at most).** Second session: walking with and without a deliberate sideways step, against a baseline.
5. Live on foot behind `EVERWARD_MOVEMENT=keys`, with a ledge drop while scrolling as a pass condition.
6. **Jumps and falls built 2026-12-31. In the real game the same day the flight of every jump agreed; the landing did not when the keys were released near it (about .3 m), corrected and passed in the next run. Letting go of the keys in the air now slows the flight, waiting for the next run. Dodges built the same day from 182 recorded ones, waiting for the same run.** Next: vaults from the named ledge, riding, attacks and abilities, each with its own test. Until then the camera leads during those moves. In the real game on 2026-12-31 the air slowdown and the dodges agreed, except a dodge while exhausted: the client recovers after about 2.4 s, the original and our server after about 4.6 s, so it starts dodges we refuse (see DEVELOPMENT-STATUS.md). A dodge into a wall is not tested.
   **Vaults, climbs and steps built 2026-12-31 from 30 recorded ones.** The client names the obstacle once: kind, clip, point on the edge, length, direction and rise. The body is brought to the edge in the first .1 s and then follows the game's own clip; the keys take over again at a fixed time (.33 s low step, .47 s high step and vault, 1.0 s low climb, 1.33 s high climb). A vault stretches with the length of the obstacle. In the real game the same day vaults, low climbs and one high step agreed. High climbs and small steps were not tried. Edges of low objects did not agree (body shape suspected, see DEVELOPMENT-STATUS.md).
   **Edges built 2026-12-31, failed in the real game the same day: the client slides off an edge with an open drop under the middle of the body, ours stays. Corrected the same day and verified in the real game (steep rock too, in the session of 16:58): without a surface within .30 m under its middle the body slides off as a fall would. See DEVELOPMENT-STATUS.md.** The body of a player led by the keys has the size in the game's own player file, .41 m and 70 degrees for contacts; hills stay at 45, because 70 there was clearly farther from the recordings. Creatures and the camera path keep .35 m and 45.
   **Guards, aiming, first light strikes, riding and wading built 2026-12-31, waiting for the real game.** Left with the camera: other strikes and abilities, deep water (no recording), settlements while riding. See DEVELOPMENT-STATUS.md.
7. Send the same movement to a second player. **The movement part is built (`PlayerShow`, `PlayerViews`) and not connected:** the server takes one login per process.
8. Remove the camera path only after real-client proof and the owner's agreement.

Main risk: switching between the two methods. 36 % of moving records in the (combat-heavy) recordings are actions, jumps or riding.

To agree with Codex before step 2: the movement packet in `WorldEntry::tick`. Before step 5: one shared dodge rule, the order of input, movement and combat within a tick, and the shared movement packet.
