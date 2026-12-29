"""Exercise gathering, refining and local storage with a restart between every operation."""
from contextlib import closing
import hashlib
import json
from pathlib import Path
import secrets
import sqlite3
import subprocess
import sys
import tempfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
from encounters import catalog

SKILL = zlib.crc32(b"smelting")
FISHING = zlib.crc32(b"fishing")
TOWN = "a" * 32


def trade_catalog(root):
    catalog(root)
    # Keep the synthetic station away from the hostile patrols.
    station = dict(id="forge", type="smelting", tier=2, x=-40, y=0, z=0, settlement=TOWN)
    town = dict(key=TOWN, name="Town", sheds=[[-39, 0, 0]])
    locations = dict(format=1, stations=[station], settlements=[town])
    (root / "stations.json").write_text(json.dumps(locations), encoding="utf8")
    items = {i: dict(name=n, stack=100, tier=1, primary=0, secondary=0, extra=0, score_bonus=0)
             for i, n in [(10, "Ore"), (11, "Bar")]}
    recipe = dict(id="Bar", out=11, qty=1, skill="Smelting", level=0, stations=[["smelting", 2]],
                  fee=1, event=["Smelting", 4], first=15, gear=False, refining=True, procedural=False,
                  base_score=0, score=None, no_bonus=False, chance=0, up=[], down=[], cooldown=[600, 1])
    recipe["in"] = [["item", 10, 2]]
    book = dict(format=1, items=items, categories={}, buckets=dict(rolls={}, perks={}), recipes={123: recipe},
                skills={"Smelting": dict(thresholds=[100, 100], xp=[0, 5, 10], roll=[0, 0, 0], gear={})})
    (root / "crafting.json").write_text(json.dumps(book), encoding="utf8")
    drops = dict(version=1, items=[dict(index=10, stack=100)])
    (root / "gathering-items.json").write_text(json.dumps(drops), encoding="utf8")
    with closing(sqlite3.connect(root / "trades.sqlite")) as db, db:
        db.executescript("""
            CREATE TABLE skills(id INTEGER PRIMARY KEY,name,cap,post,cost);
            CREATE TABLE ranks(skill,step,cost,reward,PRIMARY KEY(skill,step));
            CREATE TABLE events(name TEXT PRIMARY KEY,xp);
        """)
        db.execute("INSERT INTO skills VALUES(?,'Smelting',2,456,100)", (SKILL,))
        db.executemany("INSERT INTO ranks VALUES(?,?,100,5)", [(SKILL, 0), (SKILL, 1)])
    with closing(sqlite3.connect(root / "gathering.sqlite")) as db, db:
        db.executescript("""
            CREATE TABLE metadata(format,id);
            INSERT INTO metadata VALUES(1,'00000000-0000-0000-0000-000000000003');
            CREATE TABLE rules(id INTEGER PRIMARY KEY,name,skill,required,seconds,slot,xp,event,root,low,high);
            CREATE TABLE tools(definition INTEGER PRIMARY KEY,slot,speed,wear);
            CREATE TABLE efficiency(skill,rank,speed);
            CREATE TABLE rolls(id INTEGER PRIMARY KEY,choose,level,maximum);
            INSERT INTO rolls VALUES(1,0,0,1);
            CREATE TABLE entries(parent,threshold,target,low,high);
            INSERT INTO entries VALUES(1,0,10,2,2);
            CREATE TABLE nodes(id INTEGER PRIMARY KEY,rule,x,y,z);
            INSERT INTO nodes VALUES(1,1,-39.5,0,0);
            CREATE TABLE skins(spawn INTEGER PRIMARY KEY,rule);
        """)
        db.execute("INSERT INTO rules VALUES(1,'Ore',?,0,1,0,5,'',1,10,10)", (SKILL,))
        db.executemany("INSERT INTO efficiency VALUES(?,?,0.0)", [(SKILL, i) for i in range(3)])


def fishing_catalog(root):
    # Isolated shoreline, away from the encounter fixtures.
    terrain = dict(version=1, id="00000000-0000-0000-0000-000000000004", size=16, columns=1, rows=1,
                   spacing=1, scale=1, offset_x=1000, offset_y=1000, ocean=1)
    heights = bytes([2, 0]*8 + [0, 0]*8)*16
    (root / "shore.terrain").write_bytes(json.dumps(terrain).encode().ljust(4096) + heights)
    path = root / "equipment.json"
    equipment = json.loads(path.read_text(encoding="utf8"))
    equipment["items"]["15"] = dict(slots=[37], stack=1, durability=1000, binds=False, artifact=False)
    path.write_text(json.dumps(equipment), encoding="utf8")
    with closing(sqlite3.connect(root / "trades.sqlite")) as db, db:
        db.execute("INSERT INTO skills VALUES(?,'Fishing',2,457,100)", (FISHING,))
        db.executemany("INSERT INTO ranks VALUES(?,?,?,5)", [(FISHING, 0, 50), (FISHING, 1, 60)])
    with closing(sqlite3.connect(root / "fishing.sqlite")) as db, db:
        db.executescript("""
            CREATE TABLE config(version,terrain,ocean,first,last);
            CREATE TABLE poles(definition,minimum,maximum,reel);
            INSERT INTO poles VALUES(15,5,10,240);
            CREATE TABLE skills(rank,bonus);
            INSERT INTO skills VALUES(0,0),(1,1),(2,2);
            CREATE TABLE drops(salt,lo,hi,small,large,definition,xp);
            INSERT INTO drops VALUES(1,0,100000,0,100000,10,100);
            CREATE TABLE vertices(surface,ordinal,x,y,z);
        """)
        db.execute("INSERT INTO config VALUES(1,?,1,480,495)", (terrain["id"],))


def test(exe, sql, root):
    trade_catalog(root)
    cfg, state = root / "world.conf", root / "world.sqlite"
    cfg.write_text("backend=sqlite\ndatabase=world.sqlite\naccounts=accounts.sqlite\n"
                   "levels=levels.json\nequipment=equipment.json\ncombat=.\npopulation=on\ntrades=on\n", encoding="utf8")
    owner, guest = secrets.token_urlsafe(32), secrets.token_urlsafe(32)
    with closing(sqlite3.connect(root / "accounts.sqlite")) as db, db:
        db.executescript("""
            CREATE TABLE accounts(id INTEGER PRIMARY KEY,owner TEXT,created_at INTEGER);
            INSERT INTO accounts VALUES(1,'owner',100),(2,'guest',200);
            CREATE TABLE account_policy(account INTEGER,rank INTEGER,banned INTEGER,suspended_until INTEGER);
            INSERT INTO account_policy VALUES(1,3,0,NULL),(2,0,0,NULL);
            CREATE TABLE tokens(hash BLOB PRIMARY KEY,account INTEGER,expires_at INTEGER);
        """)
        for i, token in enumerate([owner, guest], 1):
            db.execute("INSERT INTO tokens VALUES(?,?,4102444800)", (hashlib.sha256(token.encode()).digest(), i))

    def invoke(*args, token=owner, ok=True):
        prior = state.read_bytes() if not ok else None
        p = subprocess.run([exe, "--config", cfg, "--sql", sql, *map(str, args)], cwd=root, timeout=12,
                           capture_output=True, input=(token + "\n").encode())
        assert owner.encode() not in p.stdout+p.stderr and guest.encode() not in p.stdout+p.stderr
        assert p.returncode == (0 if ok else 1), (args, p.stdout, p.stderr)
        if prior is not None:
            assert state.read_bytes() == prior, ("Failed command changed world", args)
        return p.stdout

    def row(query, *args):
        with closing(sqlite3.connect(state)) as db:
            result, = db.execute(query, args)
            return result

    invoke("--create", "Artisan", -40, 0, 0)
    invoke("--create", "Neighbor", -39, 0, 0, token=guest)
    with closing(sqlite3.connect(state)) as db, db:
        db.execute("UPDATE everward_characters SET copper=10 WHERE entity_id=1")
    invoke("--enter", 1)
    invoke("--enter", 2, token=guest)
    invoke("--resources", 1, 10)
    invoke("--gather", 1, 1, token=guest, ok=False)
    invoke("--gather", 1, 1)
    invoke("--gather", 2, 1, token=guest, ok=False)
    invoke("--activity", 1)
    invoke("--cancel", 1, token=guest, ok=False)
    invoke("--cancel", 1)
    invoke("--gather", 2, 1, token=guest)
    invoke("--leave", 2, token=guest)
    assert row("SELECT count(*) FROM everward_jobs") == (0,)
    invoke("--gather", 1, 1)
    invoke("--move", 1, -50, 0, 0)
    invoke("--move", 1, -40, 0, 0)
    assert row("SELECT count(*) FROM everward_jobs") == (0,)
    assert row("SELECT count(*) FROM everward_items") == (0,)
    invoke("--gather", 1, 1)
    remaining, = row("SELECT due_tick-tick FROM everward_jobs,everward_world")
    assert remaining > 1
    invoke("--ticks", remaining-1)
    assert row("SELECT count(*) FROM everward_items") == (0,)
    invoke("--ticks", 1)
    assert row("SELECT count(*) FROM everward_jobs") == (0,)
    assert row("SELECT node_id FROM everward_depleted") == (1,)
    invoke("--gather", 1, 1, ok=False)
    assert row("SELECT skill_id,xp FROM everward_trades") == (SKILL, 5)
    inv = "SELECT definition_id,quantity,slot_id,instance_uuid FROM everward_items"
    ore, count, slot, uid = row(inv)
    assert (ore, count) == (10, 2)
    invoke("--sheds", 1, 10)
    invoke("--deposit", 1, TOWN, slot, 1, uid, token=guest, ok=False)
    invoke("--deposit", 1, TOWN, slot, 1, uid)
    assert row(inv) == (10, 1, slot, uid)
    assert row("SELECT settlement,definition_id,quantity FROM everward_storage") == (TOWN, 10, 1)
    invoke("--storage", 1, TOWN)
    invoke("--storage", 1, TOWN, token=guest, ok=False)
    invoke("--stations", 1, 10)
    invoke("--recipes", 1, "forge")
    invoke("--recipe", 1, 123)
    invoke("--craft", 1, "forge", 123, 1, token=guest, ok=False)
    invoke("--craft", 1, "forge", 123, 1, 11, ok=False)
    invoke("--craft", 1, "forge", 123, 1)
    invoke("--craft", 1, "forge", 123, 1, ok=False)
    invoke("--trades", 1)
    assert row("SELECT count(*) FROM everward_storage") == (0,)
    assert row("SELECT copper FROM everward_characters WHERE entity_id=1") == (9,)
    assert row("SELECT recipe_id,has_crafted,used_count FROM everward_recipes") == (123, 1, 1)
    assert row("SELECT skill_id,xp FROM everward_trades") == (SKILL, 13)
    bar, count, slot, crafted = row(inv)
    assert (bar, count) == (11, 1)
    invoke("--deposit", 1, TOWN, slot, 1, uid, ok=False)
    invoke("--deposit", 1, TOWN, slot, 1, crafted)
    assert row("SELECT count(*) FROM everward_items") == (0,)
    stored, key = row("SELECT slot_id,instance_uuid FROM everward_storage")
    assert key == crafted
    invoke("--withdraw", 1, TOWN, stored, 1, key, token=guest, ok=False)
    invoke("--withdraw", 1, TOWN, stored, 1, key)
    assert row(inv) == (11, 1, slot, crafted)
    assert row("SELECT count(*) FROM everward_storage") == (0,)
    print("Timed gathering, cancellation, refining, split storage and owner checks passed")

    fishing_catalog(root)
    state = root / "angler.sqlite"
    cfg.write_text(cfg.read_text(encoding="utf8").replace("world.sqlite", state.name) +
                   "terrain=shore.terrain\n", encoding="utf8")
    invoke("--create", "Angler", 1003, 1003, 2)
    invoke("--enter", 1)
    invoke("--fish", 1, 1010, 1003, ok=False)
    invoke("--grant-item", 1, 15, 1)
    slot, uid = row("SELECT slot_id,instance_uuid FROM everward_items")
    invoke("--equip", 1, slot, 37, uid)
    assert b"trade.water" in invoke("--waters", 1)
    invoke("--fish", 1, 1004, 1003, ok=False)
    invoke("--fish", 1, 1010, 1003)
    invoke("--unequip", 1, 37, uid, ok=False)
    due, definition, xp = row("SELECT due_tick,definition_id,skill_xp FROM everward_jobs")
    assert (definition, xp) == (10, 100)
    invoke("--ticks", due-1)
    assert row("SELECT count(*) FROM everward_items WHERE location_kind=0") == (0,)
    invoke("--ticks", 1)
    assert row("SELECT count(*) FROM everward_jobs") == (0,)
    assert row("SELECT definition_id,quantity FROM everward_items WHERE location_kind=0") == (10, 1)
    assert row("SELECT skill_id,rank_value,xp FROM everward_trades") == (FISHING, 1, 50)
    assert row("SELECT xp FROM everward_characters") == (5,)
    print("Fishing roll, pole check and rank rewards passed across restart")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        test(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(folder))
