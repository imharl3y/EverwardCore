"""Compile committed, single-target strikes from local ability programs.

Pass a new ability-rules.sqlite beside combat.json. Times are 30 Hz ticks
relative to the press (or the confirmed cast for a targeted ability).
No player, save, login or traffic data is used.
"""
import argparse
from contextlib import closing
import json
from pathlib import Path
import sqlite3


def ticks(seconds):
    return round(float(seconds or 0) * 30)


def extent(shape, melee):
    """Farthest centre on the line of aim, using the combat table for weapon blows."""
    ahead = shape.get("ahead", 0)
    match shape["kind"]:
        case "weapon":
            return melee
        case "sphere":
            return ahead + shape["r"]
        case "box":
            return ahead + shape["len"] / 2
        case "capsule":
            return ahead + shape["len"] / 2 + shape["r"]
        case _:
            raise ValueError("Unknown hit shape")


def events(program, melee):
    """Direct weapon contacts, single projectiles and their immediate impacts.

    No automatic follow-ups, extra pellet hits, channel ticks, traps or
    persistent ground effects. A targeted cast is already confirmed.
    """
    phase = "cast" if program["input"] == "confirm" else "press"
    for event in program["phases"][phase]:
        if event.get("if") or event.get("targets") in ("friend", "group"):
            continue
        delay = ticks(event["t"])
        if event["do"] == "hit":
            shapes = [event["shape"], *event.get("more", [])]
            yield event, delay, max(extent(shape, melee) for shape in shapes), 0
        elif event["do"] == "shot" and not event.get("pellets"):
            reach, speed = event["range"], event["speed"]
            yield event, delay, reach, speed
            for hit in event.get("on_impact", []):
                if hit["do"] == "hit":
                    yield hit, delay + ticks(hit["t"]), reach, speed
        elif event["do"] == "area" and event["at"] in ("caster", "aim"):
            # Check only the selected target. Multi-tick areas need a world
            # volume and cannot be converted into guaranteed repeated hits.
            contacts = [hit for hit in event["events"] if hit["do"] == "hit"]
            if len(contacts) == 1:
                hit = contacts[0]
                reach = event["reach"] if event["at"] == "aim" else extent(hit["shape"], melee)
                yield hit, delay + ticks(hit["t"]), reach, 0


def strikes(program, rows, melee):
    seen = set()
    for event, delay, reach, speed in events(program, melee):
        once = event.get("once")
        if event.get("if") or event.get("watch") or (once and once in seen):
            continue
        row = rows[event["row"].lower()]
        coefficient = float(f"{row['coef']:.7g}")
        if coefficient <= 0:
            continue
        threshold, bonus = 0, 1
        for scale in event.get("scale", []):
            # The combat service accepts only hostile enemies as targets.
            if scale.get("if", "always") in ("always", "target_hostile"):
                coefficient *= scale["x"]
            elif scale["if"] == "target_health_below":
                threshold, bonus = scale["v"], scale["x"]
            else:
                raise ValueError("Unsupported damage condition")
        seen.add(once)
        yield delay, coefficient, row["type"], reach, speed, threshold, bonus


def compile_rules(data):
    def load(stem):
        return json.loads((data / "local" / "geometry" / f"{stem}.json").read_text(encoding="utf-8"))

    base, options, daggers = map(load, ("abilities", "ability-options", "ability-daggers"))
    if base["format"] != 1 or any(p["version"] != 1 or p["base"] != base["id"] for p in (options, daggers)):
        raise ValueError("Ability programs are from different builds or unsupported formats")
    melee = load("combat")["reach"]
    rows = base["rows"] | options["rows"] | daggers["rows"]
    programs = base["abilities"] | daggers["abilities"]
    with closing(sqlite3.connect((data / "nw.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
        cooldowns = {name.lower(): ticks(seconds) for name, seconds in db.execute(
            'SELECT AbilityID, Time FROM "sharedassets/springboardentitites/datatables/javelindata_cooldowns_player"'
        ) if name}

    casts, hits = [], []
    for name, original in sorted(programs.items()):
        if not original["startable"] or original["pending"] or original["needs"] not in ([], ["shield"]):
            continue
        shield = int("shield" in original["needs"])
        variants = options["abilities"].get(name, {"": {}})
        for keys in ["", *sorted(k for k in variants if k)]:
            program = original | variants[""] | variants[keys]
            cooldown = program["cooldown"]
            direct = (program["input"] in ("press", "confirm", "mode") and
                      cooldown["starts"] in ("startup", "phase:cast"))
            contacts = list(strikes(program, rows, melee)) if direct else []
            if not contacts:
                if not keys:
                    break  # No committed direct attack for this ability.
                # Block this variant explicitly instead of silently falling
                # back to a base attack when the upgrade changes its input.
                casts.append((name, keys, 0, 0, shield))
                continue
            cost = sum(m["cost"] for m in program["mana"] if m.get("phase", "press") in ("press", "cast"))
            if cost != int(cost) or cooldowns[name] <= 0:
                raise ValueError(f"Unsupported resource rules for {name}")
            casts.append((name, keys, cooldowns[name] + ticks(cooldown["from"]), int(cost), shield))
            hits.extend((name, keys, *hit) for hit in contacts)
    if not hits:
        raise ValueError("No direct strikes available")
    return casts, hits


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    dest = parser.parse_args().destination
    if dest.name != "ability-rules.sqlite":
        parser.error("Expected a destination named ability-rules.sqlite")
    casts, hits = compile_rules(Path(__file__).resolve().parents[2] / "data")
    dest.touch(exist_ok=False)
    try:
        with closing(sqlite3.connect(dest)) as db, db:
            db.execute("CREATE TABLE casts(name TEXT, upgrades TEXT, cooldown INTEGER, mana INTEGER, shield INTEGER,"
                       " PRIMARY KEY(name, upgrades))")
            db.execute("CREATE TABLE strikes(name TEXT, upgrades TEXT, delay INTEGER, coefficient REAL,"
                       " element TEXT, reach REAL, speed REAL, threshold REAL, bonus REAL)")
            db.executemany("INSERT INTO casts VALUES(?,?,?,?,?)", casts)
            db.executemany("INSERT INTO strikes VALUES(?,?,?,?,?,?,?,?,?)", hits)
    except BaseException:
        dest.unlink(missing_ok=True)
        raise
    plans = sum(row[2] > 0 for row in casts)
    print(f"Wrote {len({row[0] for row in casts})} direct attacks, {plans} plans, {len(hits)} strikes")


if __name__ == "__main__":
    main()
