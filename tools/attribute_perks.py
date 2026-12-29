"""Export verified flat equipment bonuses from the parent project's local datasheets.

Run once with the destination attribute-perks.json beside levels.json. No
account or character data is required. Keep the generated rules local.
"""
import argparse
import json
from pathlib import Path
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    if args.destination.name != "attribute-perks.json":
        parser.error("Expected a destination named attribute-perks.json")
    root = Path(__file__).resolve().parents[2]
    if not (root / "server" / "gear_stats.py").is_file() or not (root / "data" / "nw.sqlite").is_file():
        parser.error("Run inside the Python server checkout with its local datasheet database")
    sys.path.insert(0, str(root))
    from server import gear_stats

    tables = gear_stats.tables()
    if not tables or not tables[4]:
        parser.error("No supported flat attribute bonuses in the local tables")
    rows = [dict(slot=slot, perk=perk, points=points)
            for (slot, perk), points in sorted(tables[4].items())]
    with args.destination.open("x", encoding="utf-8") as output:
        json.dump(dict(format=1, bonuses=rows), output, indent=2)
        output.write("\n")
    print(f"Wrote {len(rows)} equipment bonus rules")


if __name__ == "__main__":
    main()
