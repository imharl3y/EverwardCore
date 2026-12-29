"""Native gateway combat smoke test using only the generated local fixture."""
from contextlib import closing
import json
import sqlite3
import time
import uuid


def test(root, run, ask, base, token):
    save, catalog = root/"world.sqlite", root/"population.sqlite"
    originals = {p:p.read_bytes() for p in (save, catalog, root/"preview.sqlite")}
    try:
        with closing(sqlite3.connect(save)) as db, db:
            db.execute("INSERT INTO everward_mastery VALUES(1,123,1,0,11,0,0,'11')")
            for slot in (24,25):
                db.execute("INSERT INTO everward_items VALUES(1,1,?,?,7,1,750,100,1,0,0,0,0,0,0)",
                           (slot,str(uuid.uuid4())))
        with closing(sqlite3.connect(catalog)) as db, db:
            for key,x,y in ((1,256,2),(5,255,3)):
                db.execute("UPDATE spawns SET x=?,y=?,z=2,hostile=0 WHERE id=?", (x,y,key))
                db.execute("UPDATE bounds SET x0=?,x1=?,y0=?,y1=? WHERE id=?", (x,x,y,y,key))

        def order(action, value=None, ok=True):
            answer = ask("exchange",dict(active,action=action,value=value))
            assert ("result" in answer)==ok, (action,answer)
            return answer.get("result")

        def status():
            return ask("view",dict(active,from_tick=None))["result"]["data"]["combat"]

        def wait_for(condition):
            deadline = time.monotonic()+3
            while time.monotonic()<deadline:
                state=status()
                if condition(state):
                    return state
                time.sleep(.02)
            raise AssertionError(state)

        shrine=2**60+7  # ids must not pass through a double
        with closing(sqlite3.connect(root/"preview.sqlite")) as db, db:
            db.execute("DELETE FROM character_state WHERE character_id=1 AND system='home'")
        with run(token):
            active=dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
            order("travel",shrine,False)  # old queue without a shrine catalog
            order("travel","inn",False)
            assert ask("link-leave",active)["result"]["state"]=="left"
        with closing(sqlite3.connect(root/"preview.sqlite")) as db, db:
            db.execute("CREATE TABLE IF NOT EXISTS client_respawns(id INTEGER PRIMARY KEY,x REAL,y REAL,z REAL)")
            db.executemany("INSERT INTO client_respawns VALUES(?,?,?,?)",[
                (shrine,252,2,2),(shrine+2,258,2,2), # inside a wall
                (shrine+4,400,2,2),(shrine+6,252,2,40)]) # outside the world, unsupported
            db.executescript("""
                CREATE TABLE client_effort(maximum,delay,winded,rate,capacity,normal,slow,light,medium,heavy);
                INSERT INTO client_effort VALUES(100,30,60,1.111,500,26,46,45,45,50);
                CREATE TABLE client_stamina(definition,weight,stability,shield_user);
                INSERT INTO client_stamina VALUES(7,0,0.5,1);
                CREATE TABLE client_guard(base,cost,stagger);
                INSERT INTO client_guard VALUES('Dummy',80,1);
            """)
        with run(token):
            active=dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
            order("check-in",dict(ref="a"*32,name="House"))
            for point in (None,True,1.0,-1,shrine+2,shrine+4,shrine+6,"camp",[252,2,2]):
                order("travel",point,False)
            assert order("travel",shrine)==dict(point=shrine,position=[252,2,2],origin=[255,2,2])
            order("camp",dict(ref="b"*32,position=[253,2,2]))
            assert order("travel","inn")==dict(point="inn",position=[255,2,2],origin=[252,2,2])
            recalled=order("home")["recalled"]
            assert recalled is not None
            order("travel","inn",False)
            assert order("home")["recalled"]==recalled
            order("respawn-home","camp",False)
            assert ask("link-leave",active)["result"]["state"]=="left"

        with run(token):
            active=dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
            assert status()["stamina"]["dodge_cost"]==45
            order("block",dict(on=1,yaw=0),False)
            order("block",dict(on=True,yaw=False),False)
            order("stagger",dict(target=1,ticks=45),False)
            order("dodge",0,False)
            assert order("dodge")["stamina"]==55
            order("dodge",None,False)
            order("attack",1)
            time.sleep(.24)
            assert status()["last_hit"] is None
            assert order("block",dict(on=True,yaw=-1.57))["blocking"]
            guarded=wait_for(lambda x:x["stamina"]["hit"])
            assert guarded["stamina"]["hit"]["stamina"]==40 and guarded["last_hit"] is None
            broken=wait_for(lambda x:x["stamina"]["hit"]["broken"])
            assert not broken["stamina"]["blocking"] and broken["stamina"]["exhausted"]
            order("block",dict(on=True,yaw=None),False)
            order("dodge",None,False)
            assert wait_for(lambda x:x["last_hit"])["last_hit"]["damage"]>0
            assert ask("link-leave",active)["result"]["state"]=="left"

        with run(token):
            active = dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
            assert status()["weapon_slot"]==24
            order("wield",26,False)
            assert order("wield",25)=={"slot":25}
            current = status()
            assert current["weapon_slot"]==25
            assert current["abilities"]["slots"]==["bolt",None,None]
            for ids in ([1,1], [False], [2**63], [-1], [1.0]):
                order("swing",dict(targets=ids,kind="light"),False)
            order("ability",dict(slot=2,targets=[1]),False)
            order("ability",dict(slot=0,targets=[3]),False)
            assert status()["mana"]["cur"]==100
            answers=order("swing",dict(targets=[1,3,5],kind="light",stagger=[30,0,0]))["hits"]
            assert answers[0]["staggered"]>0
            until=order("stagger",dict(targets=[1,3],ticks=[40,10]))["until"]
            assert until[0]>=answers[0]["staggered"] and until[1] is None
            assert [hit["id"] for hit in answers]==[1,3,5]
            assert "error" in answers[1]
            for hit in (answers[0],answers[2]):
                assert hit["damage"]==hit["full_damage"]==100 and hit["health"]==50
                assert hit["type"]=="Strike" and hit["factor"]==1 and hit["critical"] is False
            cast=order("ability",dict(targets=[1],slot=0,began=0,dir=[1,0,0],origin=[255,2,2]))
            assert cast["ability"]=="bolt" and cast["mana"]==95 and cast["hits"]==[]
            assert cast["end"]-cast["start"]==5
            events=wait_for(lambda state: state["ranged"]["events"])["ranged"]["events"]
            assert len(events)==1
            hit=events[0]
            assert hit["id"]==1 and hit["killed"] and hit["type"]=="Fire" and hit["damage"]==50
            assert hit["full_damage"]==100 and hit["seq"]==1 and hit["cause"]=="ability"
            assert status()["last_strike"]["id"]==1
            assert order("strike",dict(target=5,kind="heavy"))["killed"]
            assert status()["kills"]==2
            order("travel",shrine,False)  # recent hits even after all enemies died
            order("respawn-at",None,False)
            assert ask("link-leave",active)["result"]["state"]=="left"

        gear,extra=root/"gear.json",root/"damage-extra.json"
        assert not extra.exists()
        equipment=gear.read_bytes()
        try:
            rules=json.loads(equipment)
            rules["weapons"]["blade"]={"ranged":True}
            gear.write_text(json.dumps(rules))
            extra.write_text(json.dumps(dict(format=1,ranged={"blade":dict(damage=100,chance=0,critical=1)})))
            with run(token):
                active = dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
                status()
                shot=dict(slot=0,targets=[],began=0,origin=[255,2,2])
                for aim in ([-1,0,0],[0,0,0],[1,0,5]):
                    order("ability",dict(shot,dir=aim),False)
                order("ability",dict(shot,dir=[1,0,0]))
                hits=wait_for(lambda state: state["ranged"]["events"])["ranged"]["events"]
                assert [hit["id"] for hit in hits]==[1]
                assert ask("link-leave",active)["result"]["state"]=="left"
        finally:
            gear.write_bytes(equipment)
            extra.unlink(missing_ok=True)

        with closing(sqlite3.connect(save)) as db, db:
            db.execute("UPDATE everward_vitals SET health=1,heal_tick=10000")
        for action,point in (("respawn-at",None),("respawn-at",shrine),("respawn-home","camp")):
            with run(token):
                active = dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
                status()
                order("attack",1)
                dead=wait_for(lambda state: not state["alive"])
                assert dead["last_hit"]["id"]==1 and dead["last_hit"]["damage"]==1
                assert order("await-respawn")["respawn_tick"]>dead["respawn_tick"]
                order("respawn-at",12345,False)
                order("respawn-at",shrine+2,False)
                order("travel",shrine,False)
                order("respawn-home","inn",False)
                assert not status()["alive"]
                revived=order(action,point)
                assert revived["point"]==point and status()["alive"]
                if point is not None:
                    assert revived["position"]==[252,2,2]
                assert ask("link-leave",active)["result"]["state"]=="left"
    finally:
        for path, before in originals.items():
            path.write_bytes(before)
    print("Native melee, aimed casts, impacts, death, shrine, camp and inn travel passed")
    import client_craft
    client_craft.test(root,run,ask,base,token)
