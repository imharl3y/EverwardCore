"""Exercise owner-scoped commands across processes with synthetic account and world data."""
from contextlib import closing
import hashlib
import json
from pathlib import Path
import secrets
import sqlite3
import subprocess
import sys
import tempfile


def test(exe, sql, root):
    host, player = (secrets.token_urlsafe(32) for _ in range(2))
    auth = root / "accounts.sqlite"
    state = root / "world.sqlite"
    source = root / "terrain-world.sqlite"
    cfg = root / "world.conf"
    base = "backend=sqlite\ndatabase=world.sqlite\n"
    full = base + "accounts=accounts.sqlite\nlevels=levels.json\nequipment=equipment.json\n"
    cfg.write_text(full, encoding="utf8")

    with closing(sqlite3.connect(auth)) as db:
        db.executescript("""
            CREATE TABLE accounts(id INTEGER PRIMARY KEY,owner TEXT,created_at INTEGER);
            INSERT INTO accounts VALUES(1,'legacy',100),(2,'player',200);
            CREATE TABLE account_policy(account INTEGER,rank INTEGER,banned INTEGER,suspended_until INTEGER);
            INSERT INTO account_policy VALUES(1,3,0,NULL),(2,0,0,NULL);
            CREATE TABLE tokens(hash BLOB PRIMARY KEY,account INTEGER,expires_at INTEGER);
        """)
        for i, token in enumerate([host, player], 1):
            db.execute("INSERT INTO tokens VALUES(?,?,4102444800)", (hashlib.sha256(token.encode()).digest(), i))
        db.commit()
    account_bytes = auth.read_bytes()
    levels = dict(format=1, levels=[dict(xp=0, points=0, score=100, reset=0),
                                   dict(xp=100, points=5, score=300, reset=50),
                                   dict(xp=200, points=4, score=500, reset=75)],
                  slots={"25": 3}, required={"10": 2})
    items = {"10": dict(slots=[24, 25], stack=1, durability=750, binds=True, artifact=False),
             "11": dict(slots=[14], stack=10, durability=0, binds=False, artifact=False)}
    (root / "levels.json").write_text(json.dumps(levels), encoding="utf8")
    (root / "equipment.json").write_text(json.dumps(dict(format=1, items=items)), encoding="utf8")

    def invoke(*args, token=None, ok=True):
        before = state.read_bytes() if not ok and state.exists() else None
        p = subprocess.run([exe, "--config", cfg, "--sql", sql, *map(str, args)], cwd=root,
                           capture_output=True, input=(token + "\n").encode() if token else b"", timeout=12)
        assert host.encode() not in p.stdout + p.stderr and player.encode() not in p.stdout + p.stderr
        assert p.returncode == (0 if ok else 1), (args, p.stdout, p.stderr)
        if before is not None:
            assert state.read_bytes() == before, ("failed request mutated world", args)
        return [json.loads(line) for line in p.stdout.splitlines()]

    def rows(*args, event="character.item", token=host):
        events = invoke(*args, token=token)
        return [dict(s.split("=", 1) for s in e["message"].split()) for e in events if e["event"] == event]

    def profile():
        return rows("--profile", 7, event="character.profile")[0]

    item = "00000000-0000-0000-0000-000000000222"
    weapon = dict(instance=item, f20=10, top=1, e8001=750, tail=0, c502=0,
                  x32=4294967295, v=[750, 20, 150, 7, 8, 0, 0, 0])
    with closing(sqlite3.connect(source)) as db:
        db.executescript("""
            CREATE TABLE local_runtime_state(singleton,format,tick,spawn);
            INSERT INTO local_runtime_state VALUES(1,1,110,'{"version":1,"x":1,"y":2,"z":3}');
            CREATE TABLE local_world(singleton,format);
            INSERT INTO local_world VALUES(1,1);
            CREATE TABLE characters(id INTEGER PRIMARY KEY,name,uuid,owner,deleted_at);
            INSERT INTO characters VALUES(7,'Scout','00000000-0000-0000-0000-000000000111','missing',NULL),
                                         (8,'Archived','bad','missing',1);
            CREATE TABLE character_state(character_id,system,data);
        """)
        for key, doc in {"tradeskill": {"xp": {"experiencePoints":100, "restedExp":10}},
                         "attributes": {"spent":{"2":2}, "reset":False},
                         "inventory": {"version":1, "currency":60, "bag":[weapon], "owned":{}}}.items():
            db.execute("INSERT INTO character_state VALUES(7,?,?)", (key, json.dumps(doc)))
        db.commit()
    invoke("--migrate")
    invoke("--import-snapshot", source, ok=False)
    invoke("--import-characters", source, ok=False)
    with closing(sqlite3.connect(source)) as db:
        db.execute("UPDATE characters SET owner='legacy' WHERE id=7")
        db.commit()
    original = source.read_bytes()
    invoke("--import-characters", source)
    invoke("--import-characters", source, ok=False)
    assert source.read_bytes() == original
    assert "count=0" == invoke("--characters", token=player)[-1]["message"]
    assert profile()["str"] == "7" and profile()["unspent"] == "3"
    invoke("--profile", 7, ok=False)
    invoke("--profile", 7, token="unknown", ok=False)
    invoke("--create", "scout", 0, 0, 1, token=player, ok=False)
    invoke("--create", "Second", 4, 5, 6, token=player)
    assert rows("--characters", token=player, event="character.list")[0]["id"] == "8"
    assert rows("--characters", event="character.list")[0]["id"] == "7"
    for args in [("--profile",7), ("--inventory",7), ("--move",7,0,0,0), ("--velocity",7,1,0,0,3),
                 ("--grant-item",8,11,3), ("--grant-xp",8,100), ("--spend",7,1,1),
                 ("--equip",7,0,24,item), ("--watch",7,10,"--ticks",1)]:
        invoke(*args, token=player, ok=False)
    invoke("--grant-item", 8, 11, 3, token=host, ok=False)
    invoke("--despawn", 7, token=host, ok=False)
    invoke("--spawn", 9, "Claim", 0, 0, 0, ok=False)
    invoke("--equip", 7, 0, 25, item, token=host, ok=False)
    invoke("--equip", 7, 0, 24, item, token=host)
    invoke("--equip", 7, 0, 24, item, token=host, ok=False)
    equipped, = rows("--inventory", 7)
    assert equipped["container"] == "worn" and equipped["instance"] == item and equipped["flags"] == "1"
    invoke("--unequip", 7, 24, item, token=host)
    invoke("--grant-item", 7, 11, 7, token=host)
    stack = rows("--inventory", 7)[1]["instance"]
    invoke("--bag-move", 7, 1, 5, 3, stack, token=host)
    split = rows("--inventory", 7)[2]
    assert split["count"] == "3" and split["instance"] != stack
    invoke("--bag-move", 7, 5, 1, 3, split["instance"], token=host)
    assert rows("--inventory", 7)[1]["count"] == "7"
    invoke("--spend", 7, 3, 4, token=host, ok=False)
    invoke("--spend", 7, 3, 3, token=host)
    assert profile()["dex"] == "8"
    invoke("--respec", 7, token=host)
    assert profile()["copper"] == "10" and profile()["unspent"] == "5"
    invoke("--grant-xp", 7, 90, token=host)
    assert profile()["level"] == "3" and profile()["rested"] == "0"
    invoke("--spend", 7, 1, 9, token=host)
    invoke("--respec", 7, token=host, ok=False)
    invoke("--equip", 7, 0, 25, item, token=host)
    invoke("--velocity", 7, 3, 0, 0, 30, token=host)
    invoke("--run-for", 1)
    assert profile()["foc"] == "14" and profile()["worn"] == "1"
    with closing(sqlite3.connect(state)) as db:
        assert db.execute("SELECT x FROM everward_entities WHERE id=7").fetchone() == (4,)
        assert db.execute("SELECT perk0,perk1,appearance FROM everward_items WHERE slot_id=25").fetchone() == (7,8,4294967295)
    assert account_bytes == auth.read_bytes()
    cfg.write_text(base, encoding="utf8")
    invoke("--move", 7, 0, 0, 0, ok=False)
    cfg.write_text(full, encoding="utf8")
    with closing(sqlite3.connect(auth)) as db:
        db.execute("UPDATE accounts SET created_at=999 WHERE id=1")
        db.commit()
    invoke("--profile", 7, token=host, ok=False)
    print("Character import, account isolation, persistence, equipment, attributes and rollback passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        test(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(folder))
