"""Stage private display metadata once and supervise the native queue owner."""
from contextlib import closing, contextmanager
import json
import os
from pathlib import Path
from queue import Empty, Queue
import subprocess
import threading
import time

from server.character_store import CharacterStore
from server.social import Social

# Version implemented in Gateway.cpp. Do not advertise features introduced
# by a newer host before the gateway understands them.
VERSION = 6


def stage(queue, character):
    with closing(CharacterStore(str(queue))) as store:
        social = Social(store, local_only=True)
        with closing(social.db):
            company = social.company_view(character.uuid)
        with store.atomic():
            return prepare_queue(store.db, character, company)


def prepare_queue(db, character, company):
    world_id, = db.execute("SELECT id FROM local_world WHERE singleton=1 AND format=1").fetchone()
    if world_id:
        db.execute("""CREATE TABLE IF NOT EXISTS local_collision_requests (
                    id TEXT PRIMARY KEY, action TEXT, instance INTEGER, ticks INTEGER, expires REAL, result TEXT)""")
        db.execute("""CREATE TABLE IF NOT EXISTS local_actor_requests(
                    id TEXT PRIMARY KEY REFERENCES local_collision_requests(id) ON DELETE CASCADE,
                    payload TEXT NOT NULL)""")
        db.execute("""CREATE TABLE IF NOT EXISTS local_profile_requests (
                    id TEXT PRIMARY KEY, action TEXT NOT NULL, owner TEXT NOT NULL, payload TEXT NOT NULL,
                    expires REAL NOT NULL, result TEXT)""")
        db.execute("""CREATE TABLE everward_preview(
                    version INTEGER, world_id TEXT, cid INTEGER, company TEXT)""")
        db.execute("INSERT INTO everward_preview VALUES(?,?,?,?)",
                   (VERSION, world_id, character.id, json.dumps(company, allow_nan=False)))
        return world_id
    raise ValueError("Missing preview world ID")


class Gateway:
    def __init__(self, process, character):
        self.process = process
        self.character = character
        self.views = self.moves = 0
        self.saved = False

    def check(self):
        if self.process.poll() is not None:
            raise RuntimeError("Native gateway stopped. Check the account lease and preview queue.")

    def finish(self):
        if self.process.stdin.closed:
            return
        self.process.stdin.close()
        if self.process.wait(timeout=8):
            raise RuntimeError("Native gateway closed unexpectedly")
        report = json.loads(self.process.stdout.readline())
        if report["event"] != "closed":
            raise RuntimeError("Native gateway did not confirm shutdown")
        self.views, self.moves = report["views"], report["moves"]
        self.saved = report.get("saved") is True


@contextmanager
def gateway(command, queue, character, token, *, persistent=False, database_env=None):
    world_id = stage(queue, character)
    env = {key: value for key, value in os.environ.items() if key not in {"NW_LOGIN_TOKEN", "NW_GAME_LEASE"}}
    if database_env:
        env.update(database_env)
    mode = "--gateway-save" if persistent else "--gateway"
    with subprocess.Popen([*command, mode, str(character.id), queue], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, env=env) as process:
        service = Gateway(process, character)
        replies = Queue()
        try:
            process.stdin.write(token.encode("ascii") + b"\n")
            process.stdin.flush()
            threading.Thread(target=lambda: replies.put(process.stdout.readline()), daemon=True).start()
            try:
                line = replies.get(timeout=90)
            except Empty:
                raise RuntimeError("Native gateway startup timed out") from None
            ready = json.loads(line) if line else {}
            if (ready.get("event") != "ready" or ready["participant"] or ready["id"] != character.id
                    or ready["uuid"] != character.uuid or ready["name"] != character.name):
                raise RuntimeError("Native gateway rejected the account, queue or profile")
            print(f"Native gateway ready at tick {ready['tick']}.", flush=True)
            note = Path(f"{queue}.service.json")
            note.write_text(json.dumps(dict(pid=process.pid, interface=VERSION, world_id=world_id,
                                            started=time.time())), encoding="utf-8")
            try:
                yield service
            finally:
                note.unlink(missing_ok=True)
            service.finish()
        finally:
            if process.poll() is None:
                try:
                    process.stdin.close()
                    process.wait(timeout=5)
                except (OSError, subprocess.TimeoutExpired):
                    process.kill()
                    process.wait()
