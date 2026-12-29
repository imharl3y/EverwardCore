"""Exercise the transient world session over stdio with synthetic accounts and geometry."""
from contextlib import closing, contextmanager
import hashlib
import json
from pathlib import Path
import secrets
import sqlite3
import struct
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import journal
import physics


def test(exe, sql, root):
    journal.fixtures(root)
    physics.fixtures(root)
    # A two-metre cut in the first terrain tile. The wall test stays on
    # flat ground at y=2. Increasing y crosses the unsupported lip at y=3.
    with (root / "map.terrain").open("r+b") as terrain:
        terrain.seek(4096 + 4 * 8 * 2)
        terrain.write(bytes(3 * 8 * 2))
    # A supported crossing two metres to the east over the same cut.
    with closing(sqlite3.connect(root / "geometry.sqlite")) as geometry, geometry:
        geometry.execute("INSERT INTO bounds VALUES (3,255.5,256.5,2.5,7,2,2)")
        geometry.execute("INSERT INTO instances VALUES (3,3,?)",
                         (struct.pack("<12d", 1,0,0, 0,1,0, 0,0,1, 255.5,2.5,2),))
        geometry.execute("INSERT INTO parts VALUES (3,3,?,?)",
                         (struct.pack("<6d", .5,.5, 2.25,2.25, 0,0),
                          struct.pack("<18d", 0,0,0, 1,0,0, 1,4.5,0, 0,0,0, 1,4.5,0, 0,4.5,0)))
    state, accounts, cfg = root / "world.sqlite", root / "accounts.sqlite", root / "test.conf"
    cfg.write_text("backend=sqlite\ndatabase=world.sqlite\naccounts=accounts.sqlite\nlevels=levels.json\n"
                   "equipment=equipment.json\ncombat=.\npopulation=on\ntrades=on\nquests=on\n"
                   "terrain=map.terrain\nscene=geometry.sqlite\n", encoding="utf8")
    owner, guest, unknown = [secrets.token_urlsafe(32).encode() for _ in range(3)]
    with closing(sqlite3.connect(accounts)) as db, db:
        db.executescript("""
            CREATE TABLE accounts(id INTEGER PRIMARY KEY,owner TEXT,created_at INTEGER);
            INSERT INTO accounts VALUES(1,'owner',100),(2,'guest',200);
            CREATE TABLE account_policy(account INTEGER,rank INTEGER,banned INTEGER,suspended_until INTEGER);
            INSERT INTO account_policy VALUES(1,0,0,NULL),(2,3,0,NULL);
            CREATE TABLE tokens(hash BLOB PRIMARY KEY,account INTEGER,expires_at INTEGER);
        """)
        for i, token in enumerate((owner, guest), 1):
            db.execute("INSERT INTO tokens VALUES(?,?,4102444800)", (hashlib.sha256(token).digest(), i))

    def check_private(data):
        assert not any(token in data for token in (owner, guest, unknown)), "Exposed login token"

    base = [exe, "--config", cfg, "--sql", sql]
    create = subprocess.run([*base, "--create", "Traveler", "254", "2", "2"], input=owner+b"\n",
                            cwd=root, capture_output=True, timeout=15)
    check_private(create.stdout+create.stderr)
    assert create.returncode == 0, (create.stdout, create.stderr)
    with closing(sqlite3.connect(state)) as db:
        uuid, = db.execute("SELECT character_uuid FROM everward_characters WHERE entity_id=1").fetchone()
        tick, = db.execute("SELECT tick FROM everward_world").fetchone()
    before = state.read_bytes()

    @contextmanager
    def session(token=owner, *, code=0, eof=False):
        with subprocess.Popen([*base, "--session", "1"], cwd=root, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            # Bound blocking reads, including when the server forgets to flush a reply.
            timer = threading.Timer(15, proc.kill)
            timer.start()
            try:
                def exchange(command, event="state"):
                    line = command if isinstance(command, bytes) else command.encode()
                    proc.stdin.write(line+b"\n")
                    proc.stdin.flush()
                    raw = proc.stdout.readline()
                    check_private(raw)
                    assert raw.endswith(b"\n"), "Expected one complete session reply"
                    reply = json.loads(raw)
                    assert reply["event"] == event, reply
                    if event == "rejected":
                        assert reply == {"event": "rejected"}
                    return reply

                ready = exchange(token, "ready" if token == owner else "rejected")
                if token == owner:
                    assert (ready["id"], ready["uuid"], ready["name"]) == (1, uuid, "Traveler")
                    assert ready["position"] == [254, 2, 2] and ready["tick"] == tick
                    assert ready["health"] == ready["maximum"] > 0 and ready["level"] == 1
                    assert ready["participant"] is False
                yield exchange
                if eof:
                    proc.stdin.close()
                status = proc.wait(timeout=5)
                out, err = proc.stdout.read(), proc.stderr.read()
                check_private(out+err)
                assert status == code and not out, (status, out, err)
                if token != owner:
                    assert b"Traveler" not in err and uuid.encode() not in err
            finally:
                timer.cancel()
                if proc.poll() is None:
                    proc.kill()
                proc.wait()
        assert state.read_bytes() == before, "Transient session changed the saved world"

    # Even a high-ranked account cannot open someone else's character.
    for token in (unknown, guest):
        with session(token, code=1):
            pass

    with session() as send:
        send("enter")
        send("track 254 7 2")
        for _ in range(5):
            time.sleep(.08)
            edge = send("view")
        assert edge["grounded"] and edge["edgeHeld"] and edge["blocked"], edge
        assert 2.5 < edge["position"][1] <= 3 and edge["position"][2] == 2
        # A lower destination allows a real fall. Never assign a requested Z.
        send("track 254 5 0")
        time.sleep(.12)
        falling = send("view")
        assert not falling["edgeHeld"] and not falling["grounded"] and 0 < falling["position"][2] < 2
        for _ in range(8):
            time.sleep(.10)
            landed = send("view")
        assert landed["grounded"] and landed["position"] == [254, 5, 0]
        send("quit")

    with session() as send:
        send("enter")
        for _ in range(24):
            state_at = send("track 254 7 2")
            if state_at["position"]==[254,7,2]:
                break
            time.sleep(.05)
        assert state_at["grounded"] and not state_at["edgeHeld"] and state_at["position"]==[254,7,2]
        send("quit")

    with session() as send:
        send("enter")
        for target in ("256 2 2", "256 7 2"):
            send("track " + target)
            for _ in range(9):
                time.sleep(.09)
                over = send("view")
                assert not over["edgeHeld"] and over["grounded"] and over["position"][2] == 2, over
            assert over["position"] == [int(n) for n in target.split()], over
        send("quit")

    with session() as send:
        send("track 256 2 2", "rejected")
        time.sleep(.08)
        idle = send("view")
        assert idle["participant"] is False and idle["tick"] == tick
        assert send("enter")["participant"] is True
        entered = send("enter")
        assert entered["participant"] is True and isinstance(entered["mobs"], list)
        for command in ("track 256 2", "track nan 2 2", "track 500 2 2", "track 247 2 2",
                        "track 254 2 30", "enter 2", "view\0quit", "x"*300):
            send(command, "rejected")

        # Track a point behind the wall at x=258. Advance via the server clock.
        start = send("track 260 2 2")
        assert start["position"] == [254, 2, 2]
        time.sleep(.11)
        moved = send("view")
        assert moved["tick"] > start["tick"] and 254 < moved["position"][0] < 258
        assert moved["velocity"][0] > 0
        for _ in range(15):
            time.sleep(.05)
            at_wall = send("track 260 2 2")
        assert 257.5 < at_wall["position"][0] < 258 and at_wall["blocked"], at_wall
        stopped = send("stop")
        time.sleep(.08)
        assert send("view")["position"] == stopped["position"]
        send("jump")
        time.sleep(.1)
        jumped = send("view")
        assert jumped["position"][2] > 2 and jumped["grounded"] is False
        assert send("leave")["participant"] is False
        assert send("quit")["participant"] is False

    with session() as send:
        send("enter")
        assert send("quit")["participant"] is False
    with session(eof=True) as send:
        send("enter")
    with session(code=1) as send:
        send("enter")
        with closing(sqlite3.connect(accounts)) as db, db:
            db.execute("DELETE FROM tokens WHERE account=1")
        send("view", "rejected")

    for path in root.iterdir():
        if path.is_file():
            check_private(path.read_bytes())


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        test(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(folder))
