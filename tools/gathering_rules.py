"""Export local material stacks, gathering rules and spatial resources to a fresh directory."""
import argparse
from contextlib import closing
import hashlib
import json
import math
from pathlib import Path
import sqlite3
import uuid
import zlib

WILD = 1 << 40
PLACED = WILD + (1 << 39)
SLOTS = {None: 0, "Chopping": 33, "Cutting": 34, "Dressing": 35, "Mining": 36}
SCHEMA = """
CREATE TABLE metadata(format INTEGER,id TEXT);
CREATE TABLE rules(id INTEGER PRIMARY KEY,name TEXT,skill INTEGER,required INTEGER,seconds REAL,
                   slot INTEGER,xp INTEGER,event TEXT,root INTEGER,low REAL,high REAL);
CREATE TABLE tools(definition INTEGER PRIMARY KEY,slot INTEGER,speed REAL,wear INTEGER);
CREATE TABLE efficiency(skill INTEGER,rank INTEGER,speed REAL,PRIMARY KEY(skill,rank));
CREATE TABLE rolls(id INTEGER PRIMARY KEY,choose INTEGER,level INTEGER,maximum INTEGER);
CREATE TABLE entries(parent INTEGER,threshold INTEGER,target INTEGER,low INTEGER,high INTEGER);
CREATE TABLE nodes(id INTEGER PRIMARY KEY,rule INTEGER,x REAL,y REAL,z REAL);
CREATE TABLE skins(spawn INTEGER PRIMARY KEY,rule INTEGER);
"""


def skill_id(name):
    return zlib.crc32((name or "").lower().encode())


def export(folder, dest):
    def load(name):
        return json.loads((folder / name).read_text(encoding="utf8"))

    def readonly(name):
        return (folder / name).resolve().as_uri() + "?mode=ro"

    solid = load("gathering.json")
    placed = load("placed-gathering.json")
    with closing(sqlite3.connect(readonly("wild.sqlite"), uri=True)) as wild:
        (version, source_id, contents), = wild.execute("SELECT format,id,rules FROM metadata")
    wild = json.loads(contents)
    if (version, wild.get("ids"), solid["version"], placed["format"]) != (1, 2, 1, 1):
        raise ValueError("Unsupported gathering export")
    with closing(sqlite3.connect(readonly("harvestables.sqlite"), uri=True)) as scene:
        if scene.execute("SELECT format,id FROM metadata").fetchall() != [(1, solid["source"])]:
            raise ValueError("Harvestable scene changed")
        rates = list(scene.execute("SELECT DISTINCT gatherable,min_respawn,max_respawn FROM destructibles"))
    for key in ("rules", "tables", "skills"):
        for name, definition in placed["book"][key].items():
            if wild[key].setdefault(name, definition) != definition:
                raise ValueError(f"Conflicting {key} definition")
    tools, items, stacks = {}, {}, {}
    for book in (wild, placed["book"], solid):
        for tool in book["tools"]:
            spec = (SLOTS[tool["type"]], tool["efficiency"])
            if tools.setdefault(tool["index"], spec) != spec:
                raise ValueError("Conflicting gathering tools")
        drops = book["items"] if book is not solid else [
            d for rule in solid["rules"].values() for d in rule["drops"]]
        for row in drops:
            if items.setdefault(row["item"], row["index"]) != row["index"] or (
                    stacks.setdefault(row["index"], row["stack"]) != row["stack"]):
                raise ValueError("Conflicting material identifiers or stack sizes")
    # Bind the private catalog to its source versions and the unversioned placements.
    digest = hashlib.sha256((folder / "placed-gathering.json").read_bytes()).hexdigest()
    identity = str(uuid.uuid5(uuid.UUID(source_id), solid["id"] + ":" + digest))
    with closing(sqlite3.connect(dest, uri=True)) as db:
        db.execute("PRAGMA trusted_schema=OFF")
        db.execute("ATTACH DATABASE ? AS plants", (readonly("wild.sqlite"),))
        db.execute("ATTACH DATABASE ? AS trees", (readonly("harvestables.sqlite"),))
        db.executescript(SCHEMA)
        db.execute("INSERT INTO metadata VALUES(1,?)", (identity,))
        # The caches give maximum durability but no per-action wear cost.
        db.executemany("INSERT INTO tools VALUES(?,?,?,0)", ((i, *data) for i, data in tools.items()))
        db.executemany("INSERT INTO efficiency VALUES(?,?,?)", (
            (skill_id(name), i, speed) for name, spec in wild["skills"].items()
            for i, speed in enumerate(spec["efficiency"])))
        tables = {key: i for i, key in enumerate(sorted(wild["tables"]), 1)}
        for name, key in tables.items():
            spec = wild["tables"][name]
            if spec["by"] not in (None, "level"):
                raise ValueError("Unsupported resource condition")
            db.execute("INSERT INTO rolls VALUES(?,?,?,?)", (key, int(spec["any"]), int(bool(spec["by"])), spec["roll"]))
            for threshold, target, low, high in spec["entries"]:
                # Positive targets are item IDs, negative targets are nested rolls.
                value = 0 if target is None else -tables[target[1:]] if target.startswith("@") else items[target]
                db.execute("INSERT INTO entries VALUES(?,?,?,?,?)", (key, threshold, value, low, high))

        def rule(name, spec, root, low, high):
            return db.execute("INSERT INTO rules VALUES(NULL,?,?,?,?,?,?,?,?,?,?)",
                              (name, skill_id(spec["skill"]), spec["required_level"], spec["base_seconds"],
                               SLOTS[spec["tool"]], spec["xp"], spec["event"] or "", root, low, high)).lastrowid

        kinds = {name: rule(name, spec, tables[spec["table"]], *spec["respawn"])
                 for name, spec in sorted(wild["rules"].items())}
        db.execute("CREATE TEMP TABLE kinds_map(kind INTEGER PRIMARY KEY,rule INTEGER)")
        db.executemany("INSERT INTO kinds_map VALUES(?,?)",
                       [(k, kinds[n]) for k, n in db.execute("SELECT id,name FROM plants.kinds")])
        db.execute("INSERT INTO nodes SELECT n.id+?,m.rule,n.x,n.y,NULL FROM plants.nodes n JOIN kinds_map m USING(kind)",
                   (WILD,))
        db.execute("INSERT INTO skins SELECT spawn,rule FROM plants.carcasses JOIN kinds_map USING(kind)")
        if db.execute("SELECT count(*) FROM nodes WHERE id<? OR id>=?", (WILD, PLACED)).fetchone()[0]:
            raise ValueError("Invalid wild node ID")
        for ref, name, x, y, z in placed["nodes"]:
            raw = bytes.fromhex(ref)
            if len(raw) != 8 or raw[0] & 7 != 3 or not all(math.isfinite(v) for v in (x, y, z)):
                raise ValueError("Invalid placement")
            key = PLACED + ((int.from_bytes(raw, "little") >> 3) & ((1 << 39) - 1))
            db.execute("INSERT INTO nodes VALUES(?,?,?,?,?)", (key, kinds[name], x, y, z))
        # Solid foliage supplies independent probability checks for each material.
        next_table = len(tables)
        for name, low, high in sorted(rates):
            spec = solid["rules"][name]
            next_table += 1
            root = next_table
            db.execute("INSERT INTO rolls VALUES(?,0,0,0)", (root,))
            for drop in spec["drops"]:
                next_table += 1
                db.execute("INSERT INTO entries VALUES(?,0,?,1,1)", (root, -next_table))
                db.execute("INSERT INTO rolls VALUES(?,0,0,?)", (next_table, drop["max_roll"]))
                db.execute("INSERT INTO entries VALUES(?,?,?,?,?)",
                           (next_table, drop["threshold"], drop["index"], drop["low"], drop["high"]))
            ident = rule(name, spec, root, low, high)
            db.execute("""INSERT INTO nodes SELECT instance_id,?,x,y,z FROM trees.destructibles
                          WHERE gatherable=? AND min_respawn=? AND max_respawn=?""", (ident, name, low, high))
        db.execute("CREATE INDEX cells ON nodes(CAST(x/32 AS INTEGER),CAST(y/32 AS INTEGER))")
        counts = [db.execute(f"SELECT count(*) FROM {name}").fetchone()[0] for name in ("nodes", "skins", "rules")]
        db.commit()
    return {"version": 1, "items": [{"index": key, "stack": size} for key, size in sorted(stacks.items())]}, counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    dest = parser.parse_args().destination
    sidecar = dest.with_name("gathering-items.json")
    if dest.name != "gathering.sqlite" or sidecar.exists():
        parser.error("Expected a new gathering.sqlite and no existing gathering-items.json")
    dest.touch(exist_ok=False)
    try:
        items, (nodes, skins, rules) = export(Path(__file__).resolve().parents[2] / "data/local/geometry", dest)
        with sidecar.open("x", encoding="utf8") as out:
            json.dump(items, out)
    except BaseException:
        dest.unlink(missing_ok=True)
        raise
    print(f"Exported {nodes} resource nodes, {skins} skinning mappings and {rules} rules")


if __name__ == "__main__":
    main()
