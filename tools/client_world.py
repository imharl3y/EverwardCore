"""Open a disposable local world for the existing standalone launcher."""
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
    if (settings.get("backend") != "sqlite" or settings.get("quests") != "on"
            or "accounts" not in settings or "database" not in settings or "terrain" not in settings
            or settings["accounts"].name != "accounts.sqlite"):
        raise ValueError("Expected a Phase 9 SQLite config with terrain and local accounts")
    return settings


def copy_database(source, dest):
    with closing(sqlite3.connect(source.resolve().as_uri() + "?mode=ro", uri=True)) as db:
        with closing(sqlite3.connect(dest)) as out:
            db.backup(out)


@contextmanager
def scratch(settings, profile):
    # GameAccess locates accounts.sqlite next to the local world. Only a fresh,
    # private queue lives there. Never point the native server at the live save.
    with tempfile.TemporaryDirectory(prefix="everward-") as tmp:
        path = Path(tmp)
        db = path / "preview.sqlite"
        copy_database(settings["database"], db)
        config = path / "preview.conf"
        config.write_text("".join(f"{key}={value}\n" for key, value in dict(settings, database=db).items()),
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


def match(db, owner, name):
    with closing(sqlite3.connect(db.as_uri() + "?mode=ro", uri=True)) as native:
        rows = native.execute("SELECT id, character_uuid, name FROM everward_characters "
                              "JOIN everward_entities ON id=entity_id WHERE owner_key=? AND name=? COLLATE NOCASE",
                              (owner, name)).fetchall()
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
                print("Preview ended. Close the test client to finish launcher cleanup.", flush=True)
        if gateway.returncode:
            return gateway.returncode
        if not service.views:
            raise RuntimeError("Client exited before receiving a native world view")
        print(f"Session complete. Native views {service.views}, movement requests {service.moves}.")
        return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, default=CORE / "configs/phase9.local.conf")
    parser.add_argument("--profile-source", type=Path, default=CORE / "var/client-profile.sqlite")
    parser.add_argument("--executable", type=Path, default=CORE / "build-win/Release/worldserver.exe")
    parser.add_argument("--character")
    parser.add_argument("--legacy-bridge", action="store_true", help="use the previous Python queue adapter")
    parser.add_argument("--check", action="store_true", help="verify the signed-in native session without opening a game")
    args = parser.parse_args()
    settings = configuration(args.config.resolve(strict=True))
    profile = args.profile_source.resolve(strict=True)
    executable = args.executable.resolve(strict=True)
    if not (HOST / "tools/run_client.py").is_file():
        raise ValueError("This entry point requires the local launcher checkout")
    if not sys.stdin.isatty():
        raise ValueError("Sign in from an interactive terminal")
    print("EverwardCore | Temporary movement preview. World changes are discarded on exit.")
    accounts = Accounts(settings["accounts"])
    name = args.character or input("Character name: ").strip()
    login = input("Launcher account: ").strip()
    with warnings.catch_warnings():
        warnings.simplefilter("error", getpass.GetPassWarning)
        _, token = accounts.login(login, getpass.getpass("Password: "))
    try:
        with preview(executable, settings, profile, token, name, legacy=args.legacy_bridge) as (queue, service):
            if args.check:
                print("Native authorization and profile match passed. No client started.")
                return 0
            return run_gateway(queue, service, token)
    finally:
        accounts.logout(token)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError, RuntimeError, sqlite3.Error, Refused, getpass.GetPassWarning) as exc:
        sys.exit(f"Preview stopped: {exc}")
