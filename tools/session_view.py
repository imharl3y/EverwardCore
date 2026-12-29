"""Owner view for an isolated, single-player EverwardCore preview.

The selected profile supplies static item handles, loadouts and trade skills.
Only the native session supplies the tick, bodies, vitals and active population.
No Runtime, simulation step, character save or additional database is needed.
"""
from dataclasses import asdict
import math

from server.local_combat import Vitals
from server.local_gear import in_hand
from server.local_items import worn
from server.local_population import HZ, Mob, vector
from server.local_projection import _equipment
from server.local_space import Position


def _count(value, minimum=0):
    if type(value) is not int or value < minimum:
        raise ValueError("Invalid native counter")
    return value


def _number(value):
    if type(value) not in (int, float) or not math.isfinite(value):
        raise ValueError("Invalid native measurement")
    return value


def _position(values):
    if not isinstance(values, list) or len(values) != 3:
        raise ValueError("Expected a native three-component vector")
    return Position(*values)


def _health(row, civilian=False):
    current, maximum = _number(row["health"]), _number(row["maximum"])
    if not 0 <= current <= maximum or (maximum == 0) != civilian:
        raise ValueError("Invalid native health")
    return current, maximum


def _mob(row, player, character_id):
    key = _count(row["id"], 1)
    base, mode = row["base"], row["mode"]
    if not isinstance(base, str) or not base or not isinstance(mode, str) or not mode:
        raise ValueError("Missing native spawn identity or mode")
    civilian = mode == "civilian"
    level = _count(row["level"])
    if (level == 0) != civilian:
        raise ValueError("Invalid native spawn level")
    health, maximum = _health(row, civilian)
    # Native entity IDs and scratch profile IDs need not share a namespace.
    target = row.get("target")
    if target is not None and _count(target, 1) != player:
        raise ValueError("Unexpected target in single-player preview")
    p = _position(row["position"])
    home = _position(row["home"]) if "home" in row else p
    # The native preview exposes the authored base and key, but no display
    # metadata or AI route. Do not start a second population to fill them in.
    # Noncombatants use null vitals in local_population; native uses zeros.
    if civilian:
        level = health = maximum = None
    source = dict(kind="npc" if civilian else "creature", archetype=base, name=base,
                  level=level, hostile=False, behavior="stand" if civilian else "",
                  damage=None if civilian else 0, health=maximum)
    mob = Mob(key, source, home, p, (), mode=mode,
              target=character_id if target is not None else None,
              cooldown=_count(row.get("cooldown", 0)), respawn=_count(row.get("respawn", 0)))
    mob.hp = health
    return dict(mob.snapshot(), yaw=_number(row["yaw"]), velocity=vector(mob.velocity),
                blocked=mob.blocked, route=[])


def project(world, character, state) -> dict:
    """Return a detached local_view/local_projection snapshot for the selected owner."""
    if (state.get("event") != "state" or state.get("participant", True) is not True
            or not character.uuid or state.get("uuid") != character.uuid
            or state.get("name") != character.name):
        raise ValueError("Native session does not match the selected profile")
    player = _count(state["id"], 1)
    tick = _count(state["tick"])
    position = _position(state["position"])
    velocity = _position(state["velocity"])
    if type(state["grounded"]) is not bool:
        raise ValueError("Invalid native ground contact")
    health, maximum = _health(state)
    vitals = Vitals(health, respawn_tick=_count(state["respawn"]))
    vitals.validate()
    mana = _number(state["mana"])
    if not 0 <= mana <= 100:
        raise ValueError("Invalid native mana")
    mobs = [_mob(row, player, character.id) for row in state["mobs"]]
    if len({mob["id"] for mob in mobs}) != len(mobs):
        raise ValueError("Duplicate native spawn")

    inventory, loadouts = _equipment(character)
    progress = character.tradeskills.state_doc()["progress"]
    skills = [dict(id=int(key), rank=rank, points=points)
              for key, (rank, points) in sorted(progress.items(), key=lambda pair: int(pair[0]))]
    combat = dict(**asdict(vitals), alive=health > 0, max_health=maximum,
                  level=_count(state["level"], 1), tick=tick, position=vector(position),
                  weapon_slot=in_hand(worn(character)), target=None, orders=[],
                  mana=dict(cur=mana, max=100, wait=0, rate=2 / HZ))
    return dict(world_id=world.id, character_id=character.id, character=character.name,
                tick=tick, position=vector(position), route=[], players=[],
                motion=dict(velocity=vector(velocity), grounded=state["grounded"], water="dry"),
                combat=combat, mobs=mobs, gathering=None, drops=[], resources=[],
                inventory=inventory, coins=inventory["currency"], loadouts=loadouts,
                tradeskills=skills)
