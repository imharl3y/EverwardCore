"""Exercise streamed AI, contact timing and owned drops across process restarts."""
from contextlib import closing
import hashlib
import json
import math
from pathlib import Path
import secrets
import sqlite3
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from combat import rules


SOURCE = "00000000-0000-0000-0000-000000000001"
OFFSET = 1_000_000_000_000


def catalog(root):
    rules(root)
    for file in ("combat", "gear"):
        path = root / (file + ".json")
        data = json.loads(path.read_text(encoding="utf8"))
        if file == "gear":
            data["levels"]["1"]["loot"] = 100
        else:
            data["population_id"] = SOURCE
        path.write_text(json.dumps(data), encoding="utf8")
    loot = dict(version=1, id="00000000-0000-0000-0000-000000000002", source=SOURCE,
                items=[dict(item="blade", index=7, stack=1)],
                rules={"Dummy": dict(chance=1, table="root", tags=[], levels=[1])},
                tables={"root": dict(mode="AND", condition=None, maximum=1, entries=[
                    dict(target="blade", threshold=0, low=1, high=1)])}, buckets={})
    (root / "loot.json").write_text(json.dumps(loot), encoding="utf8")
    with closing(sqlite3.connect(root / "population.sqlite")) as db:
        db.executescript("""
            CREATE TABLE metadata(format,id);
            CREATE TABLE spawns(id INTEGER PRIMARY KEY,base,level,x,y,z,hostile,prey,civilian,yaw,walk,run,
                sight,cone,combatSight,combatCone,leash,ambientLeash,respawnTicks,windupTicks,alertTicks,pathMode,behavior);
            CREATE VIRTUAL TABLE bounds USING rtree(id,x0,x1,y0,y1);
            CREATE TABLE waypoints(spawn,seq,x,y,z);
            CREATE TABLE vision(gap,delta);
            INSERT INTO spawns VALUES
              (2,'Dummy',1,40,0,0,0,0,0,0,2,6,10,1,15,1,45,20,90,7,0,1,'patrol'),
              (3,'Trader',0,10,4,0,0,0,1,0,0,0,0,0,0,0,0,0,0,0,0,-1,'stand'),
              (4,'Dummy',1,25,0,0,0,1,0,0,2,6,10,1,15,1,45,20,90,7,0,-1,'stand'),
              (5,'Dummy',1,600,0,0,1,0,0,0,2,6,10,1,15,1,45,20,90,7,0,-1,'stand');
            INSERT INTO waypoints VALUES(2,0,44,0,0),(2,1,40,0,0);
        """)
        db.execute("INSERT INTO metadata VALUES(1,?)", (SOURCE,))
        # The hostile starts facing the player. Its blow takes seven ticks.
        db.execute("INSERT INTO spawns VALUES(1,'Dummy',1,6,0,0,1,0,0,?,2,6,10,1,15,2,45,20,90,7,0,-1,'stand')",
                   (math.pi/2,))
        db.execute("INSERT INTO bounds SELECT id,x,x,y,y FROM spawns")
        db.commit()


def test(exe, sql, root):
    cfg, state = root / "world.conf", root / "world.sqlite"
    cfg.write_text("backend=sqlite\ndatabase=world.sqlite\naccounts=accounts.sqlite\n"
                   "levels=levels.json\nequipment=equipment.json\ncombat=.\npopulation=on\n", encoding="utf8")
    owner, guest = secrets.token_urlsafe(32), secrets.token_urlsafe(32)
    with closing(sqlite3.connect(root / "accounts.sqlite")) as db:
        db.executescript("""
            CREATE TABLE accounts(id INTEGER PRIMARY KEY,owner TEXT,created_at INTEGER);
            INSERT INTO accounts VALUES(1,'owner',100),(2,'guest',200);
            CREATE TABLE account_policy(account INTEGER,rank INTEGER,banned INTEGER,suspended_until INTEGER);
            INSERT INTO account_policy VALUES(1,3,0,NULL),(2,0,0,NULL);
            CREATE TABLE tokens(hash BLOB PRIMARY KEY,account INTEGER,expires_at INTEGER);
        """)
        for i, token in enumerate([owner, guest], 1):
            db.execute("INSERT INTO tokens VALUES(?,?,4102444800)", (hashlib.sha256(token.encode()).digest(), i))
        db.commit()
    catalog(root)

    def invoke(*args, token=owner, ok=True):
        prior = state.read_bytes() if not ok else None
        p = subprocess.run([exe, "--config", cfg, "--sql", sql, *map(str, args)], cwd=root, timeout=12,
                           capture_output=True, input=(token + "\n").encode())
        assert owner.encode() not in p.stdout+p.stderr and guest.encode() not in p.stdout+p.stderr
        assert p.returncode == (0 if ok else 1), (args, p.stdout, p.stderr)
        if prior is not None:
            assert state.read_bytes() == prior, ("Failed command changed world", args)

    def row(query, *args):
        with closing(sqlite3.connect(state)) as db:
            result, = db.execute(query, args)
            return result

    def x(key):
        return row("SELECT x FROM everward_entities WHERE id=?", OFFSET+key)[0]

    def clock():
        return row("SELECT tick FROM everward_world")[0]

    def health():
        return row("SELECT health FROM everward_vitals WHERE entity_id=1")[0]

    invoke("--create", "Hunter", 0, 0, 0)
    invoke("--create", "Visitor", 0, 0, 0, token=guest)
    invoke("--grant-item", 1, 7, 1)
    invoke("--equip", 1, 0, 24, row("SELECT instance_uuid FROM everward_items")[0])
    invoke("--enter", 1, token=guest, ok=False)
    invoke("--enter", 1)
    invoke("--population", 1)
    invoke("--population", 1, token=guest, ok=False)
    invoke("--leave", 1, token=guest, ok=False)
    assert row("SELECT count(*) FROM everward_actors") == (4,)
    assert row("SELECT count(*) FROM everward_enemies") == (3,)
    assert x(3) == 10
    mob = OFFSET+1
    invoke("--ticks", 15)
    assert 2 < x(1) < 6
    for _ in range(60):
        invoke("--ticks", 1)
        (due,) = row("SELECT due_tick FROM everward_actors WHERE entity_id=?", mob)
        if due == clock()+7 and x(1) <= 2:
            break
    else:
        raise AssertionError("Hostile did not reach the player and wind up")
    assert row("SELECT target_id FROM everward_enemies WHERE entity_id=?", mob) == (1,)
    assert x(2) > 40 and health() == 800
    # Leave the reach of a committed attack just before contact.
    invoke("--ticks", 6)
    assert health() == 800
    invoke("--move", 1, -8, 0, 0)
    invoke("--ticks", 1)
    assert health() == 800
    invoke("--move", 1, x(1)-1, 0, 0)
    invoke("--ticks", 30)
    assert 0 < health() < 800
    invoke("--attack", 1, mob, 24, "light")
    invoke("--ticks", 2)
    invoke("--attack", 1, mob, 24, "light")
    assert row("SELECT health,respawn_tick FROM everward_enemies WHERE entity_id=?", mob) == (0,clock()+90)
    assert row("SELECT kills FROM everward_vitals WHERE entity_id=1") == (1,)
    bag, player, definition = row("SELECT bag_id,owner_id,definition_id FROM everward_loot")
    assert (player,definition) == (1,7)
    invoke("--leave", 1)
    assert row("SELECT count(*) FROM everward_actors") == (0,)
    invoke("--enter", 1)
    assert row("SELECT health FROM everward_enemies WHERE entity_id=?", mob) == (0,)
    invoke("--attack", 1, mob, 24, "light", ok=False)
    invoke("--loot", 1)
    invoke("--enter", 2, token=guest)
    invoke("--pickup", 1, bag, token=guest, ok=False)
    invoke("--pickup", 2, bag, token=guest, ok=False)
    invoke("--leave", 2, token=guest)
    invoke("--move", 1, 20, 0, 0)
    invoke("--pickup", 1, bag, ok=False)
    invoke("--move", 1, 1, 0, 0)
    invoke("--pickup", 1, bag)
    invoke("--pickup", 1, bag, ok=False)
    assert row("SELECT count(*) FROM everward_loot") == (0,)
    assert row("SELECT count(DISTINCT instance_uuid) FROM everward_items WHERE entity_id=1") == (2,)
    invoke("--move", 1, 24, 0, 0)
    invoke("--attack", 1, OFFSET+4, 24, "light", ok=False)
    invoke("--ticks", 2)  # Streaming and pickup must preserve weapon cooldown.
    invoke("--attack", 1, OFFSET+4, 24, "light")
    invoke("--ticks", 5)
    assert x(4) > 25
    invoke("--ticks", 82)
    assert row("SELECT health FROM everward_enemies WHERE entity_id=?", mob) == (0,)
    invoke("--ticks", 1)
    assert row("SELECT health FROM everward_enemies WHERE entity_id=?", mob) == (150,)
    assert x(1) == 6
    invoke("--move", 1, 600, 3, 0)
    invoke("--ticks", 30)
    assert row("SELECT entity_id FROM everward_actors") == (OFFSET+5,)
    invoke("--attack", 1, OFFSET+5, 24, "light")
    invoke("--ticks", 2)
    invoke("--attack", 1, OFFSET+5, 24, "light")
    next_bag, expiry = row("SELECT bag_id,expires_tick FROM everward_loot")
    assert next_bag > bag and expiry > clock()
    invoke("--leave", 1)
    assert row("SELECT count(*) FROM everward_participants") == (0,)
    invoke("--ticks", expiry-clock())
    assert row("SELECT count(*) FROM everward_loot") == (0,)
    invoke("--enter", 1)
    invoke("--pickup", 1, next_bag, ok=False)
    with closing(sqlite3.connect(root / "population.sqlite")) as db:
        db.execute("UPDATE metadata SET id='00000000-0000-0000-0000-000000000003'")
        db.commit()
    invoke("--ticks", 1, ok=False)
    print("Population, pursuit, evasion, patrol, fleeing, respawn and private loot passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        test(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(folder))
