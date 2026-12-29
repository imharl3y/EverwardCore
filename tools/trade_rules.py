"""Export base skill thresholds, rank rewards and post-cap costs from local tables."""
import argparse
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import zlib


def key(s):
    return zlib.crc32(s.lower().encode("ascii"))


def export(destination):
    if destination.name != "trades.sqlite":
        raise ValueError("Expected a new trades.sqlite")
    data = Path(__file__).resolve().parents[2] / "data"
    folder = data / "local" / "geometry"
    craft = json.loads((folder / "crafting.json").read_text(encoding="utf8"))
    levels = json.loads((folder / "levels.json").read_text(encoding="utf8"))
    names = set(craft["skills"]) | set(levels["ranks"])
    skills, ranks = [], []
    with closing(sqlite3.connect((data / "nw.sqlite").as_uri()+"?mode=ro", uri=True)) as src:
        src.execute("PRAGMA trusted_schema=OFF")
        tables = {n.split("/")[-1]: n for n, in src.execute("SELECT name FROM sqlite_master WHERE type='table'")}
        def table(name):
            return '"' + tables['javelindata_' + name].replace('"', '""') + '"'
        costs = dict(src.execute("SELECT TradeSkillType, TradeSkillRewardXP FROM " + table("tradeskillpostcap")))
        for name, rt, base, expansion, post in src.execute(
                "SELECT CategoricalProgressionId, RankTableId, MaxLevel, Expansion01MaxLevel, PostSkillCapSkill FROM "
                + table("categoricalprogression")):
            if name not in names:
                continue
            cap = int(expansion or base)
            skills.append((key(name),name,cap,key(post),int(costs[post])))
            rows = dict((int(n),(cost,xp)) for n,cost,xp in src.execute(
                "SELECT Level, MaximumInfluence, XpReward FROM " + table("tradeskill"+rt.lower())))
            for n in range(cap):
                cost = int(rows[n][0])
                if cost <= 0:
                    raise ValueError("Invalid skill cost")
                ranks.append((key(name),n,cost,int(rows[n+1][1] or 0)))
    if len(skills) != len(names) or not ranks:
        raise ValueError("Incomplete trade skill tables")
    destination.touch(exist_ok=False)
    try:
        with closing(sqlite3.connect(destination)) as out, out:
            out.executescript("""
                CREATE TABLE skills(id INTEGER PRIMARY KEY,name TEXT,cap INTEGER,post INTEGER,cost INTEGER);
                CREATE TABLE ranks(skill INTEGER,step INTEGER,cost INTEGER,reward INTEGER,PRIMARY KEY(skill,step));
                CREATE TABLE events(name TEXT PRIMARY KEY,xp INTEGER);
            """)
            out.executemany("INSERT INTO skills VALUES(?,?,?,?,?)", skills)
            out.executemany("INSERT INTO ranks VALUES(?,?,?,?)", ranks)
            out.executemany("INSERT INTO events VALUES(?,?)", ((k,int(v)) for k,v in levels["events"].items()))
    except BaseException:
        destination.unlink(missing_ok=True)
        raise
    print(f"Exported {len(skills)} trades, {len(ranks)} steps and {len(levels['events'])} gathering events")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    export(parser.parse_args().destination)
