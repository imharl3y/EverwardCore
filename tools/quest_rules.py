"""Compile local quest tables and active creature categories for the C++ world."""

import argparse
from collections import Counter
from contextlib import closing
import hashlib
import json
from pathlib import Path
import sqlite3
import uuid
import zlib

SCHEMA = """
CREATE TABLE metadata(format INTEGER,id TEXT,azoth_cap INTEGER);
CREATE TABLE quests(key INTEGER PRIMARY KEY,id TEXT,type TEXT,destination TEXT,achievement TEXT,requires_achievement TEXT,level INTEGER,repeatable INTEGER,abandonable INTEGER,unsupported INTEGER,xp INTEGER,copper INTEGER,standing INTEGER,azoth INTEGER,chance INTEGER,tokens INTEGER,reputation INTEGER);
CREATE TABLE tasks(quest INTEGER,idx INTEGER,id TEXT,type TEXT,name TEXT,target TEXT,topic TEXT,tag TEXT,quantity INTEGER,definition INTEGER,chance INTEGER,stay INTEGER,x REAL,y REAL,radius REAL,PRIMARY KEY(quest,idx));
CREATE TABLE children(quest INTEGER,parent INTEGER,ordinal INTEGER,child INTEGER,PRIMARY KEY(quest,parent,ordinal));
CREATE TABLE offers(quest INTEGER,npc TEXT,PRIMARY KEY(quest,npc));
CREATE TABLE rewards(quest INTEGER,definition INTEGER,quantity INTEGER,PRIMARY KEY(quest,definition));
CREATE TABLE families(base TEXT,tag TEXT,PRIMARY KEY(base,tag));
CREATE TABLE standing(step INTEGER PRIMARY KEY,cost INTEGER);
CREATE TABLE mission_items(definition INTEGER PRIMARY KEY);
CREATE TABLE achievements(number INTEGER PRIMARY KEY,name TEXT);
CREATE TABLE standing_territories(id INTEGER PRIMARY KEY);
"""


def key(name):
    return zlib.crc32(name.lower().encode("ascii"))


def amount(value):
    # The local converter keeps some sheet cells as decimal strings.
    # As in the local reward engine, #REF! is not a standing grant.
    if value == "#REF!":
        return 0
    result = int(float(value))
    if result < 0 or result > 2**31 - 1:
        raise ValueError("Reward outside the supported range")
    return result


def creature_tags(folder, rules):
    source = (folder / "population.sqlite").resolve().as_uri() + "?mode=ro"
    native = (rules / "population.sqlite").resolve().as_uri() + "?mode=ro"
    with closing(sqlite3.connect(native, uri=True)) as world:
        bases = {name for name, in world.execute("SELECT DISTINCT lower(base) FROM spawns WHERE civilian=0")}
    tags = set()
    with closing(sqlite3.connect(source, uri=True)) as population:
        rows = population.execute("""SELECT DISTINCT lower(base),lower(categories)
            FROM spawns WHERE active=1 AND kind='creature'""")
        by_base = {}
        for base, categories in rows:
            if base not in bases:
                continue
            values = {v.strip() for v in (categories or "").split(",") if v.strip()}
            if by_base.setdefault(base, values) != values:
                raise ValueError("Ambiguous creature family")
            tags.update((base, v) for v in values)
    return sorted(tags), bases | {tag for base, tag in tags}


def catalog(folder, doc):
    # A gear reward is grantable only with a corresponding equipment rule.
    # Reject conflicting stack maxima before publishing any sidecar.
    gear = json.loads((folder / "equipment.json").read_text(encoding="utf8"))["items"]
    stacks = {}
    for filename in ["equipment", "crafting", "loot", "fishing-items", "gathering-items"]:
        path = folder / (filename + ".json")
        if path.exists():
            items = json.loads(path.read_text(encoding="utf8"))["items"]
            if isinstance(items, list):
                items = {item["index"]: item for item in items}
            for index, item in items.items():
                if stacks.setdefault(int(index), item["stack"]) != item["stack"]:
                    raise ValueError("Conflicting item catalogs")
    definitions = {}
    grants = {}
    for name, (index, stack, material) in doc["items"].items():
        if not 0 < index < 2**20 or not 0 < stack <= 10000 or stacks.get(index, stack) != stack:
            raise ValueError("Invalid quest item stack limit")
        definitions[name] = index
        if material or str(index) in gear:
            grants[index] = stack
    return definitions, grants


def progressions(folder):
    source = (folder.parents[1] / "nw.sqlite").resolve().as_uri() + "?mode=ro"
    with closing(sqlite3.connect(source, uri=True)) as db:
        (name,), = db.execute("SELECT name FROM sqlite_master WHERE type='table' "
                              "AND name LIKE '%javelindata_categoricalprogression'")
        quoted = '"' + name.replace('"', '""') + '"'
        rows = db.execute(f"SELECT CategoricalProgressionId FROM {quoted} "
                          "WHERE RankTableId='Territory_Standing' AND AutoRankUp=1")
        territories = sorted(int(key) for key, in rows)
        # Dialogue can require achievements absent from the subset of tasks
        # supported by quests.json. Preserve their imported numeric identities.
        (name,), = db.execute("SELECT name FROM sqlite_master WHERE type='table' "
                              "AND name LIKE '%javelindata_achievements'")
        quoted = '"' + name.replace('"', '""') + '"'
        achievements = {}
        for label, number in db.execute(f"SELECT AchievementID, AchievementIndex FROM {quoted}"):
            if not label or int(number) != number or number < 0 or label.lower() in achievements:
                raise ValueError("Invalid achievement mapping")
            achievements[label.lower()] = int(number)
        if len(set(achievements.values())) != len(achievements):
            raise ValueError("Duplicate achievement number")
        return territories, achievements


def export(folder, output):
    source = (folder / "quests.json").read_bytes()
    doc = json.loads(source)
    if doc["format"] != 2:
        raise ValueError("Need the format 2 quest export")
    definitions, grants = catalog(output.parent, doc)
    families, targets = creature_tags(folder, output.parent)
    territories, achievements = progressions(folder)
    if not doc["achievements"].items() <= achievements.items():
        raise ValueError("Quest achievements do not match the local tables")
    offers = {(key(quest), npc.lower()) for npc, names in doc["npcs"].items() for quest in names}
    npc_quests = {quest for quest, _ in offers}
    # Bind saves to the logical inputs, independent of SQLite row layout.
    fingerprint = hashlib.sha256(source)
    fingerprint.update(json.dumps([families, grants, territories, sorted(targets), achievements],
                                  sort_keys=True).encode())
    identity = str(uuid.UUID(bytes=fingerprint.digest()[:16], version=5))
    progression = doc["progressions"]
    standing = progression["standing"]
    while standing and standing[-1] == 0:
        standing.pop()

    with closing(sqlite3.connect(output)) as db, db:
        db.executescript(SCHEMA)
        db.execute("INSERT INTO metadata VALUES(1,?,?)", (identity, progression["azoth"]))
        db.executemany("INSERT INTO standing VALUES(?,?)", enumerate(standing))
        db.executemany("INSERT INTO standing_territories VALUES(?)", [(i,) for i in territories])
        db.executemany("INSERT INTO offers VALUES(?,?)", sorted(offers))
        db.executemany("INSERT INTO families VALUES(?,?)", families)
        db.executemany("INSERT INTO achievements VALUES(?,?)", [(i, name) for name, i in achievements.items()])
        db.executemany("INSERT INTO mission_items VALUES(?)",
                       [(definitions[name],) for name in doc["mission_items"] if name in definitions])

        for name, quest in doc["objectives"].items():
            q = key(name)
            event = doc["events"][quest["SuccessGameEventId"].lower()] if quest.get("SuccessGameEventId") else {}
            rewards = Counter()
            blocked = False
            for item, count in [(quest.get("ItemRewardName"), quest.get("ItemRewardQty", 1)),
                                (event.get("ItemReward"), event.get("ItemRewardQty", 1))]:
                if item:
                    index = definitions.get(item.lower())
                    if index not in grants:
                        blocked = True
                    else:
                        rewards[index] += max(1, amount(count))
            db.executemany("INSERT INTO rewards VALUES(?,?,?)", [(q, i, n) for i, n in rewards.items()])
            # Each occurrence gets its own durable post-order index, including
            # repeated uses of a shared subtask. Preserve authored child order.
            tasks = []

            def visit(task_id, depth, required=True):
                nonlocal blocked
                if depth > 32 or len(tasks) >= 4096:
                    raise ValueError("Excessive task tree")
                row = doc["tasks"][task_id.lower()]
                kind = row["Type"].lower()
                children = [visit(row[k], depth+1, required and kind != "partialtaskcontainer")
                            for k in ("SubTask1", "SubTask2", "SubTask3", "SubTask4", "SubTask5") if row.get(k)]
                idx = len(tasks)
                item = row.get("ItemName", "").lower()
                definition = definitions.get(item, 0) if "item" in kind else 0
                if row.get("ResetOnCondition") or (definition and definition not in grants):
                    blocked = True
                target = row.get("ItemDropVC") or row.get("CraftingRecipeId") or row.get("KillEnemyType") or ""
                # Only mandatory kills can rule out a whole NPC objective.
                # Never substitute another enemy or reject an optional branch.
                if required and q in npc_quests and kind == "taskkillcontribution":
                    names = {v.strip() for v in target.lower().split(",") if v.strip()}
                    if not names.intersection(targets):
                        blocked = True
                tasks.append((q, idx, row["TaskID"], kind, item, target.lower(), row.get("UIScreenTag", "").lower(),
                              row.get("InteractTag", "").lower(), max(1, int(row.get("TargetQty", 1))),
                              definition, int(row.get("ItemDropProbability", 0)), int(row.get("StayActive", 0)),
                              float(row.get("MapMarkerWorldPositionX", 0)), float(row.get("MapMarkerWorldPositionY", 0)),
                              float(row.get("MapMarkerWorldDistanceThreshold", 0))))
                db.executemany("INSERT INTO children VALUES(?,?,?,?)",
                               [(q, idx, ordinal, child) for ordinal, child in enumerate(children)])
                return idx

            visit(quest["Task"], 0)
            db.executemany("INSERT INTO tasks VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)", tasks)
            db.execute("INSERT INTO quests VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)", (
                q, name, quest["Type"], quest.get("NpcDestinationId", "").lower(),
                quest.get("AchievementId", "").lower(), quest.get("RequiredAchievementId", "").lower(),
                int(quest.get("RequiredLevel", 0)), int(quest.get("Repeatable", 0)),
                int(quest["CanBeAbandoned"]), int(blocked),
                amount(quest.get("ExperienceReward", 0)) + amount(event.get("UniversalExpAmount", 0)),
                amount(event.get("CurrencyReward", 0)), amount(event.get("TerritoryStanding", 0)),
                amount(event.get("AzothReward", 0)), int(100 * float(event.get("AzothRewardChance", 1))),
                amount(event.get("FactionTokens", 0)), amount(event.get("FactionReputation", 0))))
        counts = [db.execute(f"SELECT count(*) FROM {table}").fetchone()[0] for table in ("quests", "tasks", "offers")]
    return {"version": 1, "items": [{"index": i, "stack": n} for i, n in sorted(grants.items())]}, counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    output = parser.parse_args().destination
    items = output.with_name("quest-items.json")
    if output.name != "quests.sqlite" or items.exists():
        parser.error("Use a new quests.sqlite and quest-items.json beside equipment.json")
    output.touch(exist_ok=False)
    try:
        materials, (quests, tasks, offers) = export(Path(__file__).resolve().parents[2] / "data/local/geometry", output)
        with items.open("x", encoding="utf8") as stream:
            json.dump(materials, stream)
    except BaseException:
        output.unlink(missing_ok=True)
        raise
    print(f"Exported {quests} objective templates with {tasks} task instances and {offers} NPC offers")


if __name__ == "__main__":
    main()
