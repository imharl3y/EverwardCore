"""Compile the local spawn index, creature slices and sight adjustments.

Run inside the parent checkout with a new path named population.sqlite.
The source UUID stays aligned with combat and loot. Only active authored
civilians and creatures supported by combat rules are exported.
"""
import argparse
from contextlib import closing
import json
import math
from pathlib import Path
import sqlite3
import uuid


SCHEMA = """
    CREATE TABLE metadata(format INTEGER,id TEXT);
    CREATE TABLE spawns(
        id INTEGER PRIMARY KEY,base TEXT,level INTEGER,x REAL,y REAL,z REAL,
        hostile INTEGER,prey INTEGER,civilian INTEGER,yaw REAL,walk REAL,run REAL,
        sight REAL,cone REAL,combatSight REAL,combatCone REAL,leash REAL,ambientLeash REAL,
        respawnTicks INTEGER,windupTicks INTEGER,alertTicks INTEGER,pathMode INTEGER,behavior TEXT);
    CREATE VIRTUAL TABLE bounds USING rtree(id,x0,x1,y0,y1);
    CREATE TABLE waypoints(spawn INTEGER,seq INTEGER,x REAL,y REAL,z REAL,PRIMARY KEY(spawn,seq));
    CREATE TABLE vision(gap INTEGER PRIMARY KEY,delta REAL);
"""


def positive(value):
    return value if type(value) in (float, int) and 0 < value < math.inf else 0


def pair(values):
    return values if isinstance(values, list) and len(values) == 2 else (0, 0)


def vision(values):
    angle, radius = map(positive, pair(values))
    if not (0 < angle <= 360 and radius):
        return 0, 0
    return radius, math.radians(angle)


def spawn(row, combat, catalog):
    key = row["id"]
    base = row["base"]
    civilian = row["kind"] == "npc"
    level = 0 if civilian else row["level"]
    if not civilian:
        rule = combat["creatures"].get(base, {})
        modifier = combat["types"].get(rule.get("type"))
        stats = combat["levels"].get(str(level))
        if not modifier or not stats or math.floor(math.floor(stats[0]) * rule["health_mod"]) * modifier[0] < 1:
            return None
    if not base or not all(math.isfinite(row[k]) for k in ("x", "y", "z", "yaw")):
        raise ValueError("Invalid placement")
    variants = [] if civilian else catalog["spawns"].get(str(key), [])
    # Choose the same variant for perception, movement and first contact.
    source = catalog["slices"].get(variants[key % len(variants)], {}) if variants else {}
    sense = source.get("sense", {})
    contact = positive(source.get("anim", {}).get("windup"))
    windup = max(3, min(120, round(contact * 30))) if contact else 0
    prey = not civilian and not row["hostile"] and (
        "Prey" in map(str.strip, (row["categories"] or "").split(",")) or not row["damage"])
    return (key, base, level, row["x"], row["y"], row["z"], row["hostile"], int(prey), int(civilian),
            row["yaw"], positive(sense.get("walk")), positive(sense.get("run")),
            *vision(sense.get("amb")), *vision(sense.get("cmb")),
            *map(positive, pair(sense.get("leash"))), math.ceil(positive(row["respawn"]) * 30),
            windup, round(positive(sense.get("delay")) * 30),
            -1 if row["path_mode"] is None else row["path_mode"], row["behavior"])


def export(data, destination):
    folder = data / "local" / "geometry"
    combat = json.loads((folder / "combat.json").read_text(encoding="utf8"))
    catalog = json.loads((folder / "creatures.json").read_text(encoding="utf8"))
    if catalog["format"] != 1 or combat["version"] != 1:
        raise ValueError("Unsupported creature or combat format")

    def readonly(path):
        return closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True))

    with readonly(folder / "population.sqlite") as src, readonly(data / "nw.sqlite") as sheets:
        src.execute("PRAGMA trusted_schema=OFF")
        src.execute("BEGIN")
        (version, identity), = src.execute("SELECT format,id FROM metadata")
        if version != 1 or identity != str(uuid.UUID(identity)) or combat["population_id"] != identity:
            raise ValueError("Population and combat rules must match")
        src.row_factory = sqlite3.Row
        sql = "SELECT * FROM spawns WHERE active=1 AND kind IN ('npc','creature') ORDER BY id"
        rows = [s for row in src.execute(sql) if (s := spawn(row, combat, catalog))]
        routes = {s[0] for s in rows if s[-1] == "patrol"}
        points = [tuple(p) for p in src.execute("SELECT spawn,seq,x,y,z FROM waypoints ORDER BY spawn,seq")
                  if p[0] in routes]
        if not rows or {p[0] for p in points} != routes:
            raise ValueError("Missing population data or patrol routes")
        adjustments = sheets.execute('SELECT LevelDisparity, VisionDistanceAdjustment FROM '
                                     '"sharedassets/springboardentitites/datatables/javelindata_aileveldisparity"')
        levels = [(int(k), v) for k, v in adjustments if math.isfinite(k) and int(k) == k and math.isfinite(v)]

    destination.touch(exist_ok=False)
    try:
        with closing(sqlite3.connect(destination)) as db, db:
            db.executescript(SCHEMA)
            db.execute("INSERT INTO metadata VALUES(1,?)", (identity,))
            db.executemany("INSERT INTO spawns VALUES(" + ",".join("?" * len(rows[0])) + ")", rows)
            db.executemany("INSERT INTO waypoints VALUES(?,?,?,?,?)", points)
            db.executemany("INSERT INTO vision VALUES(?,?)", levels)
            db.execute("INSERT INTO bounds SELECT id,x,x,y,y FROM spawns")
            count, civilians, windups = db.execute(
                "SELECT count(*),sum(civilian),sum(windupTicks>0) FROM spawns").fetchone()
    except BaseException:
        destination.unlink(missing_ok=True)
        raise
    print(f"Exported {count-civilians} creatures, {civilians} civilians, "
          f"{len(routes)} patrol routes, {windups} contact times and {len(levels)} sight adjustments")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    if args.destination.name != "population.sqlite":
        parser.error("Expected a new destination named population.sqlite")
    export(Path(__file__).resolve().parents[2] / "data", args.destination)
