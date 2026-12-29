# Phase 9 quests and dialogue

EverwardCore runs quest conversations, objective checks and rewards inside the native simulation. Use the console to test a character's journal across restarts. The original launcher still uses the separate baseline server. Neither recordings nor a game client are needed.

## Run the synthetic tests

With a Release build, run these checks from the repository root. They create temporary worlds and catalogs.

```powershell
ctest --test-dir build-win -C Release -R "quest|dialogue|journal|database" --output-on-failure
```

## Prepare a separate local world

Start with a working [Phase 8 setup](trades.md). These examples assume the nested source checkout. If the Phase 9 rules and configuration already exist, skip the exports. Both exporters expect new destinations.

```powershell
$py = '..\.venv-win\Scripts\python.exe'
$cfg = 'configs/phase9.local.conf'
$rules = 'var/phase9-rules'
New-Item -ItemType Directory -Path $rules -ErrorAction Stop
Copy-Item var/phase8-rules/*.json,var/phase8-rules/*.sqlite -Destination $rules
& $py -B tools/quest_rules.py "$rules/quests.sqlite"
& $py -B tools/dialogue_rules.py "$rules/dialogue.sqlite"
```

The two exports read your local data and produce private files.

| Input | Use |
| --- | --- |
| Parent `data/local/geometry/quests.json` format 2 | Objective IDs, task trees, NPC offers, achievements, reward events, item and progression rules |
| Parent `data/local/geometry/population.sqlite` and native `population.sqlite` | Creature categories matched to the native spawn list |
| Native equipment, crafting, loot and gathering catalogs | Validate item grants and stack sizes for `quest-items.json` |
| Parent `data/nw.sqlite`, `data/local/geometry/npcs.json` and `territories.json` | Achievement indices, standing eligibility, NPC placement, interaction radii, dialogue conditions, responses and topics |
| Parent `extracted/localization/en-us/*.loc.xml` | Localized text where available. Keys can appear when text is missing. |

Copy the settings from your Phase 8 configuration into `configs/phase9.local.conf`. Keep the matching terrain and scene paths, especially if you exported fishing. Use a separate world database and point all three rule paths at the new directory.

```ini
backend=sqlite
database=../var/phase9.sqlite
accounts=../../data/local/accounts.sqlite
levels=../var/phase9-rules/levels.json
equipment=../var/phase9-rules/equipment.json
combat=../var/phase9-rules
population=on
trades=on
quests=on
```

Keep the same quest catalog with each saved world. The database binds to its identity because task indices refer to that catalog's particular task ordering. A different identity can invalidate progress.

To import existing characters, set `$b` to a closed backup directory, then run the import once before you create characters or advance time. A new world can skip the import. A Phase 8 save by itself cannot recover quest data omitted during its earlier import.

```powershell
.\Start-EverwardCore.bat --config $cfg --import-characters "$b\terrain-world.sqlite"
.\Start-EverwardCore.bat --config $cfg --status
& $py -B tools/character.py characters
```

## Try a conversation

The helper selects the Phase 9 configuration first. It prompts for the owning account on every request. Stop any continuous EverwardCore writer before editing the world. The Python baseline can stay running.

Set `$actor` to your own character ID. Enter the world and find a speaker.

```powershell
$actor = 1
& $py -B tools/character.py enter $actor
& $py -B tools/character.py npcs $actor 50
```

The search radius can be up to 192 m. Move within the listed interaction range. Set `$npc` to the speaker's `npc` field, then use `talk` to inspect the available lines, response options and quest offers. The current conversation determines what the character can accept. If you see a greeting with no offers, check the character's level, current objectives and prerequisite achievements.

```powershell
& $py -B tools/character.py talk $actor $npc
```

Set `$quest` to a numeric `quest` value from an offer. A speaker can have dialogue without any available quests. A fresh character may have no offers at all when prerequisite achievements come from an earlier storyline outside this phase. Loading the achievement index only identifies saved achievements. It does not unlock them.

```powershell
& $py -B tools/character.py accept $actor $npc $quest
& $py -B tools/character.py journal $actor
& $py -B tools/character.py quest $actor $quest
```

Use the journal's task types, targets and required counts to complete objectives. When the journal reports `ready=1`, bring the required items in the character's bag to the named destination. Set `$destination` to that NPC's identifier. The giver and destination can differ.

```powershell
& $py -B tools/character.py turn-in $actor $destination $quest
& $py -B tools/character.py journal $actor
& $py -B tools/character.py inventory $actor
& $py -B tools/character.py leave $actor
```

Entering persists across requests. An entered character remains exposed to encounters whenever the simulation advances. Leaving ends participation and keeps the journal.

## Commands

| Helper action | Behavior |
| --- | --- |
| `npcs ID RADIUS` | List nearby speakers, positions, reach and territory. |
| `talk ID NPC [TOPIC]` | Talk to the local speaker or select a currently available topic ID. Conversations can advance tasks. |
| `accept ID NPC QUEST` | Start a quest offered at that conversation state, subject to prerequisites and journal limits. |
| `journal ID` | List active, tracked and completed objectives, Azoth and territory progress. |
| `quest ID QUEST` | Inspect a journal entry, current steps, destination and base rewards. |
| `pin ID QUEST`, `unpin ID QUEST` | Track or untrack an active objective. Up to eight can be pinned. |
| `abandon ID QUEST` | Remove an eligible objective and applicable mission items. |
| `turn-in ID NPC QUEST` | Recheck the destination and objectives, consume hand-in items and pay rewards in one save. |

For direct calls, prefix the action with `--`, supply the same configuration and pass the valid owner session token on standard input.

## Scope

- Task trees support ordered, parallel and partial containers. The world supplies kills, gathering, inventory counts, crafting, conversation events, levels and achievement changes. The journal stores per-character progress across sessions.
- Supported rewards include base XP, copper, catalog items, capped Azoth and standing for territories with an automatic standing rank table. A character at a cap can receive less than the preview. A failed hand-in leaves the journal and items unchanged.
- Exported template counts include mission templates and shared task definitions. They do not measure playable quest lines. NPC offers require an active speaker and matching conversation state. The exporter filters mandatory kills whose target is absent from the native spawn list and its categories. Availability of every material, topic or later step has not been established.
- Board generation, faction payouts, client-only screen events, voice playback and retail client UI integration are outside this phase. The server skips unsupported reward and task branches when evaluating offers.
- The importer preserves supported objective state, pins, tracking preferences, Azoth and standing. It rejects unsupported active mission shapes, unsettled rewards and unknown quest IDs. Newly accepted quests are pinned when space permits. Per-type automatic tracking preferences are preserved for future use.
