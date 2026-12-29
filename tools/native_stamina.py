"""Stage numeric defense rules for the native preview. No runtime service."""
import json
from pathlib import Path


def stage(db):
    from server import stamina_rules
    from server.local_population import STAGGERS

    root = Path(__file__).resolve().parents[2] / "data/local/geometry"
    gear = json.loads((root / "gear.json").read_bytes())
    combat = json.loads((root / "combat.json").read_bytes())
    effort = stamina_rules.rules()
    db.execute("CREATE TABLE client_effort(maximum,delay,winded,rate,capacity,normal,slow,light,medium,heavy)")
    db.execute("INSERT INTO client_effort VALUES(?,?,?,?,?,?,?,?,?,?)", (
        effort.max, effort.delay_ticks, effort.winded_ticks, effort.rate, *effort.load,
        *(effort.dodge[key] for key in ("fast", "normal", "slow"))))
    db.execute("CREATE TABLE client_stamina(definition INTEGER PRIMARY KEY,weight REAL,stability REAL,shield_user INTEGER)")
    rows = []
    for definition, item in gear["items"].items():
        row = (item.get("row") or "").lower()
        rows.append((int(definition), effort.weights.get(row, 0), effort.stability.get(row, 0),
                     int(not item.get("two_handed"))))
    db.executemany("INSERT INTO client_stamina VALUES(?,?,?,?)", rows)
    db.execute("CREATE TABLE client_guard(base TEXT PRIMARY KEY,cost REAL,stagger INTEGER)")
    db.executemany("INSERT INTO client_guard VALUES(?,?,?)",
                   ((base, effort.block_cost(base, ""), int(rule.get("type") in STAGGERS))
                    for base, rule in combat["creatures"].items()))
