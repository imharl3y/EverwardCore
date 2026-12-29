"""Run the local C++ world from a signed-in launcher or an interactive terminal."""
import argparse
from contextlib import closing, contextmanager
import getpass
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import warnings

CORE = Path(__file__).resolve().parents[1]
HOST = CORE.parent
sys.path[:0] = [str(CORE / "tools"), str(HOST)]

from server.accounts import Accounts, Refused
from native_gateway import Gateway, gateway


def configuration(path):
    settings = {}
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        key, value = (part.strip() for part in line.split("=", 1))
        if key in settings or key not in {"backend", "database", "terrain", "scene", "accounts", "equipment",
                                          "levels", "combat", "population", "trades", "quests", "log"}:
            raise ValueError("Unexpected or duplicate setting")
        if key in {"database", "terrain", "scene", "accounts", "equipment", "levels", "combat"}:
            value = (path.parent / value).resolve(strict=True)
        if key != "log":
            settings[key] = value
    if (settings.get("backend") not in ("sqlite", "mysql") or settings.get("quests") != "on"
            or ("database" in settings) != (settings.get("backend") == "sqlite")
            or "accounts" not in settings or "terrain" not in settings
            or settings["accounts"].name != "accounts.sqlite"):
        raise ValueError("Expected a Phase 9 world config with terrain and local accounts")
    return settings


def copy_database(source, dest):
    with closing(sqlite3.connect(source.resolve().as_uri() + "?mode=ro", uri=True)) as db:
        with closing(sqlite3.connect(dest)) as out:
            db.backup(out)


def mysql_environment(directory):
    # These values are passed exclusively to the native child. The client
    # host, launcher and game never need the database password.
    values = json.loads((directory / "connection.local.json").read_text(encoding="utf-8-sig"))
    if (not isinstance(values, dict) or set(values) != {"host","port","database","user","password"}
            or values["host"] != "127.0.0.1" or type(values["port"]) is not int or not 0 < values["port"] <= 65535
            or not all(isinstance(values[k],str) and values[k] for k in ("user","password","database"))):
        raise ValueError("Invalid local MySQL configuration")
    env = {"EVERWARD_MYSQL_"+key.upper():str(value) for key,value in values.items()}
    if (directory/"domains.enabled").is_file():
        env["EVERWARD_MYSQL_SPLIT"] = "1"
    return env


def publish_profile(source, queue, cid, destination):
    # Keep the import as the display source. Carry forward only the selected
    # native profile documents. Never copy the live request/lease tables.
    copy_database(source, destination)
    with closing(sqlite3.connect(queue.as_uri()+"?mode=ro", uri=True)) as current:
        documents = current.execute(
            "SELECT system,data,updated_at FROM character_state WHERE character_id=? "
            "AND system IN ('preferences','territories','home','lore')", (cid,)).fetchall()
    with closing(sqlite3.connect(destination)) as out, out:
        out.execute("PRAGMA foreign_keys=ON")
        out.executemany("INSERT INTO character_state(character_id,system,data,updated_at) VALUES(?,?,?,?) "
                        "ON CONFLICT(character_id,system) DO UPDATE SET data=excluded.data,updated_at=excluded.updated_at",
                        [(cid, *row) for row in documents])
        out.execute("UPDATE characters SET updated_at=CURRENT_TIMESTAMP WHERE id=?", (cid,))


@contextmanager
def saved_world(executable, settings, profile, token, name):
    # A held write transaction serializes launches, including different
    # accounts. Switch both files together after an authenticated clean leave.
    mysql = settings["backend"] == "mysql"
    root = profile.parent / "mysql" if mysql else settings["database"].parent / "client-world"
    credentials = mysql_environment(root) if mysql else None
    root.mkdir(exist_ok=True)
    with closing(sqlite3.connect(root / "index.sqlite", timeout=0)) as index, index:
        try:
            index.execute("BEGIN IMMEDIATE")
        except sqlite3.OperationalError as exc:
            raise RuntimeError("Could not lock the C++ world. Check for another session.") from exc
        index.execute("CREATE TABLE IF NOT EXISTS active(id INTEGER PRIMARY KEY CHECK(id=1), "
                      "slot INTEGER NOT NULL CHECK(slot IN (0,1)))")
        current = index.execute("SELECT slot FROM active WHERE id=1").fetchone()
        if current:
            slot, = current
            if not mysql:
                settings = dict(settings, database=root / f"world-{slot}.sqlite")
            profile = root / f"profile-{slot}.sqlite"
        dest = 1-current[0] if current else 0
        with scratch(settings, profile) as (config, db, queue):
            owner = Accounts(queue).owner_of(token)
            if not owner:
                raise ValueError("Login required")
            identity = match(db, owner, name) if not mysql else match(queue, owner, name, display=True)
            command = [executable, "--config", config, "--sql", CORE / "sql"]
            with gateway(command, queue, identity, token, persistent=True, database_env=credentials) as service:
                yield queue, service
            if not service.views:
                return
            if not service.saved or Accounts(queue).owner_of(token) != owner:
                raise RuntimeError("No safe world checkpoint confirmed. Check the session log.")
            if not mysql:
                copy_database(db, root / f"world-{dest}.sqlite")
            publish_profile(profile, queue, identity.id, root / f"profile-{dest}.sqlite")
            index.execute("INSERT OR REPLACE INTO active VALUES(1,?)", (dest,))
    print("EverwardCore world saved.", flush=True)


@contextmanager
def scratch(settings, profile):
    # GameAccess locates accounts.sqlite next to the local world. Only a fresh,
    # private queue lives there. Never point the native server at the live save.
    with tempfile.TemporaryDirectory(prefix="everward-") as tmp:
        path = Path(tmp)
        db = None
        if settings["backend"] == "sqlite":
            db = path / "preview.sqlite"
            copy_database(settings["database"], db)
            settings = dict(settings, database=db)
        config = path / "preview.conf"
        config.write_text("".join(f"{key}={value}\n" for key, value in settings.items()),
                          encoding="utf-8")
        fd, filename = tempfile.mkstemp(dir=settings["accounts"].parent, prefix="everward-", suffix=".sqlite")
        os.close(fd)
        queue = Path(filename)
        try:
            copy_database(profile, queue)
            with closing(sqlite3.connect(queue)) as local, local:
                for table in ("local_actor_requests", "local_collision_requests", "local_profile_requests"):
                    if local.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name=?", (table,)).fetchone():
                        local.execute(f"DELETE FROM {table}")
            yield config, db, queue
        finally:
            for suffix in ("", "-wal", "-shm", "-journal"):
                Path(filename + suffix).unlink(missing_ok=True)


def match(db, owner, name, *, display=False):
    # In MySQL mode this is a candidate only. The C++ server verifies the
    # authenticated account binding, UUID and name against the loaded world.
    query = ("SELECT id,uuid,name FROM characters WHERE source IS NULL AND deleted_at IS NULL AND owner=?"
             if display else "SELECT id, character_uuid, name FROM everward_characters "
             "JOIN everward_entities ON id=entity_id WHERE owner_key=?")
    with closing(sqlite3.connect(db.as_uri() + "?mode=ro", uri=True)) as native:
        rows = native.execute(query+" AND (?='' OR name=? COLLATE NOCASE) ORDER BY id LIMIT ?",
                              (owner, name, name, 2 if name else 1)).fetchall()
    if len(rows) != 1:
        raise ValueError("Character unavailable for this account in the native world")
    cid, uid, canonical = rows[0]
    return SimpleNamespace(id=cid, uuid=uid, name=canonical)


@contextmanager
def preview(executable, settings, profile, token, name, *, legacy=False):
    with scratch(settings, profile) as (config, db, queue):
        owner = Accounts(queue).owner_of(token)
        if not owner:
            raise ValueError("Login required")
        identity = match(db, owner, name)
        command = [executable, "--config", config, "--sql", CORE / "sql"]
        if not legacy:
            with gateway(command, queue, identity, token) as service:
                yield queue, service
            return
        with legacy_service(command, queue, identity, token, owner, settings) as service:
            yield queue, service


@contextmanager
def legacy_service(command, queue, identity, token, owner, settings):
    from server.local_service import _service_note
    from server.local_world import LocalWorld
    with LocalWorld(queue) as world:
        character = world.select(owner, identity.id)
        if character is None or (character.uuid, character.name) != (identity.uuid, identity.name):
            raise ValueError("Profile source does not match this character's original import")
        from session_service import Service, native_session
        from server.local_levels import Levels
        rules = Levels(json.loads(settings["levels"].read_text(encoding="utf-8")))
        progress = rules.view(character)
        reach = json.loads((settings["combat"] / "combat.json").read_text(encoding="utf-8"))["reach"]
        with native_session(command, token, character) as (request, ready):
            if progress["level"] + 1 != ready["level"]:
                raise ValueError("Character level differs from the original import")
            service = Service(world, owner, character, request, progress, reach)
            print(f"EverwardCore ready for {ready['name']} at tick {ready['tick']}. Waiting for entry.", flush=True)
            with _service_note(queue, world.id):
                yield service


def run_gateway(queue, service, token):
    # The host's standalone startup owns the game lease, heartbeat and shutdown.
    # It receives the normal application login, never the password.
    command = [sys.executable, "-B", "-u", HOST / "tools/run_client.py",
               "--standalone", queue, "--profile", str(service.character.id)]
    env = dict(os.environ, NW_LOGIN_TOKEN=token)
    env.pop("NW_GAME_LEASE", None)
    with subprocess.Popen(command, cwd=HOST, env=env) as gateway:
        try:
            if isinstance(service, Gateway):
                while gateway.poll() is None:
                    service.check()
                    try:
                        gateway.wait(timeout=.5)
                    except subprocess.TimeoutExpired:
                        pass
                service.finish()
            else:
                while gateway.poll() is None:
                    service.poll()
        finally:
            if gateway.poll() is None:
                print("World stopped. Close the test client to finish launcher cleanup.", flush=True)
        if gateway.returncode:
            raise RuntimeError(f"Client host failed with exit code {gateway.returncode}")
        if not service.views:
            raise RuntimeError("Client exited before receiving a native world view")
        print(f"Session complete. Native views {service.views}, movement requests {service.moves}.")
        return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path)
    parser.add_argument("--profile-source", type=Path, default=CORE / "var/client-profile.sqlite")
    parser.add_argument("--executable", type=Path, default=CORE / "build-win/Release/worldserver.exe")
    parser.add_argument("--character")
    parser.add_argument("--launcher", action="store_true", help="use the desktop launcher's existing login")
    parser.add_argument("--preview", action="store_true", help="discard all world changes on exit")
    parser.add_argument("--legacy-bridge", action="store_true", help="use the previous Python queue adapter")
    parser.add_argument("--check", action="store_true", help="verify the signed-in native session without opening a game")
    args = parser.parse_args()
    temporary = args.preview or args.legacy_bridge
    mysql_config = CORE / "configs/mysql.local.conf"
    default = mysql_config if mysql_config.is_file() and not temporary else CORE / "configs/phase9.local.conf"
    settings = configuration((args.config or default).resolve(strict=True))
    if temporary and settings["backend"] != "sqlite":
        parser.error("Disposable sessions require a SQLite seed")
    profile = args.profile_source.resolve(strict=True)
    executable = args.executable.resolve(strict=True)
    if not (HOST / "tools/run_client.py").is_file():
        raise ValueError("This entry point requires the local launcher checkout")
    if args.launcher and (args.legacy_bridge or args.preview):
        parser.error("Desktop launch requires the native saved world")
    auth_dir = profile.parent / "mysql"
    if settings["backend"] == "mysql" and (auth_dir/"domains.enabled").is_file():
        os.environ["EVERWARD_AUTH_DIRECTORY"] = str(auth_dir)
    else:
        os.environ.pop("EVERWARD_AUTH_DIRECTORY", None)
    accounts = Accounts(settings["accounts"])
    print("EverwardCore | " + ("Temporary session" if temporary else "Local C++ world via "+settings["backend"]))
    if args.launcher:
        name = (args.character or os.environ.pop("EVERWARD_CHARACTER", "")).strip()
        token = os.environ.pop("NW_LOGIN_TOKEN", "")
        if not token or not accounts.owner_of(token):
            raise ValueError("Sign in again through the launcher")
    else:
        if not sys.stdin.isatty():
            raise ValueError("Sign in from an interactive terminal")
        name = args.character or input("Character name: ").strip()
        login = input("Launcher account: ").strip()
        with warnings.catch_warnings():
            warnings.simplefilter("error", getpass.GetPassWarning)
            _, token = accounts.login(login, getpass.getpass("Password: "))
    try:
        session = (preview(executable, settings, profile, token, name, legacy=args.legacy_bridge) if temporary
                   else saved_world(executable, settings, profile, token, name))
        with session as (queue, service):
            if args.check:
                print("Native authorization and profile match passed. No client started.")
                return 0
            return run_gateway(queue, service, token)
    finally:
        if not args.launcher:
            accounts.logout(token)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError, RuntimeError, sqlite3.Error, Refused, getpass.GetPassWarning) as exc:
        sys.exit(f"EverwardCore stopped: {exc}")
