"""Start a fresh native process for each command in an isolated temporary world."""
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile


def test(exe, sql, root):
    cfg = root / "worldserver.conf"
    cfg.write_text("backend=sqlite\ndatabase=isolated/world.sqlite\n", encoding="utf8")
    output = root / "isolated/world.sqlite"
    source = root / "terrain-world.sqlite"

    def invoke(*args, ok=True):
        result = subprocess.run([exe, "--config", cfg, "--sql", sql, *map(str, args)],
                                cwd=root, capture_output=True, timeout=15, check=False)
        if result.returncode != (0 if ok else 1):
            raise AssertionError((args, result.returncode, result.stdout, result.stderr))
        events = [json.loads(line) for line in result.stdout.splitlines()]
        if not ok:
            assert any(e["level"] == "error" for e in events), result
        return events

    def snapshot():
        with closing(sqlite3.connect(output.as_uri() + "?mode=ro", uri=True)) as db:
            return (db.execute("SELECT tick FROM everward_world").fetchone()[0],
                    db.execute("SELECT id,name,x,y,z FROM everward_entities ORDER BY id").fetchall())

    with closing(sqlite3.connect(source)) as db:
        db.executescript("""
            CREATE TABLE local_runtime_state(singleton, format, tick, spawn);
            INSERT INTO local_runtime_state VALUES (1,1,42,'{"version":1,"x":20,"y":25,"z":7}');
            CREATE TABLE local_world(singleton, format);
            INSERT INTO local_world VALUES (1,1);
            CREATE TABLE characters(id INTEGER PRIMARY KEY,name,deleted_at);
            INSERT INTO characters VALUES (7,'Test A',NULL),(8,'Test B',NULL),(9,'Archived',1);
            CREATE TABLE character_state(character_id,system,data);
            INSERT INTO character_state VALUES (7,'local_position','{"version":1,"x":255,"y":0,"z":2}');
        """)
    before = source.read_bytes()
    assert "applied=28" in invoke("--migrate")[-1]["message"]
    assert "applied=0" in invoke("--migrate")[-1]["message"]
    assert snapshot() == (0, [])
    # Model a populated 0.1 database with the original three migrations.
    with closing(sqlite3.connect(output)) as db:
        db.executescript("""
            DROP TABLE everward_map;
            DROP TABLE everward_standing;
            DROP TABLE everward_achievements;
            DROP TABLE everward_quest_tasks;
            DROP TABLE everward_quests;
            DROP TABLE everward_journals;
            DROP TABLE everward_quest_world;
            DROP TABLE everward_jobs;
            DROP TABLE everward_depleted;
            DROP TABLE everward_storage;
            DROP TABLE everward_trades;
            DROP TABLE everward_recipes;
            DROP TABLE everward_trade_world;
            DROP TABLE everward_loot;
            DROP TABLE everward_actors;
            DROP TABLE everward_dormant;
            DROP TABLE everward_participants;
            DROP TABLE everward_population;
            DROP TABLE everward_impacts;
            DROP TABLE everward_cooldowns;
            DROP TABLE everward_enemies;
            DROP TABLE everward_vitals;
            DROP TABLE everward_mastery;
            DROP TABLE everward_items;
            DROP TABLE everward_characters;
            DELETE FROM everward_migrations WHERE version>=4;
            INSERT INTO everward_entities(id,name,x,y,z) VALUES (99,'Kept',1,2,3);
        """)
    assert "applied=25" in invoke("--migrate")[-1]["message"]
    assert snapshot() == (0, [(99, "Kept", 1, 2, 3)])
    invoke("--despawn", 99)
    invalid = root / "broken.sqlite"
    invalid.write_bytes(before)
    with closing(sqlite3.connect(invalid)) as db:
        db.execute("""UPDATE character_state SET data='{"version":1,"x":true,"y":0,"z":0}'""")
        db.commit()
    invoke("--import-snapshot", invalid, ok=False)
    invoke("--import-snapshot", output, ok=False)
    assert snapshot() == (0, [])
    invoke("--import-snapshot", source)
    invoke("--import-snapshot", source, ok=False)
    assert source.read_bytes() == before
    assert snapshot() == (42, [(7, "Test A", 255, 0, 2), (8, "Test B", 20, 25, 7)])
    assert "regions=2" in invoke("--velocity", 7, 2, 0, 0, 30)[-1]["message"]
    invoke("--ticks", 30)
    assert snapshot()[0] == 102 and snapshot()[1][0][2] == 257
    invoke("--spawn", 7, "Duplicate", 1, 2, 3, ok=False)
    invoke("--move", 7, "NaN", 2, 3, ok=False)
    invoke("--ticks", -1, ok=False)
    assert snapshot()[1][0][2] == 257
    invoke("--spawn", 12, "Third", 0, 1, 2)
    invoke("--move", 12, -1, -257, 4)
    assert snapshot()[1][-1] == (12, "Third", -1, -257, 4)
    before_queries = snapshot()
    assert invoke("--region", -1, -2)[0]["message"] == 'id=12 name="Third" x=-1 y=-257 z=4'
    assert invoke("--nearby", 257, 0, 3, 1)[0]["message"].startswith("id=7 ")
    assert invoke("--nearby", 257, 0, 3, 0)[-1]["message"] == "matches=0"
    invoke("--nearby", 0, 0, 0, -1, ok=False)
    invoke("--region", 1.2, 7, ok=False)
    assert snapshot() == before_queries
    invoke("--despawn", 12)
    assert len(snapshot()[1]) == 2
    assert invoke("--run-for", 1)[-1]["event"] == "world.saved"
    assert snapshot()[0] > 102
    assert f"tick={snapshot()[0]}" in invoke("--status")[-1]["message"]
    print("Import, reload, motion, rollback and timed shutdown passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        test(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(folder))
