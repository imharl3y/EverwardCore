"""Compile local NPC placements and conversation conditions into a private, read-only catalog."""
import argparse
from collections import defaultdict
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import xml.etree.ElementTree as ET
import zlib

ROOT = Path(__file__).resolve().parents[2]


def crc(value):
    return zlib.crc32(value.lower().encode()) if value else 0


def territory(point, regions):
    x, y, z = (point[k] for k in "xyz")
    matches = []
    for region in regions:
        if not 0 <= z <= region["height"]:
            continue
        ring = region["vertices"]
        ax, ay = ring[-1]
        inside = False
        for bx, by in ring:
            if min(ax, bx) <= x <= max(ax, bx) and min(ay, by) <= y <= max(ay, by):
                if abs((bx-ax)*(y-ay)-(by-ay)*(x-ax)) < 1e-9:
                    inside = True
                    break
            if (ay > y) != (by > y) and x < (bx-ax)*(y-ay)/(by-ay) + ax:
                inside = not inside
            ax, ay = bx, by
        if inside:
            matches.append(region["id"])
    return matches[0] if len(matches) == 1 else 0


def strings(directory):
    localized = {}
    for path in sorted(directory.glob("*.loc.xml")):
        for row in ET.parse(path).iter("string"):
            text = "".join(row.itertext()).strip()
            if text and row.get("key"):
                localized.setdefault(row.get("key").lower(), text)

    def lookup(key):
        return localized.get(key.removeprefix("@").lower(), key)
    return lookup


def definitions(src):
    src.row_factory = sqlite3.Row
    names, states, topics, radii = defaultdict(list), {}, {}, {}
    for table, in src.execute("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name"):
        name = table.split("/")[-1]
        if not (name.endswith("_npcs") or name.startswith("npcdata_") or "conversation" in name):
            continue
        for row in src.execute('SELECT * FROM "' + table.replace('"', '""') + '"'):
            r = {k: v for k, v in dict(row).items() if v}
            if name == "javelindata_variations_npcs":
                if "InteractOverride_Radius" in r:
                    radii[r["VariantID"].lower()] = r["InteractOverride_Radius"]
            elif "ConversationStateId" in r:
                states[r["ConversationStateId"].lower()] = r
            elif "ConversationTopicId" in r:
                topics[r["ConversationTopicId"].lower()] = r
            elif "NPCId" in r and "ConversationStateId1" in r:
                names[r["NPCId"].lower()].append(r)
    return names, states, topics, radii


def supported(r):
    # No faction membership, cooldown service or generic progression test in
    # this runtime. A missing predicate must never become unconditional.
    return (r.get("RequiredFaction", "None") == "None" and
            r.get("RequiredFactionCooldown", "NotInCooldown") == "NotInCooldown" and
            not r.get("RequiredProgression") and not r.get("ProvidedTopics"))


def export(src, out):
    geo = ROOT / "data/local/geometry"
    placements = json.loads((geo / "npcs.json").read_text(encoding="utf8"))
    regions = json.loads((geo / "territories.json").read_text(encoding="utf8"))
    if placements["format"] != 1 or regions["format"] != 1:
        raise ValueError("Unsupported placement or territory format")
    lookup = strings(ROOT / "extracted/localization/en-us")
    names, states, topics, radii = definitions(src)
    out.executescript("""
        CREATE TABLE metadata(format INTEGER,population TEXT);
        CREATE TABLE speakers(spawn INTEGER PRIMARY KEY,npc TEXT,name TEXT,x REAL,y REAL,z REAL,territory INTEGER,reach REAL);
        CREATE TABLE states(id INTEGER PRIMARY KEY,npc TEXT,line TEXT,level INTEGER,achievement TEXT,completed INTEGER,
                            active INTEGER,task TEXT);
        CREATE TABLE topics(state INTEGER,topic TEXT,prompt TEXT,response TEXT,unlock TEXT,level INTEGER,achievement TEXT,
                            PRIMARY KEY(state,topic));
        CREATE TABLE offers(state INTEGER,quest INTEGER,PRIMARY KEY(state,quest));
    """)
    out.execute("INSERT INTO metadata VALUES(1,?)", (placements["population"],))
    placed = set()
    for p in placements["npcs"]:
        npc = p["npc"].lower()
        if p["active"] != 1 or len(names[npc]) != 1:
            continue
        # 12 m is the local server's conservative name lookup policy. Prefer
        # explicit radius overrides for variants that supply them.
        out.execute("INSERT INTO speakers VALUES(?,?,?,?,?,?,?,?)",
                    (p["id"], npc, lookup(p["name"]), p["x"], p["y"], p["z"],
                     territory(p, regions["regions"]), radii.get(p["variant"].lower(), 12)))
        placed.add(npc)
    seen = set()
    for npc in sorted(placed):
        for key, state in names[npc][0].items():
            if not key.startswith("ConversationStateId"):
                continue
            r = states.get(state.lower())
            if not r or not supported(r) or (npc, state.lower()) in seen:
                continue
            active = crc(r.get("RequiredActiveObjectiveId"))
            task = r.get("RequiredActiveTaskId", "").lower()
            if task and not active:
                continue
            seen.add((npc, state.lower()))
            sid = len(seen)
            out.execute("INSERT INTO states VALUES(?,?,?,?,?,?,?,?)",
                        (sid, npc, lookup(r["DefaultDialogue"]), int(r.get("RequiredLevel", 0)),
                         r.get("RequiredAchievement", "").lower(), crc(r.get("RequiredCompletedObjective")),
                         active, task))
            for field, value in r.items():
                if field.startswith("LinearObjectiveId"):
                    out.execute("INSERT OR IGNORE INTO offers VALUES(?,?)", (sid, crc(value)))
                if field.startswith("TopicId"):
                    tid = value.lower()
                    t = topics.get(tid)
                    if t and supported(t):
                        out.execute("INSERT INTO topics VALUES(?,?,?,?,?,?,?)",
                                    (sid, tid, lookup(t["PlayerPrompt"]), lookup(t["NPCResponse"]),
                                     t.get("AchievementUnlock", "").lower(), int(t.get("RequiredLevel", 0)),
                                     t.get("RequiredAchievement", "").lower()))
    if not seen:
        raise ValueError("Missing conversations")
    out.commit()
    for name in ("speakers", "states", "topics", "offers"):
        print(name, out.execute("SELECT count(*) FROM " + name).fetchone()[0])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    path = parser.parse_args().destination
    if path.name != "dialogue.sqlite":
        parser.error("Expected a new dialogue.sqlite")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.touch(exist_ok=False)
    try:
        with closing(sqlite3.connect((ROOT / "data/nw.sqlite").as_uri()+"?mode=ro", uri=True)) as src:
            with closing(sqlite3.connect(path)) as out:
                export(src, out)
    except BaseException:
        path.unlink(missing_ok=True)
        raise


if __name__ == "__main__":
    main()
