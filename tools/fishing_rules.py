"""Export unmodified, unbaited casts and surface water from local installation data."""
import argparse
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from server.itemdb import ItemCatalog
from server.local_inland import WaterMap


SCHEMA = """
CREATE TABLE config(version,terrain,ocean,first,last);
CREATE TABLE poles(definition INTEGER PRIMARY KEY,minimum,maximum,reel);
CREATE TABLE skills(rank INTEGER PRIMARY KEY,bonus);
CREATE TABLE drops(salt,lo,hi,small,large,definition,xp);
CREATE TABLE vertices(surface,ordinal,x,y,z,PRIMARY KEY(surface,ordinal)) WITHOUT ROWID;
"""


def roll_ranges(tables, name):
    values, odds, qty = (tables[name + part] for part in ("", "_Probs", "_Qty"))
    if values["AND/OR"] != "OR" or odds["MaxRoll"] != 100000:
        raise ValueError(f"Unsupported fishing table {name}")
    items = [k for k in values.keys() if k.startswith("Item") and values[k]]
    bounds = [int(odds[k]) for k in items] + [100000]
    for k, lo, hi in zip(items, bounds, bounds[1:]):
        if int(qty[k]) != 1 or lo >= hi:
            raise ValueError(f"Unsupported fishing branch {name} {k}")
        yield lo, hi, values[k]


def drops(rows, catalog):
    tables = {r["LootTableID"]: r for r in rows("loottables_fishing")}
    buckets = rows("lootbuckets_fishing")
    columns = {buckets[0][k]: k[len("LootBucket"):] for k in buckets[0].keys()
               if k.startswith("LootBucket") and buckets[0][k]}
    xp = {r["Id"].lower(): int(r["FishingXp"]) for r in rows("fishing_catchables")
          if r["FishingXp"] and not r["RewardGameEventId"] and int(r["FishingXp"]) == r["FishingXp"]}
    for salt, water in enumerate(("Fresh", "Salt")):
        for lo, hi, target in roll_ranges(tables, water + "waterFishRarity"):
            if target.startswith("[LTID]" + water + "Fish") and target.endswith("Size"):
                branches = roll_ranges(tables, target[6:])
            else:
                branches = [(0, 100000, target)]
            for small, large, leaf in branches:
                # Unknown branches (e.g. chest subrolls) leave an empty interval.
                # Never renormalise the other rarity or size thresholds.
                if not leaf.startswith("[LBID]"):
                    continue
                col = columns[leaf[6:]]
                for r in buckets:
                    name = r["Item" + col]
                    if not name or r["Tags" + col] or r["Quantity" + col] != 1:
                        continue
                    if name.lower() not in xp:
                        continue
                    index = catalog.index(name)
                    if index and catalog.max_stack(index):
                        yield salt, lo, hi, small, large, index, xp[name.lower()]


def span(pair):
    lo, hi = map(float, pair.split("-"))
    if not 0 < lo <= hi:
        raise ValueError("Invalid fishing range")
    return lo, hi


def shared_ticks(water, field):
    # No verified conversion from depth to fishing tier. Use only times
    # within every supported water tier, leaving all six ranges intact.
    intervals = [span(r[field]) for r in water]
    lo = max(a for a, _ in intervals)
    hi = min(b for _, b in intervals)
    if len(intervals) != 6 or lo > hi:
        raise ValueError("Unsupported fishing water table")
    return int(lo * 30), int(hi * 30)


def vertices(inland):
    WaterMap(inland)  # Validate ring dimensions and map version before conversion.
    data = json.loads(inland.read_text(encoding="utf-8"))
    falls = set(data.get("waterfalls", []))
    surface = 0
    for index, (_, ring, level) in enumerate(data["surfaces"]):
        if index in falls:
            continue
        for ordinal, point in enumerate(ring):
            yield surface, ordinal, point[0], point[1], point[2] if level is None else level
        surface += 1


def export(src, dest):
    src.execute("PRAGMA trusted_schema=OFF")
    def rows(name):
        names = [r[0] for r in src.execute("SELECT name FROM sqlite_master WHERE type='table'")
                 if r[0].endswith("/javelindata_" + name)]
        if len(names) != 1:
            raise ValueError("Expected one local table for " + name)
        return src.execute('SELECT * FROM "' + names[0].replace('"', '""') + '"').fetchall()

    catalog = ItemCatalog(db=src)
    src.row_factory = sqlite3.Row
    local = ROOT / "data/local"
    with (local / "vitae.terrain").open("rb") as stream:
        terrain = json.loads(stream.read(4096))
    water = rows("fishing_water")
    nibble = shared_ticks(water, "TimeToNibbleSecondsRange")
    bite = shared_ticks(water, "TimeToBiteSecondsRange")
    dest.executescript("PRAGMA trusted_schema=OFF;\n" + SCHEMA)
    dest.execute("INSERT INTO config VALUES(1,?,?,?,?)",
                 (terrain["id"], terrain["ocean"], nibble[0] + bite[0], nibble[1] + bite[1]))
    for pole in rows("fishing_poles"):
        if any(pole[k] != 0 for k in ("FishRarityRollModifier", "FishSizeRollModifier",
                                      "SummerFishRarityRollModifier")):
            continue
        definition = catalog.index(pole["Id"])
        if not definition:
            continue  # A NULL INTEGER PRIMARY KEY would allocate an unrelated ID.
        dest.execute("INSERT INTO poles VALUES(?,?,?,?)",
                     (definition, *span(pole["CastDistanceRange"]),
                      int(30 * pole["FishReelTimeSeconds"])))
    dest.executemany("INSERT INTO skills VALUES(?,?)",
                     ((int(r["Level"]), r["FishingMaxCastDistanceBonus"]) for r in rows("tradeskillfishing")))
    pool = sorted(set(drops(rows, catalog)))
    if not pool or not dest.execute("SELECT 1 FROM poles").fetchone():
        raise ValueError("Empty fishing catalog")
    dest.executemany("INSERT INTO drops VALUES(?,?,?,?,?,?,?)", pool)
    dest.executemany("INSERT INTO vertices VALUES(?,?,?,?,?)", vertices(local / "geometry/inland.json"))
    dest.commit()
    return dict(version=1, items=[dict(index=i, stack=catalog.max_stack(i))
                                  for i in sorted({r[5] for r in pool})])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    output = parser.parse_args().output
    stacks = output.with_name("fishing-items.json")
    if output.name != "fishing.sqlite" or stacks.exists():
        parser.error("Expected a new fishing.sqlite and no existing fishing-items.json")
    output.parent.mkdir(parents=True, exist_ok=True)
    source = (ROOT / "data/nw.sqlite").as_uri() + "?mode=ro"
    output.touch(exist_ok=False)
    try:
        with closing(sqlite3.connect(source, uri=True)) as src, closing(sqlite3.connect(output)) as dest:
            items = export(src, dest)
        with stacks.open("x", encoding="utf-8") as stream:
            json.dump(items, stream)
    except BaseException:
        output.unlink(missing_ok=True)
        raise
    print(f"Exported {len(items['items'])} supported catches")


if __name__ == "__main__":
    main()
