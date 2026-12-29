"""Integrated native worldserver smoke test with synthetic, local-only geometry."""
from contextlib import closing
import json
import math
from pathlib import Path
import sqlite3
import struct
import subprocess
import sys
import tempfile


def fixtures(root):
    meta = dict(version=1, id="00000000-0000-0000-0000-000000000001", size=8, columns=2,
                rows=1, spacing=1, scale=.5, offset_x=248, offset_y=0, ocean=0)
    (root / "map.terrain").write_bytes(json.dumps(meta).encode().ljust(4096) + struct.pack("<128H", *([4]*128)))
    with closing(sqlite3.connect(root / "geometry.sqlite")) as db:
        db.executescript("""
            CREATE TABLE scene(format INTEGER,id TEXT,info TEXT);
            INSERT INTO scene VALUES (2,'00000000-0000-0000-0000-000000000002','{}');
            CREATE TABLE instances(id INTEGER PRIMARY KEY,model INTEGER,matrix BLOB);
            CREATE TABLE parts(id INTEGER PRIMARY KEY,model INTEGER,extent BLOB,data BLOB);
            CREATE VIRTUAL TABLE bounds USING rtree(id,x0,x1,y0,y1,z0,z1);
            INSERT INTO bounds VALUES (1,258,258,0,8,0,8);
        """)
        db.execute("INSERT INTO instances VALUES (1,1,?)",
                   (struct.pack("<12d", 1,0,0, 0,1,0, 0,0,1, 258,0,0),))
        db.execute("INSERT INTO parts VALUES (1,1,?,?)",
                   (struct.pack("<6d", 0,0, 4,4, 4,4),
                    struct.pack("<18d", 0,0,0, 0,8,0, 0,8,8, 0,0,0, 0,8,8, 0,0,8)))
        # A shallow ramp off the route used by the wall and jump tests.
        db.execute("INSERT INTO bounds VALUES (2,249,253,4,8,3,4)")
        db.execute("INSERT INTO instances VALUES (2,2,?)",
                   (struct.pack("<12d", 1,0,0, 0,1,0, 0,0,1, 249,4,3),))
        db.execute("INSERT INTO parts VALUES (2,2,?,?)",
                   (struct.pack("<6d", 2,2, 2,2, .5,.5),
                    struct.pack("<18d", 0,0,0, 4,0,1, 4,4,1, 0,0,0, 4,4,1, 0,4,0)))
        db.commit()


def test(exe, sql, root):
    fixtures(root)
    assets = [root / name for name in ("map.terrain", "geometry.sqlite")]
    original = [p.read_bytes() for p in assets]
    cfg = root / "test.conf"
    plain = "backend=sqlite\ndatabase=state.sqlite\n"
    terrain = "terrain=map.terrain\n"
    scene = "scene=geometry.sqlite\n"
    full = plain + terrain + scene

    def run(*args, config=full, ok=True):
        cfg.write_text(config, encoding="utf8")
        result = subprocess.run([exe, "--sql", sql, "--config", cfg, *map(str, args)], cwd=root,
                                capture_output=True, timeout=15, check=False)
        assert result.returncode == (0 if ok else 1), (args, result)
        return [json.loads(line) for line in result.stdout.splitlines()]

    def fields(events, name):
        return dict(s.split("=", 1) for s in next(e["message"] for e in events if e["event"] == name).split())

    run("--walk", 1, 3, 0, 5, config=plain, ok=False)
    run("--status", config=plain+scene, ok=False)
    run("--status", config=full+scene, ok=False)
    run("--status", config=full+"log=map.terrain\n", ok=False)
    run("--status", config=full+"log=geometry.sqlite-wal\n", ok=False)
    run("--status", config=full.replace("state.sqlite", "geometry.sqlite"), ok=False)
    assert fields(run("--height", 255.5, 2), "terrain.height")["height"] == "2"
    run("--spawn", 1, "Walker", 254, 2, -1)
    run("--spawn", 2, "Marker", 256, 2, 2)
    run("--status", config=plain, ok=False)
    run("--status", config=plain+terrain, ok=False)
    run("--move", 1, 258, 2, 2, ok=False)
    run("--move", 1, 999, 2, 2, ok=False)
    run("--watch", 1, -1, "--ticks", 1, ok=False)
    run("--walk", 1, "1e90", 0, 2, ok=False)
    run("--spawn", 3, "Inside", 258, 3, 2, ok=False)
    assert "tick=0 entities=2" in run("--status")[-1]["message"]
    events = run("--watch", 1, 1, "--walk", 1, 150, 0, 1)
    assert math.isclose(float(fields(events, "world.body")["x"]), 257.65)
    assert fields(events, "world.body")["blocked"] == "true"
    assert fields(events, "world.stream")["tile_loads"] == "2"
    assert int(fields(events, "world.stream")["cells"]) > 0
    assert fields(run("--body", 1), "world.body")["vx"] == "0"
    assert "regions=1" in run("--status")[-1]["message"]
    events = run("--watch", 1, 1, "--walk", 1, -6, 0, 25)
    assert [e["event"] for e in events if e["event"].startswith("interest.")] == ["interest.enter", "interest.leave"]
    airborne = fields(run("--jump", 1, 0, 0, 8), "world.body")
    assert airborne["grounded"] == "false" and float(airborne["z"]) > 2
    run("--jump", 1, 0, 0, 1, ok=False)
    run("--ticks", 40)
    assert fields(run("--body", 1), "world.body")["grounded"] == "true"
    run("--move", 1, 254, 3, 4)
    events = run("--run-for", 1)
    assert events[-1]["event"] == "world.saved"
    assert fields(run("--body", 1), "world.body")["grounded"] == "true"
    run("--move", 1, 251, 6, 4.5)
    landing = fields(run("--velocity", 1, 0, 0, 0, 120), "world.body")
    assert landing["grounded"] == "true" and float(landing["vx"]) == 0
    assert abs(float(landing["x"]) - 251) < .05
    assert original == [p.read_bytes() for p in assets]
    print("Movement, collisions, streaming, map identity and reload passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        test(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(folder))
