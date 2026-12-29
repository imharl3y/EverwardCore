"""Direct C++ process test. Optional --mysql requires a dedicated empty disposable schema."""
from contextlib import closing, contextmanager
import hashlib
import json
import os
from pathlib import Path
import secrets
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
import journal
import physics
import client_world_test


def digest(key):
    return hashlib.sha256(key.encode()).digest()


def test(exe, sql, root, mysql=False):
    journal.fixtures(root)
    physics.fixtures(root)
    catalog = root / "stations.json"
    stations = json.loads(catalog.read_text(encoding="utf8"))
    stations["settlements"][0].update(x=252,y=2,z=1,name="@Harbor_Settlement_01")
    catalog.write_text(json.dumps(stations),encoding="utf8")
    with closing(sqlite3.connect(root / "population.sqlite")) as db, db:
        db.execute("UPDATE spawns SET x=251,y=2,z=2 WHERE id=3")
        db.execute("UPDATE bounds SET x0=251,x1=251,y0=2,y1=2 WHERE id=3")
    cfg = root / "test.conf"
    cfg.write_text("backend=sqlite\ndatabase=world.sqlite\naccounts=accounts.sqlite\nlevels=levels.json\n"
                   "equipment=equipment.json\ncombat=.\npopulation=on\ntrades=on\nquests=on\n"
                   "terrain=map.terrain\nscene=geometry.sqlite\n", encoding="utf8")
    accounts = root / "accounts.sqlite"
    token, second, lease = (secrets.token_urlsafe(32) for _ in range(3))
    with closing(sqlite3.connect(accounts)) as db, db:
        db.executescript("""
            CREATE TABLE accounts(id INTEGER PRIMARY KEY,owner TEXT,created_at INTEGER);
            INSERT INTO accounts VALUES(1,'owner',100);
            CREATE TABLE account_policy(account INTEGER,rank INTEGER,banned INTEGER,suspended_until INTEGER);
            INSERT INTO account_policy VALUES(1,0,0,NULL);
            CREATE TABLE tokens(hash BLOB PRIMARY KEY,account INTEGER,expires_at INTEGER);
            CREATE TABLE game_leases(account INTEGER PRIMARY KEY,token BLOB,lease BLOB,expires_at REAL);
        """)
        for key in (token, second):
            db.execute("INSERT INTO tokens VALUES(?,1,4102444800)", (digest(key),))
        db.execute("INSERT INTO game_leases VALUES(1,?,?,4102444800)", (digest(token),digest(lease)))
    args = [exe, "--config", cfg, "--sql", sql]
    subprocess.run([*args, "--create", "Traveler", "254", "2", "2"], input=token+"\n", text=True,
                   capture_output=True, timeout=15, check=True)
    save = root / "world.sqlite"
    before = save.read_bytes()
    with closing(sqlite3.connect(save)) as db:
        uid, = db.execute("SELECT character_uuid FROM everward_characters WHERE entity_id=1").fetchone()
    world = str(uuid.uuid4())
    queue = root / "preview.sqlite"
    with closing(sqlite3.connect(queue)) as db, db:
        db.executescript("""
            CREATE TABLE local_world(format,id);
            CREATE TABLE characters(id,name,uuid,owner,source,deleted_at,updated_at TEXT NOT NULL);
            CREATE TABLE character_state(character_id,system,data,updated_at TEXT NOT NULL,PRIMARY KEY(character_id,system));
            INSERT INTO character_state VALUES(1,'preferences','{}',CURRENT_TIMESTAMP);
            CREATE TABLE everward_preview(version,world_id,cid,company);
            INSERT INTO character_state VALUES(1,'inventory','{"currency":0,"bag":[],"owned":{}}',CURRENT_TIMESTAMP);
            INSERT INTO character_state VALUES(1,'loadouts','{"loadouts":{}}',CURRENT_TIMESTAMP);
            INSERT INTO character_state VALUES(1,'tradeskill','{"progress":{}}',CURRENT_TIMESTAMP);
            CREATE TABLE local_collision_requests(id PRIMARY KEY,action,instance,ticks,expires,result);
            CREATE TABLE local_actor_requests(id PRIMARY KEY,payload);
            CREATE TABLE local_profile_requests(id PRIMARY KEY,action,owner,payload,expires,result);
        """)
        db.execute("INSERT INTO local_world VALUES(1,?)", (world,))
        db.execute("INSERT INTO characters VALUES(1,'Traveler',?,'owner',NULL,NULL,CURRENT_TIMESTAMP)", (uid,))
        db.execute("INSERT INTO everward_preview VALUES(6,?,1,'null')", (world,))

    @contextmanager
    def run(login, *, rejected=False, persist=False, saved=False):
        action = "--gateway-save" if persist else "--gateway"
        with subprocess.Popen([*args, action, "1", queue], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, cwd=root) as proc:
            timer = threading.Timer(20, proc.kill)
            timer.start()
            try:
                proc.stdin.write((login+"\n").encode())
                proc.stdin.flush()
                ready = proc.stdout.readline()
                assert json.loads(ready)["event"] == "ready"
                yield
                if not rejected:
                    proc.stdin.close()
                assert proc.wait(timeout=4) == int(rejected)
                reply, log = proc.stdout.read(), proc.stderr.read()
                assert all(x.encode() not in ready+reply+log for x in (token,second,lease))
                report = json.loads(reply)
                assert report["event"] == ("rejected" if rejected else "closed")
                if not rejected:
                    assert report["saved"] is saved
            finally:
                timer.cancel()
                if proc.poll() is None:
                    proc.kill()

    def ask(kind, data, *, cid=1, wait=True):
        key = str(uuid.uuid4())
        profile = kind=="preference"
        table = "local_profile_requests" if profile else "local_collision_requests"
        body = data if isinstance(data,str) else json.dumps(data)
        with closing(sqlite3.connect(queue)) as db:
            with db:
                if profile:
                    db.execute("INSERT INTO local_profile_requests VALUES(?,?,'owner',?,?,NULL)",
                               (key,kind,body,time.time()+5))
                else:
                    db.execute("INSERT INTO local_collision_requests VALUES(?,?,?,NULL,?,NULL)",
                               (key,kind,cid,time.time()+5))
                    db.execute("INSERT INTO local_actor_requests VALUES(?,?)", (key,body))
            if not wait:
                return
            end = time.monotonic()+4
            while time.monotonic()<end:
                reply, = db.execute(f"SELECT result FROM {table} WHERE id=?", (key,)).fetchone()
                if reply:
                    assert lease not in reply and token not in reply
                    return json.loads(reply)
                time.sleep(.005)
        raise AssertionError("No native queue response")

    base = dict(owner="owner", version=6, world_id=world, lease=lease)

    def cli(*command, ok=False):
        result = subprocess.run([*args,*command], input="", text=True, capture_output=True, timeout=30)
        assert (result.returncode==0)==ok, result.stdout+result.stderr
        return result.stdout+result.stderr

    cli("--seed-sqlite",save)
    for alias in (save,accounts):
        assert "separate queue" in cli("--gateway-save","1",alias)
    if mysql:
        if not os.environ.get("EVERWARD_MYSQL_DATABASE","").startswith("check_"):
            raise ValueError("Use an empty disposable check_ database")
        target = root / "mysql.conf"
        target.write_text(cfg.read_text(encoding="utf8").replace(
            "backend=sqlite\ndatabase=world.sqlite", "backend=mysql"),encoding="utf8")
        args = [exe, "--config", target, "--sql", sql]
        cli("--gateway","1",queue)
        cli("--migrate",ok=True)
        candidate = root / "seed.sqlite"
        candidate.write_bytes(before)
        with closing(sqlite3.connect(candidate)) as db, db:
            db.execute("INSERT INTO everward_participants VALUES(1)")
        assert "offline" in cli("--seed-sqlite",candidate)
        with closing(sqlite3.connect(candidate)) as db, db:
            db.execute("DELETE FROM everward_participants")
            db.execute("DELETE FROM everward_migrations WHERE version=(SELECT max(version) FROM everward_migrations)")
        invalid = candidate.read_bytes()
        cli("--seed-sqlite",candidate)
        assert candidate.read_bytes()==invalid
        with closing(sqlite3.connect(accounts)) as db, db:
            db.execute("UPDATE accounts SET created_at=101")
        assert "authorization failed" in cli("--seed-sqlite",save)
        with closing(sqlite3.connect(accounts)) as db, db:
            db.execute("UPDATE accounts SET created_at=100")
        with closing(sqlite3.connect(save)) as db, db:
            db.execute("UPDATE everward_entities SET x=254.00000000000003 WHERE id=1")
        original = save.read_bytes()
        assert "world.seeded" in cli("--seed-sqlite",save,ok=True)
        assert "world.verified" in cli("--seed-sqlite",save,ok=True)
        with run(token,persist=True,saved=True):
            entry = ask("link-enter",base)["result"]
            assert entry["position"]==[254.00000000000003,2,2]
            active = dict(base,activation_id=entry["activation_id"])
            assert "result" in ask("exchange",dict(active,action="track",value=[255,2,2]))
            time.sleep(.24)
            assert ask("link-leave",active)["result"]["position"]==[255,2,2]
        assert "Refusing to overwrite" in cli("--seed-sqlite",save)
        with run(token,persist=True):
            assert ask("link-enter",base)["result"]["position"]==[255,2,2]
        assert save.read_bytes()==original
        return

    client_world_test.exercise(root,run,ask,token,base,save)
    with run(second):
        assert "error" in ask("link-enter",base)
    with run(token):
        for wrong in (dict(owner="visitor"),dict(lease=second),dict(version=5),dict(world_id=str(uuid.uuid4()))):
            assert "error" in ask("link-enter",base | wrong)
        assert "error" in ask("link-enter",base,cid=2)
        assert "error" in ask("link-enter","{")
        assert "error" in ask("link-enter",json.dumps(base)[:-1]+',"version":6}')
        entry = ask("link-enter",base)["result"]
        assert entry["state"]=="entered" and entry["name"]=="Traveler"
        active = dict(base,activation_id=entry["activation_id"])
        assert "error" in ask("view",dict(active,activation_id="stale",from_tick=None))
        first = ask("view",dict(active,from_tick=None))["result"]["data"]
        assert first["combat"]["health"]>0 and first["position"]==[254,2,2]
        assert any(m["kind"]=="npc" and m["health"] is None for m in first["mobs"])
        for bad in ([255,2], ["255",2,2], [255,2,500], [255,2,False]):
            assert "error" in ask("exchange",dict(active,action="track",value=bad))
        assert "error" in ask("exchange",dict(active,action="quit",value=None))
        home = ask("exchange",dict(active,action="home",value=None))["result"]
        assert home["inn"] is None and home["camp"] is None and home["recall_every"]==27000
        def travel(action, value):
            return ask("exchange",dict(active,action=action,value=value))
        inn = dict(ref="C"*32, name="Seaside")
        assert "error" in travel("check-in",dict(inn,name="x"*65))
        assert travel("check-in",inn)["result"]["inn"]["position"]==[254,2,2]
        camp = dict(ref="d"*32,position=[255,2,2])
        for invalid in ([500,2,2],[254,2,15],[254,2,False]):
            assert "error" in travel("camp",dict(camp,position=invalid))
        homes=travel("camp",camp)["result"]
        assert homes["camp"]["at"]==camp["position"] and homes["inn"]["ref"]=="c"*32
        assert homes["camp"]["position"]==[254,2,2]
        for invalid in (-1,0,False,"9",17.01):
            assert "error" in travel("mount",invalid)
        assert travel("mount",10.4)["result"]==dict(mounted=True,speed=10.4)
        assert travel("mount",None)["result"]==dict(mounted=False,was=True)
        assert not travel("mount",None)["result"]["was"]
        discover = dict(ref="a"*32,other="b"*32,territory=44,value=0)
        # Force the second write to fail. The first must be rolled back and
        # the same activation must still be able to make the discovery.
        with closing(sqlite3.connect(queue)) as db, db:
            db.execute("""CREATE TRIGGER fail_touch BEFORE UPDATE ON characters
                          BEGIN SELECT RAISE(ABORT,'test constraint'); END""")
        assert "error" in ask("exchange",dict(active,action="discover",value=discover))
        with closing(sqlite3.connect(queue)) as db, db:
            assert not db.execute("SELECT 1 FROM character_state WHERE system='territories'").fetchone()
            db.execute("DROP TRIGGER fail_touch")
        for fresh in (True,False):
            answer = ask("exchange",dict(active,action="discover",value=discover))
            assert answer["result"]=={"new":fresh,"discovered":1}
        assert "error" in ask("exchange",dict(active,action="discover",value=dict(discover,territory=65536)))
        assert "result" in ask("exchange",dict(active,action="track",value=[255,2,2]))
        time.sleep(.24)
        state = ask("view",dict(active,from_tick=first["tick"]))["result"]["data"]
        assert state["position"]==[255,2,2] and state["tick"]>first["tick"]
        def teleport(place):
            return ask("exchange",dict(active,action="gm",value=".teleport "+place))
        def gm(command):
            return ask("exchange",dict(active,action="gm",value=command))
        assert "XYZ 255.00" in gm(".gps")["result"]["message"]
        assert "error" in gm(".lookup item axe")
        assert "error" in gm(".additem 7")
        with closing(sqlite3.connect(queue)) as db, db:
            db.execute("CREATE TABLE client_catalog(definition INTEGER PRIMARY KEY,name TEXT COLLATE NOCASE,normalized TEXT,priority INTEGER)")
            db.execute("INSERT INTO client_catalog VALUES(7,'TestAxe','testaxe',0)")
        assert "teleport" not in gm(".help")["result"]["message"]
        assert "EverwardCore" in gm("/server info")["result"]["message"]
        assert "error" in gm(".debug position")
        assert "error" in teleport("harbor")
        with closing(sqlite3.connect(accounts)) as db, db:
            db.execute("UPDATE account_policy SET rank=2")
        assert "error" in teleport("unlisted")
        assert gm(".lookup item axe")["result"]["message"]=="7 TestAxe"
        assert gm(".lookup item axer")["result"]["message"]=="No matching items"
        assert "Added" in gm(".additem 7")["result"]["message"]
        assert "error" in gm(".removeitem 7 3")
        assert "Removed" in gm(".removeitem TestAxe")["result"]["message"]
        assert "error" in gm(".level 9000")
        assert "Level 2" in gm(".level 2")["result"]["message"]
        assert "Level 1" in gm(".level 1")["result"]["message"]
        assert "error" in gm(".gold -50")
        assert "teleport" in gm(".commands")["result"]["message"]
        assert "grounded" in gm(".debug position")["result"]["message"]
        assert "floor" in gm(".debug collision")["result"]["message"]
        assert "HP " in gm(".debug combat")["result"]["message"]
        assert "error" in teleport("250 2 2")
        assert "message" in teleport("harbor")["result"]
        arrived=ask("view",dict(active,from_tick=None))["result"]["data"]
        assert arrived["gm_warp"]==1 and arrived["position"]==[252,2,2]
        assert "message" in teleport("login")["result"]
        returned=ask("view",dict(active,from_tick=None))["result"]["data"]
        assert returned["gm_warp"]==2 and returned["position"]==[254,2,2]
        with closing(sqlite3.connect(accounts)) as db, db:
            db.execute("UPDATE account_policy SET rank=1")
        assert "error" in teleport("login")
        assert "error" in gm(".level 2")
        assert "error" in gm(".additem 7")
        pref = dict(character=1,lease=lease,name="autoTraversal",value=True)
        assert ask("preference",pref)=={"changed":True}
        assert ask("preference",pref)=={"changed":False}
        with closing(sqlite3.connect(queue)) as db:
            item, = db.execute("SELECT data FROM character_state WHERE system='preferences'").fetchone()
            assert json.loads(item)["updated_at"]
        assert "error" in ask("preference",dict(pref,character=2))
        assert "error" in ask("preference",dict(pref,name="chatLanguage",value=23))
        assert ask("link-leave",active)["result"]["state"]=="left"
        assert "error" in ask("view",dict(active,from_tick=None))
    with run(token,persist=True):
        entry = ask("link-enter",base)["result"]
        active = dict(base,activation_id=entry["activation_id"])
        assert "error" in ask("link-leave",dict(active,activation_id="stale"))
    with run(token,persist=True):
        entry = ask("link-enter",base)["result"]
        active = dict(base,activation_id=entry["activation_id"])
        assert ask("exchange",dict(active,action="jump",value=None))["result"]["jumped"]
        assert ask("link-leave",active)["result"]["state"]=="left"
    with run(token,rejected=True,persist=True):
        assert ask("link-enter",base)["result"]["state"]=="entered"
        with closing(sqlite3.connect(accounts)) as db, db:
            db.execute("UPDATE game_leases SET expires_at=0")
    assert save.read_bytes()==before
    with closing(sqlite3.connect(accounts)) as db, db:
        db.execute("UPDATE game_leases SET expires_at=4102444800")
    with run(token,persist=True,saved=True):
        entry = ask("link-enter",base)["result"]
        active = dict(base,activation_id=entry["activation_id"])
        assert "result" in ask("exchange",dict(active,action="track",value=[255,2,2]))
        time.sleep(.24)
        receipt = ask("link-leave",active)
        assert receipt["result"]["state"]=="left" and receipt["result"]["position"]==[255,2,2]
        with closing(sqlite3.connect(save)) as db:
            assert db.execute("SELECT tick FROM everward_world").fetchone()==(receipt["tick"],)
    with run(token,persist=True):
        entry = ask("link-enter",base)["result"]
        assert entry["position"]==[255,2,2]
        active = dict(base,activation_id=entry["activation_id"])
        assert ask("link-leave",active)["result"]["state"]=="left"
        # An earlier successful leave cannot authorize publishing an interrupted stay.
        assert ask("link-enter",base)["result"]["state"]=="entered"
    with run(token,persist=True,rejected=True):
        entry = ask("link-enter",base)["result"]
        with closing(sqlite3.connect(save)) as db, db:
            db.execute("UPDATE everward_world SET revision=revision+1")
        changed = save.read_bytes()
        ask("link-leave",dict(base,activation_id=entry["activation_id"]),wait=False)
    assert save.read_bytes()==changed
    import client_combat
    import client_inventory
    import client_quests
    client_combat.test(root,run,ask,base,token)
    client_quests.test(root,run,ask,base,token)
    client_inventory.test(root,run,ask,base,token)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        test(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(tmp), sys.argv[3:]==["--mysql"])
