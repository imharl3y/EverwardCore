"""Export optional private health perks and ranged ability stats beside gear.json.

Uses only the local datasheet cache. No runtime Python dependency. This does
not assign projectile ranges, ammo costs or basic attack timings.
"""
import argparse
import json
from pathlib import Path
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    if args.destination.name != "damage-extra.json":
        parser.error("Expected a destination named damage-extra.json")
    root = Path(__file__).resolve().parents[2]
    gear_file = args.destination.with_name("gear.json")
    database = root / "data" / "nw.sqlite"
    if not database.is_file() or not gear_file.is_file() or not (root / "server" / "gear_stats.py").is_file():
        parser.error("Run inside the Python server checkout with its local datasheet database and destination gear.json")
    sys.path.insert(0, str(root))
    from server import gear_stats, local_ranged

    gear = json.loads(gear_file.read_text(encoding="utf-8"))
    tables = gear_stats.tables()
    if gear.get("format") != 1 or not tables:
        parser.error("Unsupported gear or perk tables")
    ranged = {}
    for row, weapon in local_ranged.rules(database).weapons.items():
        if gear["weapons"].get(row, {}).get("ranged"):
            ranged[row] = {key: weapon[key] for key in ("damage", "critical", "chance")}
    if not ranged:
        parser.error("No matching ranged weapon data")
    trinkets = {}
    for index in gear["items"]:
        value = gear_stats._trinket(int(index)).get(gear_stats.HEALTH)
        if value:
            trinkets[index] = value
    perks = []
    # Tabulate the parent's piecewise scale once per score and effect so
    # native code need not interpret a second expression language.
    maximum = max(1000, max(item["score"] for item in gear["items"].values()))
    if maximum > 10000:
        parser.error("Unsupported score range")
    for perk, (scaling, health, abilities, _) in sorted(tables[0].items()):
        effects = list(abilities)
        if health:
            effects.append((None, health, 0))
        for group, amount, limit in effects:
            values = [amount * gear_stats.scale(scaling, score) for score in range(maximum + 1)]
            perks.append(dict(perk=perk, group=group, limit=limit, values=values))
    with args.destination.open("x", encoding="utf-8") as output:
        json.dump(dict(format=1, ranged=ranged, trinkets=trinkets, perks=perks), output, allow_nan=False)
        output.write("\n")
    print(f"Wrote {len(ranged)} ranged weapons, {len(trinkets)} trinkets and {len(perks)} health effects")


if __name__ == "__main__":
    main()
