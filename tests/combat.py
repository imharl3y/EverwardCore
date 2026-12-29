"""Check combat, progression, ownership and delayed effects across worldserver restarts."""
from contextlib import closing
import hashlib
import json
from pathlib import Path
import secrets
import sqlite3
import subprocess
import sys
import tempfile


def rules(root):
    def write(name, **values):
        (root / name).write_text(json.dumps(values), encoding="utf8")

    write("equipment.json", format=1, items={
        "7": dict(slots=[24, 25], stack=1, durability=750, binds=True, artifact=False)})
    write("levels.json", format=1, levels=[dict(xp=0, points=0, score=100, reset=0),
          dict(xp=100, points=5, score=125, reset=0)], slots={}, required={}, kills=[0, 10],
          creatures={"Dummy": 1, "Guard": 1}, gap={"0": 0}, health=[0]*496, power=[0]*496,
          bonuses=[], scaling={})
    write("gear.json", format=1, levels={"1": dict(score=100)}, items={"7": dict(score=100, row="blade")},
          weapons={"blade": dict(damage=100, ticks=2, light=[1, "Strike"], critical=1, chance=0)},
          armour={}, creatures={name: dict(physical=0, elemental=0, weak={}) for name in ["Dummy", "Guard"]})
    write("combat.json", version=1, max_health=800, reach=3, cooldown_ticks=2, enemy_reach=2,
          enemy_cooldown_ticks=5, respawn_ticks=7, regen_delay_ticks=30, regen_per_second=10,
          default_coefficient=1, levels={"1": [150, 100]}, types={"Solo": [1, 1]},
          creatures={"Dummy": dict(type="Solo", health_mod=1, damage_mod=1),
                     "Guard": dict(type="Solo", health_mod=4, damage_mod=10)})
    with closing(sqlite3.connect(root / "mastery.sqlite")) as db:
        db.executescript("""
            CREATE TABLE pools(id,cap);
            INSERT INTO pools VALUES(123,3);
            CREATE TABLE costs(rank,xp);
            INSERT INTO costs VALUES(0,10),(1,10),(2,10);
            CREATE TABLE weapons(definition,pool);
            INSERT INTO weapons VALUES(7,123);
            CREATE TABLE nodes(id,pool,name,side,row_index,prerequisite,active,enabled);
            INSERT INTO nodes VALUES(11,123,'bolt',0,0,0,1,1),(12,123,'power',0,1,11,0,1),
                                    (13,123,'final',0,2,12,0,1);
        """)
    with closing(sqlite3.connect(root / "ability-rules.sqlite")) as db:
        db.executescript("""
            CREATE TABLE casts(name,upgrades,cooldown,mana);
            INSERT INTO casts VALUES('bolt','',5,5),('bolt','power',5,5);
            CREATE TABLE strikes(name,upgrades,delay,coefficient,element,reach,speed,threshold,bonus);
            INSERT INTO strikes VALUES('bolt','',3,1.0,'Fire',4.0,0.0,0.0,1.0),
                                      ('bolt','power',3,2.0,'Fire',4.0,0.0,0.0,1.0);
        """)


def test(exe, sql, root):
    cfg = root / "world.conf"
    auth, state = root / "accounts.sqlite", root / "world.sqlite"
    cfg.write_text("backend=sqlite\ndatabase=world.sqlite\naccounts=accounts.sqlite\n"
                   "levels=levels.json\nequipment=equipment.json\ncombat=.\n", encoding="utf8")
    host, other = (secrets.token_urlsafe(32) for _ in range(2))
    with closing(sqlite3.connect(auth)) as db:
        db.executescript("""
            CREATE TABLE accounts(id INTEGER PRIMARY KEY,owner TEXT,created_at INTEGER);
            INSERT INTO accounts VALUES(1,'owner',100),(2,'other',200);
            CREATE TABLE account_policy(account INTEGER,rank INTEGER,banned INTEGER,suspended_until INTEGER);
            INSERT INTO account_policy VALUES(1,3,0,NULL),(2,0,0,NULL);
            CREATE TABLE tokens(hash BLOB PRIMARY KEY,account INTEGER,expires_at INTEGER);
        """)
        for index, token in enumerate([host, other], 1):
            db.execute("INSERT INTO tokens VALUES(?,?,4102444800)", (hashlib.sha256(token.encode()).digest(), index))
        db.commit()
    before = auth.read_bytes()
    rules(root)

    def invoke(*args, token=host, ok=True):
        original = state.read_bytes() if not ok else None
        result = subprocess.run([exe, "--config", cfg, "--sql", sql, *map(str, args)], cwd=root, timeout=15,
                                capture_output=True, input=(token + "\n").encode())
        assert all(t.encode() not in result.stdout + result.stderr for t in (host, other))
        assert result.returncode == (0 if ok else 1), (args, result.stdout, result.stderr)
        if original is not None:
            assert state.read_bytes() == original, ("failed command changed save", args)
        return [json.loads(line)["event"] for line in result.stdout.splitlines()]

    def row(query):
        with closing(sqlite3.connect(state)) as db:
            result, = db.execute(query)
            return result

    invoke("--migrate")
    invoke("--create", "Tester", 0, 0, 0)
    invoke("--grant-item", 1, 7, 1)
    instance, = row("SELECT instance_uuid FROM everward_items")
    invoke("--equip", 1, 0, 24, instance)
    invoke("--spawn-enemy", 10, "Dummy", 1, 1, 0, 0, token=other, ok=False)
    invoke("--spawn-enemy", 10, "Dummy", 1, 1, 0, 0)
    invoke("--spawn-enemy", 20, "Guard", 1, 10, 0, 0)
    invoke("--enemy", 10)
    invoke("--combat", 1)
    for args in [("--attack", 1, 10, 24, "light"), ("--combat", 1), ("--mastery", 1, 24)]:
        invoke(*args, token=other, ok=False)
    invoke("--attack", 1, 20, 24, "light", ok=False)
    invoke("--learn", 1, 24, 11, ok=False)
    invoke("--attack", 1, 10, 24, "light")
    assert row("SELECT health,target_id FROM everward_enemies WHERE entity_id=10") == (50, 1)
    invoke("--attack", 1, 10, 24, "light", ok=False)
    invoke("--ticks", 2)
    assert "combat.kill" in invoke("--attack", 1, 10, 24, "light")
    invoke("--ticks", 2)
    invoke("--attack", 1, 10, 24, "light", ok=False)
    assert row("SELECT xp FROM everward_characters") == (20,)
    assert row("SELECT rank_value,xp FROM everward_mastery") == (2, 0)
    invoke("--mastery", 1, 24)
    invoke("--learn", 1, 24, 11, token=other, ok=False)
    invoke("--learn", 1, 24, 11)
    assert row("SELECT slot0 FROM everward_mastery") == (11,)
    invoke("--learn", 1, 24, 12)
    invoke("--bind", 1, 24, 1, 11)
    assert row("SELECT slot0,slot1 FROM everward_mastery") == (0, 11)
    invoke("--cast", 1, 20, 24, 1, ok=False)
    invoke("--move", 1, 9, 0, 0)
    invoke("--cast", 1, 20, 24, 1, token=other, ok=False)
    invoke("--cast", 1, 20, 24, 1)
    assert row("SELECT damage FROM everward_impacts") == (200,)
    assert row("SELECT mana FROM everward_vitals") == (95,)
    invoke("--cast", 1, 20, 24, 1, ok=False)
    invoke("--move", 1, 0, 0, 0)
    assert "combat.miss" in invoke("--ticks", 3)
    assert row("SELECT health,target_id FROM everward_enemies WHERE entity_id=20") == (600, 0)
    invoke("--ticks", 2)
    invoke("--move", 1, 9, 0, 0)
    invoke("--cast", 1, 20, 24, 1)
    invoke("--ticks", 2)
    assert row("SELECT COUNT(*) FROM everward_impacts") == (1,)
    invoke("--ticks", 1)
    assert row("SELECT COUNT(*) FROM everward_impacts") == (0,)
    assert row("SELECT health,target_id FROM everward_enemies WHERE entity_id=20") == (400, 1)
    assert "combat.death" in invoke("--ticks", 5)
    assert row("SELECT health,kills,deaths FROM everward_vitals") == (0, 1, 1)
    invoke("--attack", 1, 20, 24, "light", ok=False)
    invoke("--respawn", 1, token=other, ok=False)
    invoke("--ticks", 6)
    assert row("SELECT health FROM everward_vitals") == (0,)
    assert "combat.respawn" in invoke("--ticks", 1)
    assert row("SELECT health,mana FROM everward_vitals") == (800, 100)
    assert row("SELECT x FROM everward_entities WHERE id=1") == (0,)
    invoke("--respawn", 1, ok=False)
    invoke("--move", 1, 9, 0, 0)
    invoke("--attack", 1, 20, 24, "light")
    invoke("--ticks", 4)
    invoke("--cast", 1, 20, 24, 1)
    invoke("--ticks", 1)
    assert row("SELECT COUNT(*) FROM everward_impacts") == (0,)
    invoke("--move", 1, 0, 0, 0, ok=False)
    invoke("--respawn", 1)
    assert row("SELECT health,mana,deaths FROM everward_vitals") == (800, 100, 2)
    assert row("SELECT COUNT(*) FROM everward_cooldowns") == (1,)
    assert "combat.enemy_respawn" in invoke("--ticks", 1800)
    assert row("SELECT health FROM everward_enemies WHERE entity_id=10") == (150,)
    invoke("--attack", 1, 10, 24, "light")
    invoke("--ticks", 5)
    assert row("SELECT health FROM everward_vitals") == (700,)
    invoke("--move", 1, 5, 0, 0)
    invoke("--ticks", 29)
    assert row("SELECT health FROM everward_vitals") == (700,)
    invoke("--ticks", 1)
    assert row("SELECT health FROM everward_vitals") == (710,)
    config = cfg.read_text(encoding="utf8")
    cfg.write_text(config.replace("combat=.\n", ""), encoding="utf8")
    invoke("--ticks", 1, ok=False)

    # A closed character backup carries explicit progression and vitals.
    # The importer reads only the matching UUID and never writes to it.
    source = root / "source.sqlite"
    state = root / "imported.sqlite"
    cfg.write_text(config.replace("world.sqlite", state.name), encoding="utf8")
    uid = "00000000-0000-0000-0000-000000000111"
    with closing(sqlite3.connect(source)) as db:
        db.executescript("""
            CREATE TABLE local_runtime_state(singleton,format,tick,spawn);
            INSERT INTO local_runtime_state VALUES(1,1,110,'{"version":1,"x":1,"y":2,"z":3}');
            CREATE TABLE local_world(singleton,format);
            INSERT INTO local_world VALUES(1,1);
            CREATE TABLE characters(id INTEGER PRIMARY KEY,name,uuid,owner,deleted_at);
            CREATE TABLE character_state(character_id,system,data);
            CREATE TABLE local_combat(singleton,state);
        """)
        db.execute("INSERT INTO characters VALUES(7,'Scout',?,'owner',NULL)", (uid,))
        db.execute("INSERT INTO character_state VALUES(7,'tradeskill',?)",
                   (json.dumps(dict(progress={"123": [1, 4]})),))
        db.execute("INSERT INTO character_state VALUES(7,'abilities',?)",
                   (json.dumps(dict(version=1, bought={"123":[11]}, slots={"123":[0,0,11]}, chosen=[123], reset=[])),))
        vitals = dict(health=405.25, cooldown=113, respawn_tick=0, heal_tick=111, kills=18, deaths=9)
        db.execute("INSERT INTO local_combat VALUES(1,?)", (json.dumps(dict(version=1, players={uid:vitals})),))
        db.commit()
    original = source.read_bytes()
    invoke("--import-characters", source)
    assert source.read_bytes() == original
    assert row("SELECT health,kills,deaths,attack_ready,home_z FROM everward_vitals") == (405.25,18,9,113,3)
    assert row("SELECT rank_value,xp,slot2 FROM everward_mastery") == (1,4,11)
    invoke("--run-for", 1)
    assert row("SELECT health FROM everward_vitals")[0] >= 415.25
    assert auth.read_bytes() == before
    print("Combat ownership, kills, mastery upgrades, delayed hits, misses, death and respawn passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        test(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(folder))
