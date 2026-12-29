"""Stage only identifiers, achievement numbers and chest positions in the private queue."""
import json
import math
import uuid


def stage_lore(db, path):
    if not path.is_file():
        return False
    try:
        data = json.loads(path.read_text(encoding="utf8"))
        population = str(uuid.UUID(data["population"]))
        if data["format"] != 1:
            return False
        pages = [(p["id"], p["achievement"]) for p in data["lore"]]
        sites = [(c["id"], c["x"], c["y"], c["z"]) for c in data["chests"]]
        if not pages or len(set(k for k, _ in pages)) != len(pages):
            return False
        for page, number in pages:
            if not isinstance(page, str) or not page or "\0" in page or type(number) is not int or not 0 <= number < 2**20:
                return False
        if len(set(r[0] for r in sites)) != len(sites):
            return False
        for key, *point in sites:
            if len(key) != 16 or bytes.fromhex(key).hex() != key:
                return False
            if not all(type(x) in (float, int) and math.isfinite(x) for x in point):
                return False
    except (OSError, KeyError, AttributeError, TypeError, ValueError, OverflowError):
        return False
    db.execute("CREATE TABLE client_lore_catalog(population TEXT PRIMARY KEY)")
    db.execute("INSERT INTO client_lore_catalog VALUES(?)", (population,))
    db.execute("CREATE TABLE client_lore(page TEXT PRIMARY KEY, achievement INTEGER NOT NULL)")
    db.executemany("INSERT INTO client_lore VALUES(?,?)", pages)
    db.execute("CREATE TABLE client_chests(id TEXT PRIMARY KEY, x REAL, y REAL, z REAL)")
    db.executemany("INSERT INTO client_chests VALUES(?,?,?,?)", sites)
    return True
