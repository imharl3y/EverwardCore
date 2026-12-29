"""Direct process test for the C++ world gateway. No host modules, game or network."""
from contextlib import closing, contextmanager
import hashlib
import json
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


def digest(key):
    return hashlib.sha256(key.encode()).digest()


def test(exe, sql, root):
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
    def run(login, *, revoked=False):
        with subprocess.Popen([*args, "--gateway", "1", queue], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, cwd=root) as proc:
            timer = threading.Timer(20, proc.kill)
            timer.start()
            try:
                proc.stdin.write((login+"\n").encode())
                proc.stdin.flush()
                ready = proc.stdout.readline()
                assert json.loads(ready)["event"] == "ready"
                yield
                if not revoked:
                    proc.stdin.close()
                assert proc.wait(timeout=4) == int(revoked)
                reply, log = proc.stdout.read(), proc.stderr.read()
                assert all(x.encode() not in ready+reply+log for x in (token,second,lease))
                assert json.loads(reply)["event"] == ("rejected" if revoked else "closed")
            finally:
                timer.cancel()
                if proc.poll() is None:
                    proc.kill()

    def ask(kind, data, *, cid=1):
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
            end = time.monotonic()+4
            while time.monotonic()<end:
                reply, = db.execute(f"SELECT result FROM {table} WHERE id=?", (key,)).fetchone()
                if reply:
                    assert lease not in reply and token not in reply
                    return json.loads(reply)
                time.sleep(.005)
        raise AssertionError("No native queue response")

    base = dict(owner="owner", version=6, world_id=world, lease=lease)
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
        assert "teleport" not in gm(".help")["result"]["message"]
        assert "EverwardCore" in gm("/server info")["result"]["message"]
        assert "error" in gm(".debug position")
        assert "error" in teleport("harbor")
        with closing(sqlite3.connect(accounts)) as db, db:
            db.execute("UPDATE account_policy SET rank=2")
        assert "error" in teleport("unlisted")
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
    with run(token,revoked=True):
        assert ask("link-enter",base)["result"]["state"]=="entered"
        with closing(sqlite3.connect(accounts)) as db, db:
            db.execute("UPDATE game_leases SET expires_at=0")
    assert save.read_bytes()==before


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        test(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(tmp))
