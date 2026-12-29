"""Optional application integration test. Run from a checkout nested in the local host."""
from contextlib import closing
import json
import os
from pathlib import Path
import secrets
import sqlite3
import subprocess
import sys
import tempfile
import time
from unittest.mock import patch

CORE = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(CORE / "tools"), str(CORE / "tests")]
import journal
import physics
from client_world import Accounts, configuration, preview, saved_world
from server.local_world import LocalWorld
from server.world.runtime_link import RuntimeLink
from server.world.standalone import StandaloneBridge, standalone_characters
from server.game_access import LEASE_ENV


def test(exe, root, legacy, mysql=False):
    journal.fixtures(root)
    physics.fixtures(root)
    levels = root / "levels.json"
    data = json.loads(levels.read_text(encoding="utf8"))
    data.update(events={}, ranks={})
    levels.write_text(json.dumps(data), encoding="utf8")
    source = root / "original.sqlite"
    config = root / "preview.local.conf"
    config.write_text("backend=sqlite\ndatabase=world.sqlite\naccounts=accounts.sqlite\nlevels=levels.json\n"
                      "equipment=equipment.json\ncombat=.\npopulation=on\ntrades=on\nquests=on\n"
                      "terrain=map.terrain\nscene=geometry.sqlite\n", encoding="utf8")
    accounts = Accounts(source)
    pw = secrets.token_urlsafe(24)
    accounts.provision_local("PreviewHost", pw)
    _, token = accounts.login("PreviewHost", pw)
    owner, lease = accounts.owner_of(token), accounts.acquire(token)
    with LocalWorld(source, initialize="Private Preview") as world:
        char = world.create(owner, "Traveler")
        cid = char.id
        wid = world.id
    subprocess.run([exe, "--config", config, "--sql", CORE / "sql", "--create", "Traveler", "254", "2", "2"],
                   cwd=root, input=(token + "\n").encode(), check=True, timeout=30)
    settings = configuration(config)
    # Two fresh fixtures, one identity. No existing accounts or saves used.
    with closing(sqlite3.connect(settings["database"])) as db, db:
        db.execute("UPDATE everward_characters SET character_uuid=? WHERE entity_id=?", (char.uuid, cid))
    before = {p: p.read_bytes() for p in (source, settings["database"])}
    with patch.dict("os.environ", {LEASE_ENV: lease}), preview(
            exe, settings, source, token, char.name, legacy=legacy) as (queue, service):
        assert queue != source and queue.parent == root
        world_id, rows = standalone_characters(queue, owner, with_creation=True, with_company=True)
        assert world_id == wid and rows[0]["uuid"] == char.uuid
        doc = dict(world_id=wid, character_id=cid)
        bridge = StandaloneBridge(queue, owner, doc, print)

        def until(condition):
            end = time.monotonic() + 8
            while not condition():
                assert time.monotonic() < end, bridge.error or "application bridge timed out"
                assert not bridge.error, bridge.error
                if legacy:
                    service.poll()
                else:
                    service.check()
                    time.sleep(.005)

        bridge.begin()
        try:
            until(bridge.entered)
            assert tuple(bridge.position) == (254, 2, 2)
            assert bridge.view["character"] == char.name
            assert bridge.view["combat"]["health"] > 0
            assert bridge.view["progress"]["level"] == 0 and bridge.view["combat"]["level"] == 1
            if not legacy:
                for fresh in (True, False):
                    reply = bridge.order("discover", dict(ref="a"*32, other="b"*32, territory=44, value=0))
                    until(lambda: bool(reply))
                    assert reply[0]["new"] is fresh
            initial = bridge.view["tick"]
            bridge.report((255, 2, 2))
            until(lambda: bridge.position[0] > 254.5)
            assert bridge.view["tick"] > initial and bridge.tracks > 0
        finally:
            bridge.close(wait=0)
            until(lambda: not bridge.running)
        if legacy:
            assert not service.activation
    assert service.moves and service.views >= 2
    if not legacy:
        if mysql:
            # The opt-in integration suite requires an empty disposable schema.
            conn = {k:os.environ["EVERWARD_MYSQL_"+k.upper()]
                    for k in ("host","port","user","password","database")}
            conn["port"] = int(conn["port"])
            assert conn["database"].startswith("check_"), "Use a dedicated check_ database"
            (root/"mysql").mkdir()
            (root/"mysql/connection.local.json").write_text(json.dumps(conn), encoding="utf8")
            seed = settings["database"]
            config.write_text(config.read_text(encoding="utf8").replace(
                "backend=sqlite\ndatabase=world.sqlite", "backend=mysql"), encoding="utf8")
            settings = configuration(config)
            for op in (["--migrate"], ["--seed-sqlite",seed]):
                subprocess.run([exe,"--config",config,"--sql",CORE/"sql",*op], check=True, timeout=30)
        args = [sys.executable, "-I", "-B", CORE/"tools/client_world.py", "--launcher", "--check",
                "--config", config, "--profile-source", source, "--executable", exe]
        for login, name, ok in ((token, "", True), (token, "Unknown", False), ("invalid", "", False)):
            env = {k:v for k,v in os.environ.items() if not k.startswith("EVERWARD_MYSQL_")}
            check = subprocess.run(args, env=dict(env, NW_LOGIN_TOKEN=login, EVERWARD_CHARACTER=name),
                                   capture_output=True, text=True, timeout=15)
            assert (check.returncode == 0) == ok, check.returncode
            assert token not in check.stdout+check.stderr
            if mysql:
                assert conn["password"] not in check.stdout+check.stderr
        assert accounts.owner_of(token)==owner
        def session():
            return saved_world(exe, settings, source, token, "")
        discovery = dict(ref="a"*32, other="b"*32, territory=44, value=0)
        with session() as (q, service), RuntimeLink(q, owner, lease=lease) as link:
            try:
                with session():
                    raise AssertionError("second writer accepted")
            except RuntimeError as exc:
                assert "lock" in str(exc)
            link.enter(cid)
            link.send_and_poll("track", [255,2,2])
            time.sleep(.25)
            assert link.send_and_poll("discover", discovery)["result"]["new"]
            tick = link.state["tick"]
        assert service.saved
        # Disconnect without a leave. MySQL commits at the authenticated
        # leave itself, whereas SQLite publishes after the host closes.
        try:
            with session() as (q, service):
                raise InterruptedError("synthetic failure")
        except InterruptedError:
            pass
        with session() as (q, service), RuntimeLink(q, owner, lease=lease) as link:
            restored = link.enter(cid)
            assert restored["tick"]>=tick and restored["position"]==[255,2,2]
            assert not link.send_and_poll("discover", discovery)["result"]["new"]
        assert service.saved
        print("Launcher identity, writer lock, restart, interrupted save and discovery persistence passed")
    accounts.release(lease)
    accounts.logout(token)
    assert not list(root.glob("everward-*"))
    assert all(path.read_bytes() == previous for path, previous in before.items())
    print("Standalone gateway, authenticated native movement, leave and save isolation passed")


if __name__ == "__main__":
    for legacy in (False, True):
        with tempfile.TemporaryDirectory() as tmp:
            test(Path(sys.argv[1]).resolve(), Path(tmp), legacy, sys.argv[2:]==["--mysql"])
