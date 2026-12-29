"""Bind client-only labels and placed node references to exported simulation catalogs."""
import argparse
from contextlib import closing
import hashlib
import json
from pathlib import Path
import sqlite3
import sys
import uuid

PLACED = (1 << 40) + (1 << 39)


def read(path):
    return closing(sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True))


def stock_rules(project):
    """Optional private export of the same per-item rules used by the baseline."""
    source = Path(__file__).resolve().parents[2]
    if not (project / "data/nw.sqlite").is_file() or not (source / "server/itemdb.py").is_file():
        return []
    sys.path.insert(0, str(source))
    try:
        from server import itemdb, storage
        with closing(itemdb.connect(project / "data/nw.sqlite")) as db:
            catalog = itemdb.ItemCatalog(db=db)
            rules = storage.ItemData(catalog, db=db)
            return [(i, rules.unit_weight(i), rules.ui_class(i)) for i in range(1, len(catalog)+1)]
    finally:
        sys.path.pop(0)


def export(geometry, directory):
    with read(directory / "population.sqlite") as population, read(geometry / "population.sqlite") as source:
        (version, identity), = population.execute("SELECT format,id FROM metadata")
        if version != 1 or source.execute("SELECT format,id FROM metadata").fetchall() != [(1,identity)]:
            raise ValueError("Population metadata mismatch")
        combat = json.loads((directory / "combat.json").read_text(encoding="utf8"))
        if combat["population_id"] != identity:
            raise ValueError("Combat catalog mismatch")
        rows = {}
        for key, base, level, archetype, name in source.execute(
                "SELECT id,base,level,archetype,name FROM spawns WHERE active=1 AND kind IN ('creature','npc')"):
            rows[key] = (base, level, archetype, name)
        actors = []
        for key, base, level in population.execute("SELECT id,base,level FROM spawns"):
            expected, rank, archetype, name = rows[key]
            if expected != base or level and rank != level:
                raise ValueError("Spawn metadata mismatch")
            kind, damage = "", 0
            if level:
                rule = combat["creatures"][base]
                kind = rule["type"]
                damage = combat["levels"][str(level)][1] * rule["damage_mod"] * combat["types"][kind][1]
            actors.append((key, archetype, name, kind, damage))

    solid = json.loads((geometry / "gathering.json").read_text(encoding="utf8"))
    raw = (geometry / "placed-gathering.json").read_bytes()
    placed = json.loads(raw)
    with read(geometry / "wild.sqlite") as wild:
        (source_id, document), = wild.execute("SELECT id,rules FROM metadata")
    digest = hashlib.sha256(raw).hexdigest()
    gather = str(uuid.uuid5(uuid.UUID(source_id), solid["id"] + ":" + digest))
    with read(directory / "gathering.sqlite") as db:
        if db.execute("SELECT format,id FROM metadata").fetchall() != [(1,gather)]:
            raise ValueError("Gathering metadata mismatch")
        refs = []
        for ref, kind, x, y, z in placed["nodes"]:
            value = int.from_bytes(bytes.fromhex(ref), "little")
            if len(ref) != 16 or value & 7 != 3:
                raise ValueError("Invalid placement")
            key = PLACED + ((value >> 3) & ((1 << 39)-1))
            row = db.execute("SELECT name,x,y,z FROM nodes JOIN rules ON rules.id=nodes.rule WHERE nodes.id=?",
                             (key,)).fetchone()
            if row != (kind, x, y, z):
                raise ValueError("Placement metadata mismatch")
            refs.append((key, ref))
    items = {}
    for book in (json.loads(document), placed["book"], solid):
        drops = book["items"] if book is not solid else [d for rule in solid["rules"].values() for d in rule["drops"]]
        for entry in drops + book["tools"]:
            items[entry["index"]] = entry["item"]

    # geometry can live on an SSD through a junction. Its sibling datasheet
    # database stays under the project, outside that junction.
    stock = stock_rules(geometry.absolute().parents[2])
    path = directory / "client-world.sqlite"
    path.touch(exist_ok=False)
    try:
        with closing(sqlite3.connect(path)) as db, db:
            db.executescript("""
                CREATE TABLE catalog(version INTEGER,population TEXT,gathering TEXT);
                CREATE TABLE actors(id INTEGER PRIMARY KEY, archetype TEXT, name TEXT, kind TEXT, damage REAL);
                CREATE TABLE places(id INTEGER PRIMARY KEY, ref TEXT NOT NULL UNIQUE);
                CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT NOT NULL);
                CREATE TABLE stock(id INTEGER PRIMARY KEY, weight INTEGER NOT NULL, category TEXT NOT NULL);
            """)
            db.execute("INSERT INTO catalog VALUES (2,?,?)", (identity,gather))
            db.executemany("INSERT INTO actors VALUES (?,?,?,?,?)", actors)
            db.executemany("INSERT INTO places VALUES (?,?)", refs)
            db.executemany("INSERT INTO items VALUES (?,?)", items.items())
            db.executemany("INSERT INTO stock VALUES (?,?,?)", stock)
    except BaseException:
        path.unlink(missing_ok=True)
        raise
    print(f"Bound {len(actors)} spawns, {len(refs)} placements, {len(items)} item labels, {len(stock)} storage rules.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rules", type=Path)
    parser.add_argument("--geometry", type=Path, default=Path(__file__).resolve().parents[2]/"data/local/geometry")
    args = parser.parse_args()
    export(args.geometry, args.rules)
