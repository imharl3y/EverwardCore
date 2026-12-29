"""Export mastery.sqlite from local progression, ability and weapon tables.

Run inside the parent checkout. Uses gear.json beside the destination if
present, otherwise the parent's local gear catalog. No profiles are read.
"""
import argparse
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    dest = parser.parse_args().destination
    if dest.name != "mastery.sqlite":
        parser.error("Expected a destination named mastery.sqlite")
    root = Path(__file__).resolve().parents[2]
    source = root / "data" / "nw.sqlite"
    gear = dest.with_name("gear.json")
    if not gear.exists():
        gear = root / "data" / "local" / "geometry" / "gear.json"
    if not source.is_file() or not gear.is_file():
        parser.error("Run inside the Python server checkout with its local datasheets and gear catalog")
    sys.path.insert(0, str(root))
    from server import ability_rules as ar
    from server.tradeskill import PROGRESSIONS

    rules = ar.Rules()
    with closing(sqlite3.connect(source.as_uri() + "?mode=ro", uri=True)) as db:
        names = [n for (n,) in db.execute("SELECT name FROM sqlite_master WHERE type='table'")
                 if n.startswith(ar.TABLES)]
        short = {n: n.rsplit("/", 1)[-1] for n in names}
        rules._trees(db, names, short)
        costs = {int(r["Rank"]): int(r["MaximumInfluence"]) for r in
                 rules._rows(db, ar.TABLES + ar.MASTERY, "Rank", "MaximumInfluence")
                 if r.get("Rank") is not None and r.get("MaximumInfluence", 0) > 0}
        caps = {}
        for row in rules._rows(db, PROGRESSIONS, "CategoricalProgressionId", "MaxLevel", "RankTableId"):
            if row.get("RankTableId") == "WeaponMastery" and row.get("MaxLevel"):
                pool = ar.crc(row["CategoricalProgressionId"])
                caps[pool] = min(rules.caps[pool], int(row["MaxLevel"]))
        trees = {}
        for name in names:
            if short[name].startswith("javelindata_itemdefinitions_weapons"):
                for row in rules._rows(db, name, "WeaponID", "WeaponMasteryCategoryId"):
                    if row["WeaponID"] and row.get("WeaponMasteryCategoryId"):
                        trees.setdefault(str(row["WeaponID"]).lower(), ar.crc(str(row["WeaponMasteryCategoryId"])))

    items = json.loads(gear.read_text(encoding="utf-8"))["items"]
    weapons = [(int(key), pool) for key, item in items.items()
               if (pool := trees.get(str(item.get("row") or "").lower())) in caps]
    nodes = [(n.key, n.pool, n.name, n.side, n.row, n.requires, int(n.active), int(not n.odd))
             for n in rules.nodes.values()]
    if not weapons or not caps or set(caps) != {n[1] for n in nodes} or not all(
            rank in costs for rank in range(max(caps.values()))):
        parser.error("Missing mastery rules in the local tables")
    dest.touch(exist_ok=False)
    try:
        with closing(sqlite3.connect(dest)) as db, db:
            db.execute("CREATE TABLE pools(id INTEGER PRIMARY KEY, cap INTEGER NOT NULL)")
            db.execute("CREATE TABLE costs(rank INTEGER PRIMARY KEY, xp INTEGER NOT NULL)")
            db.execute("CREATE TABLE refunds(rank INTEGER PRIMARY KEY, azoth INTEGER NOT NULL)")
            db.execute("CREATE TABLE weapons(definition INTEGER PRIMARY KEY, pool INTEGER NOT NULL)")
            db.execute("""CREATE TABLE nodes(id INTEGER PRIMARY KEY, pool INTEGER, name TEXT, side INTEGER,
                          row_index INTEGER, prerequisite INTEGER, active INTEGER, enabled INTEGER)""")
            db.executemany("INSERT INTO pools VALUES (?,?)", caps.items())
            db.executemany("INSERT INTO costs VALUES (?,?)", costs.items())
            db.executemany("INSERT INTO refunds VALUES (?,?)", rules.respec.items())
            db.executemany("INSERT INTO weapons VALUES (?,?)", weapons)
            db.executemany("INSERT INTO nodes VALUES (?,?,?,?,?,?,?,?)", nodes)
    except BaseException:
        dest.unlink()
        raise
    print(f"Wrote {len(caps)} mastery pools, {len(nodes)} nodes and {len(weapons)} weapon definitions")


if __name__ == "__main__":
    main()
