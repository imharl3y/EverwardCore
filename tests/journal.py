"""Exercise authenticated quest actions and world events across process restarts."""
from contextlib import closing
import hashlib
from pathlib import Path
import secrets
import sqlite3
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from trades import trade_catalog

SCHEMA = """
CREATE TABLE metadata(format INTEGER,id TEXT,azoth_cap INTEGER);
CREATE TABLE quests(key INTEGER PRIMARY KEY,id TEXT,type TEXT,destination TEXT,achievement TEXT,requires_achievement TEXT,level INTEGER,repeatable INTEGER,abandonable INTEGER,unsupported INTEGER,xp INTEGER,copper INTEGER,standing INTEGER,azoth INTEGER,chance INTEGER,tokens INTEGER,reputation INTEGER);
CREATE TABLE tasks(quest INTEGER,idx INTEGER,id TEXT,type TEXT,name TEXT,target TEXT,topic TEXT,tag TEXT,quantity INTEGER,definition INTEGER,chance INTEGER,stay INTEGER,x REAL,y REAL,radius REAL,PRIMARY KEY(quest,idx));
CREATE TABLE children(quest INTEGER,parent INTEGER,ordinal INTEGER,child INTEGER,PRIMARY KEY(quest,parent,ordinal));
CREATE TABLE offers(quest INTEGER,npc TEXT,PRIMARY KEY(quest,npc));
CREATE TABLE rewards(quest INTEGER,definition INTEGER,quantity INTEGER,PRIMARY KEY(quest,definition));
CREATE TABLE families(base TEXT,tag TEXT,PRIMARY KEY(base,tag));
CREATE TABLE standing(step INTEGER PRIMARY KEY,cost INTEGER);
CREATE TABLE mission_items(definition INTEGER PRIMARY KEY);
CREATE TABLE achievements(number INTEGER PRIMARY KEY,name TEXT);
CREATE TABLE standing_territories(id INTEGER PRIMARY KEY);
"""


def fixtures(root):
    trade_catalog(root)
    with closing(sqlite3.connect(root / "quests.sqlite")) as db, db:
        db.executescript(SCHEMA)
        db.executescript("""
            INSERT INTO metadata VALUES(1,'00000000-0000-0000-0000-000000000009',100);
            INSERT INTO quests VALUES
              (3207122276,'main','Journey','keeper','first','',1,0,1,0,100,90,170,15,100,0,0),
              (1748255856,'follow','Journey','keeper','second','first',2,0,1,0,0,5,0,0,0,0,0);
            INSERT INTO tasks VALUES
              (3207122276,0,'chat','taskconversationtopic','keeper','','begin','',1,0,0,0,0,0,0),
              (3207122276,1,'ore','taskgatherandreturnitems','ore','','','',2,10,0,1,0,0,0),
              (3207122276,2,'story','consecutivetaskcontainer','','','','',1,0,0,0,0,0,0),
              (1748255856,0,'make','taskcraftrecipe','','bar','','',1,0,0,0,0,0,0),
              (1748255856,1,'hunt','taskkillcontribution','','dummy','','',1,0,0,0,0,0,0),
              (1748255856,2,'story2','simpletaskcontainer','','','','',1,0,0,0,0,0,0);
            INSERT INTO children VALUES(3207122276,2,0,0),(3207122276,2,1,1),
                                       (1748255856,2,0,0),(1748255856,2,1,1);
            INSERT INTO offers VALUES(3207122276,'keeper'),(1748255856,'keeper');
            INSERT INTO rewards VALUES(3207122276,7,1);
            INSERT INTO standing VALUES(0,50),(1,100),(2,200);
            CREATE TABLE IF NOT EXISTS standing_territories(id INTEGER PRIMARY KEY);
            INSERT INTO standing_territories VALUES(4);
        """)
    with closing(sqlite3.connect(root / "dialogue.sqlite")) as db, db:
        db.executescript("""
            CREATE TABLE metadata(format,population);
            INSERT INTO metadata VALUES(1,'00000000-0000-0000-0000-000000000001');
            CREATE TABLE speakers(spawn,npc,name,x,y,z,territory,reach);
            INSERT INTO speakers VALUES(1,'keeper','Keeper',-40,0,0,4,12),(2,'guide','Guide',-40,0,0,4,10);
            CREATE TABLE states(id,npc,line,level,achievement,completed,active,task);
            INSERT INTO states VALUES(1,'keeper','Welcome',0,'',0,0,''),
                                     (2,'keeper','New task',2,'first',3207122276,0,'');
            CREATE TABLE topics(state,topic,prompt,response,unlock,level,achievement);
            INSERT INTO topics VALUES(1,'begin','Which path?','Take the trail','',0,'');
            CREATE TABLE offers(state,quest);
            INSERT INTO offers VALUES(1,3207122276),(2,1748255856);
        """)


def test(exe, sql, root):
    fixtures(root)
    state, cfg = root / "world.sqlite", root / "test.conf"
    config = ("backend=sqlite\ndatabase=world.sqlite\naccounts=accounts.sqlite\nlevels=levels.json\n"
              "equipment=equipment.json\ncombat=.\npopulation=on\ntrades=on\nquests=on\n")
    cfg.write_text(config, encoding="utf8")
    owner, other = secrets.token_urlsafe(32), secrets.token_urlsafe(32)
    with closing(sqlite3.connect(root / "accounts.sqlite")) as db, db:
        db.executescript("""
            CREATE TABLE accounts(id INTEGER PRIMARY KEY,owner TEXT,created_at INTEGER);
            INSERT INTO accounts VALUES(1,'owner',100),(2,'guest',200);
            CREATE TABLE account_policy(account INTEGER,rank INTEGER,banned INTEGER,suspended_until INTEGER);
            INSERT INTO account_policy VALUES(1,3,0,NULL),(2,0,0,NULL);
            CREATE TABLE tokens(hash BLOB PRIMARY KEY,account INTEGER,expires_at INTEGER);
        """)
        for i, token in enumerate((owner, other), 1):
            db.execute("INSERT INTO tokens VALUES(?,?,4102444800)", (hashlib.sha256(token.encode()).digest(), i))

    def run(*args, token=owner, ok=True):
        before = state.read_bytes() if not ok else None
        p = subprocess.run([exe, "--config", cfg, "--sql", sql, *map(str, args)], cwd=root, timeout=12,
                           capture_output=True, input=(token+"\n").encode())
        assert owner.encode() not in p.stdout+p.stderr and other.encode() not in p.stdout+p.stderr
        assert p.returncode == (0 if ok else 1), (args, p.returncode, p.stdout, p.stderr)
        if not ok:
            assert state.read_bytes() == before, ("Journal mutation after rejection", args)
            assert b"quest.completed" not in p.stdout
        return p.stdout

    def rows(query):
        with closing(sqlite3.connect(state)) as db:
            return db.execute(query).fetchall()

    main, follow = 3207122276, 1748255856
    run("--create", "Artisan", -40, 0, 0)
    run("--talk", 1, "keeper", ok=False)
    run("--enter", 1)
    assert b"Keeper" in run("--npcs", 1, 12)
    assert b"Welcome" in run("--talk", 1, "keeper")
    run("--journal", 1, token=other, ok=False)
    run("--accept", 1, "keeper", main, token=other, ok=False)
    run("--accept", 1, "keeper", follow, ok=False)
    run("--accept", 1, "keeper", main)
    run("--unpin", 1, main)
    assert b"pinned=0" in run("--quest", 1, main)
    run("--pin", 1, main)
    run("--abandon", 1, main)
    assert not rows("SELECT * FROM everward_quest_tasks")
    run("--accept", 1, "keeper", main)
    run("--turn-in", 1, "keeper", main, ok=False)
    run("--talk", 1, "keeper", "hidden", ok=False)
    assert b"Take the trail" in run("--talk", 1, "keeper", "begin")
    run("--gather", 1, 1)
    run("--ticks", 30)
    assert b"ready=1" in run("--journal", 1)
    run("--turn-in", 1, "guide", main, ok=False)
    run("--move", 1, -65, 0, 0)
    run("--turn-in", 1, "keeper", main, ok=False)
    run("--move", 1, -40, 0, 0)
    run("--turn-in", 1, "keeper", main, token=other, ok=False)
    assert b"quest.completed" in run("--turn-in", 1, "keeper", main)
    run("--turn-in", 1, "keeper", main, ok=False)
    run("--accept", 1, "keeper", main, ok=False)
    assert rows("SELECT xp,copper FROM everward_characters") == [(100,90)]
    assert rows("SELECT definition_id,quantity FROM everward_items") == [(7,1)]
    assert rows("SELECT azoth FROM everward_journals") == [(15,)]
    assert rows("SELECT territory_id,rank_value,xp FROM everward_standing") == [(4,2,20)]
    assert rows("SELECT achievement FROM everward_achievements") == [("first",)]
    assert rows("SELECT active_flag,completed_flag,pin_order FROM everward_quests") == [(0,1,0)]
    assert b"New task" in run("--talk", 1, "keeper")
    run("--accept", 1, "keeper", follow)
    run("--grant-item", 1, 10, 2)
    run("--craft", 1, "forge", 123, 1)
    assert rows("SELECT task_index,progress_value FROM everward_quest_tasks ORDER BY task_index") == [(0,1),(1,0)]
    uid, = rows("SELECT instance_uuid FROM everward_items WHERE definition_id=7")[0]
    run("--equip", 1, 0, 24, uid)
    run("--spawn-enemy", 99, "Dummy", 1, -39, 0, 0)
    run("--attack", 1, 99, 24, "light")
    run("--ticks", 2)
    if not rows("SELECT 1 FROM everward_enemies WHERE entity_id=99 AND health=0"):
        run("--attack", 1, 99, 24, "light")
    assert b"ready=1" in run("--quest", 1, follow)
    run("--turn-in", 1, "keeper", follow)
    assert rows("SELECT count(*) FROM everward_quests WHERE completed_flag=1") == [(2,)]
    assert not rows("PRAGMA foreign_key_check")
    cfg.write_text(config.replace("quests=on", "quests=off"), encoding="utf8")
    run("--ticks", 1, ok=False)
    cfg.write_text(config, encoding="utf8")
    with closing(sqlite3.connect(root / "quests.sqlite")) as db, db:
        db.execute("UPDATE metadata SET id='00000000-0000-0000-0000-000000000008'")
    run("--ticks", 1, ok=False)
    print("NPC dialogue, gathering, crafting, combat, receipts and journal ownership passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        test(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(folder))
