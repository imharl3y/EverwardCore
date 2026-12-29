# Phase 8 trade skills

Use the native console to gather, fish, refine, craft and move items between a character's bag and settlement storage. These operations run on the independent database. They need no session recordings. The game client and its storage panel remain outside this console.

For a quick check without game files, run the synthetic tests from the EverwardCore root after building the Release targets.

```powershell
ctest --test-dir build-win -C Release -R "trades|gathering|fishing|crafting|storage|database" --output-on-failure
```

The integration test restarts the server between commands. It exercises node reservation, cancellation, gathering, crafting with ingredients split across the bag and shed, withdrawal and attempts from a second account.

## Prepare a private world

Use a fresh rules directory and a separate world database. Keep the baseline installation, saves and account data private. These PowerShell examples assume the nested checkout and the [Phase 7 rules](../README.md#phase-7-population) already exist.

```powershell
$py = '..\.venv-win\Scripts\python.exe'
$rules = 'var/phase8-rules'
$cfg = 'configs/phase8.local.conf'
New-Item -ItemType Directory -Path $rules -ErrorAction Stop
Copy-Item var/phase7-rules/*.json,var/phase7-rules/*.sqlite -Destination $rules
Copy-Item ../data/local/geometry/crafting.json,../data/local/geometry/stations.json -Destination $rules
& $py -B tools/trade_rules.py "$rules/trades.sqlite"
& $py -B tools/gathering_rules.py "$rules/gathering.sqlite"
```

For fishing, run the following additional export **only if the world uses the matching terrain**. Startup checks the terrain ID whenever the fishing database exists.

```powershell
& $py -B tools/fishing_rules.py "$rules/fishing.sqlite"
```

| Local inputs in the parent checkout | Native use |
| --- | --- |
| `data/nw.sqlite`, `data/local/geometry/levels.json` and `crafting.json` | Skill costs, rank rewards, post-cap progression and event XP in `trades.sqlite` |
| `data/local/geometry/gathering.json`, `placed-gathering.json`, `wild.sqlite` and `harvestables.sqlite` | Resource locations, tools, drop tables and skinning in `gathering.sqlite`. Stack limits in `gathering-items.json` |
| `data/local/geometry/stations.json` and `crafting.json` | Settlement keys, shed and station locations, recipe requirements and item definitions |
| `data/nw.sqlite`, `data/local/vitae.terrain` and `data/local/geometry/inland.json` | Optional `fishing.sqlite` and `fishing-items.json` for water surfaces, poles, catch rolls and stack limits |

Save these settings in `configs/phase8.local.conf`. For terrain, add the `terrain` and `scene` paths from your [Phase 4 configuration](../README.md#phase-4-movement-and-streaming) before the first save. A world without terrain skips resources that need a ground height from the map. Keep the same rule files across restarts. The world stores the gathering catalog ID and rejects a changed ID.

```ini
backend=sqlite
database=../var/phase8.sqlite
accounts=../../data/local/accounts.sqlite
levels=../var/phase8-rules/levels.json
equipment=../var/phase8-rules/equipment.json
combat=../var/phase8-rules
population=on
trades=on
```

To bring existing characters over, set `$b` to a **closed backup directory**. Import once into the empty world before advancing the clock. Enabling trades on an existing Phase 7 database cannot restore omitted trade history. Skip the import if you plan to create new characters.

```powershell
.\Start-EverwardCore.bat --config $cfg --import-characters "$b\terrain-world.sqlite"
.\Start-EverwardCore.bat --config $cfg --status
& $py -B tools/character.py characters
```

## Try a gathering job

Use a character ID returned by `characters`. The helper prompts for sign-in on each request. Run one EverwardCore writer per database and stop continuous simulation before issuing changes.

```powershell
$actor = 1
& $py -B tools/character.py enter $actor
& $py -B tools/character.py inventory $actor
& $py -B tools/character.py trades $actor
& $py -B tools/character.py resources $actor 25
```

Choose a nearby available node and set `$node` to its ID. Move into reach before starting and equip the required tool if one is listed. Once the job starts, stay still. Advance the clock by the reported number of ticks. A 30-tick step advances one second and also advances every active encounter.

```powershell
& $py -B tools/character.py gather $actor $node
& $py -B tools/character.py activity $actor
.\Start-EverwardCore.bat --config $cfg --ticks 30
& $py -B tools/character.py activity $actor
& $py -B tools/character.py inventory $actor
```

Jobs and resource depletion persist across process exits. Movement, death or leaving the simulation interrupts the job. Use `cancel ID` to release it manually. **An entered character can still be attacked after a restart.** Use `leave ID` when finished.

## Command reference

Use the following actions with `tools/character.py`. For direct `worldserver` calls prefix the action with `--`, specify the same config and pass the owner's valid session token as one line on standard input.

| Action | Behavior |
| --- | --- |
| `trades ID` | Inspect saved trade ranks and progress. |
| `resources ID RADIUS` | Find nodes and eligible nearby carcasses. The search extends up to 192 m. Discovery does not grant interaction range. |
| `gather ID NODE` | Reserve a node for an entered character. The server checks reach, skill, tool and available space before publishing the reward. |
| `waters ID`, `fish ID X Y` | Equip a supported pole and sample reachable water. Cast at world coordinates with a clear line to the surface. Samples are suggestions. |
| `activity ID`, `cancel ID` | Inspect or cancel a pending gathering or fishing job. |
| `stations ID RADIUS`, `recipes ID STATION` | Find station IDs and list recipes matching the station type and tier. |
| `recipe ID RECIPE` | Inspect the input slots and material choices. |
| `craft ID STATION RECIPE COUNT [CHOICE ...]` | Supply the number of crafts. Omit choices for fixed ingredients. For category recipes give one definition ID per ingredient in order, using 0 for each fixed input. |
| `sheds ID RADIUS`, `storage ID KEY` | Find the settlement's 32-character key and inspect stored slots. |
| `deposit ID KEY SLOT COUNT UUID` | Use the current bag slot and instance UUID from `inventory ID`. |
| `withdraw ID KEY SLOT COUNT UUID` | Use the current storage slot and instance UUID from `storage ID KEY`. Refresh the listings after a split or merge. |

Crafting spends bag items first, then materials from the station's own settlement. It checks the whole request before committing. Bring enough copper for the fee. The local minimum is one copper per request. Gathering and fishing advance on simulation ticks. Crafting resolves immediately and recipe cooldowns use elapsed wall time.

## Scope and limits

- Local access rules use 10 m from a station in three dimensions and 10 m horizontally from a shed. Sheds hold 500 slots per settlement. Storage weight, remote transfers, settlement tax and discounts are outside this phase.
- Trade XP uses the exported base rewards. Craft history records first completions independently. The server omits unverified XP multipliers, timed crafting animations and equipment-based crafting buffs.
- Gathering checks tool condition and speed. The current local export has no confirmed per-action wear cost. A depleted resource uses the saved regrowth deadline. Its collision mesh can remain in place.
- Fishing supports unbaited casts with eligible poles. The timing range is the overlap across the exported water tiers. The server resolves the cast automatically. Bait, hotspots, the reeling minigame and special reward branches are outside this phase. A roll outside the supported rewards can yield no catch.
