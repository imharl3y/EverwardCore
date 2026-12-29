"""Serve the existing local RuntimeLink request queue from a private C++ process."""
from contextlib import contextmanager
import json
import math
import os
import queue
import subprocess
import threading
import time
import uuid

from server.local_dynamics import pending
from server.local_exchange import validate
from server.local_world import pending_profile_requests
from session_view import project


class Refusal(ValueError):
    pass


@contextmanager
def native_session(command, token, character):
    """A pipe is private to one child. Never put the login token in its argv or logs."""
    env = {k: v for k, v in os.environ.items() if k not in ("NW_LOGIN_TOKEN", "NW_GAME_LEASE")}
    with subprocess.Popen([*command, "--session", str(character.id)], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, env=env) as proc:
        lines = queue.Queue()

        def read():
            try:
                for line in proc.stdout:
                    lines.put(line)
            finally:
                lines.put(None)

        reader = threading.Thread(target=read, daemon=True)
        reader.start()
        tick = -1

        def request(line, *, greeting=False):
            nonlocal tick
            proc.stdin.write(line.encode("ascii") + b"\n")
            proc.stdin.flush()
            try:
                data = lines.get(timeout=90 if greeting else 10)
            except queue.Empty:
                raise RuntimeError("Native world did not respond") from None
            if not data:
                raise RuntimeError("Native world exited")
            result = json.loads(data)
            if result.get("event") == "rejected" and not greeting:
                raise Refusal("Native world declined this request")
            if (result.get("event") != ("ready" if greeting else "state")
                    or result["id"] != character.id or result["uuid"] != character.uuid
                    or result["name"] != character.name or result["tick"] < tick):
                raise RuntimeError("Check native authorization, configuration and matching profile")
            tick = result["tick"]
            return result

        try:
            ready = request(token, greeting=True)
            yield request, ready
        finally:
            try:
                proc.stdin.close()  # EOF discards all simulation changes
                proc.wait(timeout=5)
            except (OSError, subprocess.TimeoutExpired):
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
            reader.join(timeout=2)


class Service:
    def __init__(self, world, owner, character, request, progress, reach):
        if not world.accounts or not owner:
            raise ValueError("Protected world required")
        self.world, self.owner, self.character = world, owner, character
        self.request = request
        self.progress, self.reach = progress, reach
        self.lease = self.activation = None
        self.last_step = self.last_check = 0
        self.views = self.moves = 0
        self.edge_held = False

    def step(self, command):
        state = self.request(command)
        self.last_step = time.monotonic()
        if state["participant"] != (command != "leave"):
            raise RuntimeError("Native participation mismatch")
        if state.get("edgeHeld") and not self.edge_held:
            print(f"Stopped at unsupported edge {state['position']} on tick {state['tick']}.", flush=True)
        self.edge_held = bool(state.get("edgeHeld"))
        return state

    def exchange(self, action, value):
        if action in ("track", "walk"):
            if (not isinstance(value, list) or len(value) != 3 or
                    any(type(n) not in (float, int) or not math.isfinite(n) for n in value)):
                raise Refusal("Expected three finite coordinates")
            state = self.step("track " + " ".join(str(float(n)) for n in value))
            self.moves += 1
            return state, dict(position=state["position"])
        if action in ("stop", "jump") and value is None:
            return self.step(action), {"jumped" if action == "jump" else "stopped": True}
        raise Refusal("Action unavailable in native movement preview")

    def handle(self, kind, cid, payload):
        entering = kind == "link-enter"
        fields = {"link-enter": (), "link-leave": (), "view": ("from_tick",), "exchange": ("action", "value")}
        if cid != self.character.id or kind not in fields:
            raise Refusal("Invalid preview request")
        data = json.loads(payload)
        validate(self.world, data, entering=entering, extra=fields[kind])
        if (data["owner"] != self.owner or (self.lease and self.lease != data["lease"])
                or (not entering and (not self.activation or self.activation != data["activation_id"]))):
            raise Refusal("Invalid preview session")

        if kind == "exchange":
            state, result = self.exchange(data["action"], data["value"])
        elif kind == "view":
            start = data["from_tick"]
            if start is not None and (type(start) is not int or not 0 <= start < 2**63):
                raise Refusal("Invalid tick")
            state = self.step("view")
            view = project(self.world, self.character, state)
            view["progress"] = self.progress
            view["combat"]["reach"] = self.reach
            result = dict(kind="snapshot", data=view)
            self.views += 1
        else:
            company = self.world.social.company_view(self.character.uuid) if entering else None
            state = self.step("enter" if entering else "leave")
            status = ("active" if self.activation else "entered") if entering else "left"
            activation = self.activation or str(uuid.uuid4())
            self.activation = activation if entering else None
            self.lease = data["lease"] if entering else None
            result = dict(id=cid, name=self.character.name, world_id=self.world.id, state=status,
                          activation_id=activation, position=state["position"], company=company,
                          health=state["health"], respawn_tick=state["respawn"])
            print(f"EverwardCore {status} at tick {state['tick']} with {len(state['mobs'])} nearby actors. "
                  f"Views {self.views}, movement requests {self.moves}.", flush=True)
        if self.world.accounts.lease_owner(data["lease"]) != self.owner:
            raise RuntimeError("Game lease ended during request")
        return dict(action=kind, instance=cid, tick=state["tick"], result=result)

    def poll(self):
        store = self.world.store
        for key, action, owner, payload in pending_profile_requests(store.db):
            try:
                profile = json.loads(payload)
                if (action == "preference" and owner == self.owner and isinstance(profile, dict)
                        and profile.get("character") == self.character.id):
                    # The host validates the lease. Only the disposable copy can change.
                    self.world.answer_profile_request(key, action, owner, payload)
                    continue
            except (ValueError, TypeError, RecursionError):
                pass
            with store.atomic():
                store.db.execute("UPDATE local_profile_requests SET result=? WHERE id=? AND result IS NULL",
                                 (json.dumps(dict(error="Profile edits disabled in preview")), key))
        if pending(store.db):
            with store.atomic():
                for key, kind, cid, _ in pending(store.db):
                    row = store.db.execute("SELECT payload FROM local_actor_requests WHERE id=?", (key,)).fetchone()
                    try:
                        response = self.handle(kind, cid, row[0] if row else "")
                    except Refusal as exc:
                        response = dict(error=str(exc))
                    except (LookupError, ValueError, TypeError, OverflowError, RecursionError):
                        response = dict(error="Invalid or unauthorized preview request")
                    store.db.execute("UPDATE local_collision_requests SET result=? WHERE id=? AND expires>=?",
                                     (json.dumps(response, allow_nan=False), key, time.time()))
        now = time.monotonic()
        if self.activation and now - self.last_check >= .5:
            if self.world.accounts.lease_owner(self.lease) != self.owner:
                raise RuntimeError("Game lease expired")
            self.last_check = now
        if self.activation and now - self.last_step >= 1 / 30:
            self.step("view")
        time.sleep(.003)
