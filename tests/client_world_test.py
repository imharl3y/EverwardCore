"""Synthetic native application queue checks. Called by native_gateway.test."""
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import sys
import time


def exercise(root, run, ask, token, base, save):
    places = root / "client-world.sqlite"
    nodes = root / "gathering.sqlite"
    queue = root / "preview.sqlite"
    population = root / "population.sqlite"
    stations = root / "stations.json"
    initial = {f: f.read_bytes() for f in (nodes, save, queue, population, stations)}
    placed = (1 << 40) + (1 << 39) + 1
    try:
        locations = json.loads(stations.read_text(encoding="utf8"))
        town = locations["settlements"][0]
        town["sheds"].append([254,2,2])
        here, remote = {"settlement":town["key"]}, {"settlement":"b"*32}
        locations["settlements"].append(dict(key=remote["settlement"],name="Far",sheds=[[1,1,1]]))
        stations.write_text(json.dumps(locations),encoding="utf8")
        sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
        try:
            from client_lore import stage_lore
        finally:
            sys.path.pop(0)
        sites = root / "fixture-lore.json"
        closed = "1234567890abcdef"
        sites.write_text(json.dumps(dict(format=1,population='00000000-0000-0000-0000-000000000001',
            lore=[dict(id="page",achievement=321),dict(id="page2",achievement=11)],
            chests=[dict(id=closed,x=2,y=5,z=7)])),encoding="utf8")
        with closing(sqlite3.connect(queue)) as db, db:
            assert stage_lore(db,sites)
            sites.unlink()
            db.execute("INSERT INTO characters VALUES(2,'Other','other','other',NULL,NULL,CURRENT_TIMESTAMP)")
            db.execute("INSERT INTO character_state VALUES(2,'lore',?,CURRENT_TIMESTAMP)",
                       (json.dumps({"version":1,"read":["page2"]}),))
            db.execute("INSERT INTO character_state VALUES(1,'chests',?,CURRENT_TIMESTAMP)",
                       (json.dumps({"version":1,"opened":{closed:[123,4102444800]}}),))
            db.executemany("INSERT INTO character_state VALUES(?,'storage',?,CURRENT_TIMESTAMP)", [
                (1,json.dumps({"storages":{},"bonus":{here["settlement"]:375,remote["settlement"]:0}})),
                (2,json.dumps({"storages":{},"bonus":{remote["settlement"]:999}})),
            ])
        with closing(sqlite3.connect(places)) as db, db:
            db.executescript("""
                CREATE TABLE catalog(version,population,gathering);
                INSERT INTO catalog VALUES(2,'00000000-0000-0000-0000-000000000001','00000000-0000-0000-0000-000000000003');
                CREATE TABLE stock(id,weight,category);
                INSERT INTO stock VALUES(10,15,'ui_ore');
                CREATE TABLE places(id,ref);
                CREATE TABLE items(id,name);
                INSERT INTO items VALUES(10,'Ore');
                CREATE TABLE actors(id,archetype,name,kind,damage);
                INSERT INTO actors VALUES(3,'Shop','Keeper','',0),(5,'TestEnemy','Guard','Solo',20.5);
            """)
            db.execute("INSERT INTO places VALUES(?,'0b00000000000000')", (placed,))
        with closing(sqlite3.connect(nodes)) as db, db:
            db.execute("INSERT INTO nodes VALUES(?,1,254,2,2)", (placed,))
            db.execute("INSERT INTO nodes VALUES(2,1,255,2,2)")
            db.execute("UPDATE rules SET seconds=0.5 WHERE id=1")
        with closing(sqlite3.connect(population)) as db, db:
            db.execute("UPDATE spawns SET x=260,y=2,z=2 WHERE id=5")
            db.execute("UPDATE bounds SET x0=260,x1=260,y0=2,y1=2 WHERE id=5")
        with closing(sqlite3.connect(save)) as db, db:
            db.execute("UPDATE everward_population SET next_bag=3")
            db.execute("INSERT INTO everward_loot VALUES(1,0,1,5400,254,2,2,7,1,100)")
            db.execute("INSERT INTO everward_loot VALUES(2,0,1,5400,260,2,2,7,1,100)")
        with run(token):
            enter = ask("link-enter",base)["result"]
            active = dict(base,activation_id=enter["activation_id"])

            def order(action, value):
                return ask("exchange", dict(active,action=action,value=value))

            def view():
                return ask("view", dict(active,from_tick=None))["result"]["data"]

            frame = view()
            assert set(frame["combat"]["orders"]) >= {"lore","lore-read","chests"}
            assert "chest-open" not in frame["combat"]["orders"]
            assert order("lore",None)["result"]["achievements"]==[]
            assert "error" in order("lore-read",{"lore":"page","achievement":999})
            assert "error" in order("lore-read",{"lore":"missing"})
            assert order("lore-read",{"lore":"page"})["result"]==dict(lore="page",achievement=321,new=True,read=1)
            assert order("lore-read",{"lore":"page"})["result"]==dict(lore="page",achievement=321,new=False,read=1)
            assert order("lore-read",{"lore":"page2"})["result"]["read"]==2
            assert order("chests",None)["result"]["opened"]==[
                dict(chest=closed,at=123,until=4102444800,position=[2,5,7])]
            assert "error" in order("chest-open",{"chest":closed})
            mobs = {m["id"]:m for m in frame["mobs"]}
            assert mobs[3]["name"]=="Keeper" and mobs[3]["archetype"]=="Shop"
            assert mobs[5]["hostile"] and mobs[5]["damage"]==20.5 and mobs[5]["type"]=="Solo"
            assert frame["gather_places"] == {"0b00000000000000":[placed,"Ore"]}
            assert frame["resources"][0]["instance"]==2
            assert frame["drops"][0]["items"] == [{"index":7,"count":1,"score":100}]
            assert "loot-look" in frame["combat"]["orders"]
            assert "error" in order("pickup",2)
            assert order("loot-look",1)["result"]["id"]==1
            assert order("pickup",1)["result"]["slots"]==[0]
            assert "error" in order("pickup",1)
            assert [d["id"] for d in view()["drops"]]==[2]
            for value in (None,False,True,-1,0,"1",1,1<<62):
                assert "error" in order("gather",value)
            action = order("gather",2)["result"]
            assert action["seconds"]==.5 and action["efficiency"]==1 and action["tool_index"] is None
            assert "error" in order("cancel-gather",2)
            assert order("cancel-gather",None)["result"]["cancelled"]
            assert view()["gathering"]["state"]=="cancelled"
            active_job = order("gather",placed)["result"]
            assert "error" in order("gather",2)
            end = time.monotonic()+4
            while True:
                frame = view()
                if frame["gathering"]["state"]!="gathering":
                    break
                assert time.monotonic()<end
                time.sleep(.02)
            complete = frame["gathering"]
            assert complete["state"]=="completed" and complete["start_tick"]==active_job["start_tick"]
            assert complete["items"]==[{"index":10,"item":"Ore","count":2}]
            assert frame["harvested"][0]["capital"]=="0b00000000000000"
            assert frame["harvested"][0]["regrow_tick"]==complete["regrow_tick"]
            assert any(i["item_index"]==10 and i["count"]==2 for i in frame["inventory"]["bag"])
            assert "error" in order("gather",placed)
            ore = next(i for i in frame["inventory"]["bag"] if i["item_index"]==10)
            move = dict(slot=ore["slot"],count=1,instance=ore["instance"])
            assert frame["storage"]["open"] is None
            assert frame["storage"]["bonus"]=={here["settlement"]:375}
            assert "error" in order("deposit",move)
            assert "error" in order("storage-open",remote)
            assert "error" in order("storage-open",dict(here,id=1))
            assert order("storage-open",here)["result"]["slots"]==0
            for bad in (dict(move,count=True),dict(move,count=3),dict(move,slot=2**48),
                        dict(move,id=2),dict(move,instance="stale"),dict(slot=0,count=1)):
                assert "error" in order("deposit",bad)
            assert order("deposit",move)["result"]["slots"]==1
            stored = view()["storage"]
            assert stored["open"]==stored["shown"]==here["settlement"]
            assert stored["weights"]=={here["settlement"]:15}
            assert stored["bonus"]=={here["settlement"]:375}
            assert stored["items"][0]["instance"]!=move["instance"]
            assert order("storage-list",here)["result"]["items"]==stored["items"]
            assert order("storage-stock",here)["result"]["items"]==[[10,1]]
            assert order("storage-view",remote)["result"]["slots"]==0
            assert "error" in order("deposit",move)
            assert order("storage-view",here)["result"]["slots"]==1
            category = {"class":"ui_ore"}
            assert order("deposit-class",category)["result"]["count"]==1
            assert "error" in order("withdraw",move)
            stored_move = dict(move,slot=0,instance=stored["items"][0]["instance"])
            assert order("withdraw",stored_move)["result"]["count"]==1
            assert order("withdraw-class",category)["result"]["count"]==1
            assert order("storage-close",None)["result"]["closed"]
            assert view()["storage"]["counts"]=={}
            assert "error" in order("withdraw",stored_move)
            assert order("storage-open",here)["result"]["slots"]==0
            assert ask("link-leave",active)["result"]["state"]=="left"
            enter = ask("link-enter",base)["result"]
            active = dict(base,activation_id=enter["activation_id"])
            frame = view()
            assert frame["storage"]["open"] is None and frame["gathering"] is None
            assert order("lore",None)["result"]["achievements"]==[11,321]
            assert "error" in order("deposit-class",category)
            assert ask("link-leave",active)["result"]["state"]=="left"
    finally:
        places.unlink(missing_ok=True)
        for path, data in initial.items():
            path.write_bytes(data)
