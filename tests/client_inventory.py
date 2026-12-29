"""Inventory, gear and progression checks called by the synthetic gateway suite."""
from contextlib import closing
import json
import sqlite3
import uuid


def test(root, run, ask, base, token):
    save = root / "world.sqlite"
    queue = root / "preview.sqlite"
    blade, ore = (str(uuid.uuid4()) for _ in range(2))
    with closing(sqlite3.connect(save)) as db, db:
        db.execute("UPDATE everward_characters SET xp=100,copper=120 WHERE entity_id=1")
        db.execute("INSERT INTO everward_mastery VALUES(1,123,2,0,0,0,0,'')")
        for slot, key, item, count in [(0, blade, 7, 1), (1, ore, 10, 7)]:
            db.execute("INSERT INTO everward_items VALUES(1,0,?,?,?, ?,0,0,0,0,0,0,0,0,0)", (slot, key, item, count))

    def view():
        return ask("view",dict(active,from_tick=None))["result"]["data"]

    def order(action, value=None, *, refused=False):
        response = ask("exchange",dict(active,action=action,value=value))
        if refused:
            assert "error" in response, response
        else:
            return response["result"]

    with run(token,persist=True,saved=True):
        active = dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
        state = view()
        assert state["coins"] == 120 and state["progress"]["unspent"] == 5
        assert state["inventory"]["bag"][0]["instance"] == blade
        order("salvage",dict(instance=blade,bag=0),refused=True)  # no rules staged
        equip = dict(instance=blade,bag=0,slot=24)
        for bad in [dict(equip,instance=ore), dict(equip,slot=True), dict(equip,slot=27),
                    dict(equip,bag=2**34), dict(equip,extra=1)]:
            order("equip",bad,refused=True)
        assert view()["inventory"] == state["inventory"]
        assert order("equip",equip) == equip
        order("equip",equip,refused=True)
        state = view()
        item = state["loadouts"][0]["slots"][0]
        assert item["instance"] == blade and item["slot"] == 24 and item["state"]["tail"] & 1
        order("swap",{"instance":blade,"from":24,"slot":25})
        assert view()["loadouts"][0]["slots"][0] == dict(item,slot=25)
        order("unequip",dict(instance=blade,slot=25))
        assert view()["inventory"]["bag"][0]["instance"] == blade
        order("equip",equip)
        move = {"instance":ore,"from":1,"to":5,"count":3}
        assert order("bag-move",move)["count"] == 3
        bag = view()["inventory"]["bag"]
        assert [i["count"] for i in bag] == [4,3] and bag[1]["instance"] != ore
        order("lock",dict(instance=ore,bag=1,locked=True))
        order("discard",dict(instance=ore,bag=1,count=1),refused=True)
        order("lock",dict(instance=ore,bag=1,locked=False))
        assert order("discard",dict(instance=ore,bag=1,count=1))["left"] == 3
        for bad in ([[1,2],[3,4]], [[1,1],[1,2]], [[False,1]], [[2,1,3]], []):
            order("spend-points",bad,refused=True)
        assert view()["progress"]["unspent"] == 5
        assert order("spend-points",[[2,3],[3,2]])["unspent"] == 0
        assert order("reset-points")["unspent"] == 5
        assert order("spend-points",[[2,4]])["attributes"][2] == 9
        purchase = dict(pool=123,node=11,count=1)
        order("mastery",dict(purchase,node=12),refused=True)
        assert order("mastery",purchase)["left"] == 1
        order("mastery",purchase,refused=True)
        assert order("mastery",dict(map=dict(tree=123,slot=2,ability=11)))["slots"] == [0,0,11]
        assert ask("link-leave",active)["result"]["state"] == "left"
    # A stale private import has different quantities, a stale alternate set
    # and an unrelated item. Preserve appearance only for matching UUIDs.
    with closing(sqlite3.connect(queue)) as db, db:
        stale = dict(currency=0,bag=[],owned={
            "42":dict(instance=blade,top=99,f20=7,b=[1,2,3,4],xb=[0,0,1,0]),
            "43":dict(instance=str(uuid.uuid4()),top=1,f20=7)})
        sets = {"1":["Saved",dict(a=[[24,42],[25,43]],b=[],flag=0)]}
        db.execute("UPDATE character_state SET data=? WHERE system='inventory'",(json.dumps(stale),))
        db.execute("UPDATE character_state SET data=? WHERE system='loadouts'",(json.dumps(dict(loadouts=sets)),))
        db.execute("UPDATE character_state SET data='{}' WHERE system IN ('abilities','attributes')")
    with run(token,persist=True):
        active = dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
        state = view()
        equipped, = state["inventory"]["owned"]
        assert equipped["instance"] == blade and equipped["handle"] == 42 and equipped["count"] == 1
        assert equipped["state"]["b"] == [1,2,3,4] and equipped["state"]["xb"] == [0,0,1,0]
        assert state["loadouts"][1]["slots"] == [dict(equipped,slot=24)]
        assert [item["count"] for item in state["inventory"]["bag"]] == [3,3]
        assert state["progress"]["attributes"][2] == 9
        with closing(sqlite3.connect(queue)) as db:
            docs = {k:json.loads(v) for k,v in db.execute("SELECT system,data FROM character_state")}
        assert docs["abilities"]["slots"]["123"] == [0,0,11]
        assert docs["attributes"]["spent"]["2"] == 4
        assert docs["inventory"]["item_index"] == "current"
        assert docs["inventory"]["bag"][5]["instance"] == bag[1]["instance"]
        order("mastery",dict(respec=123),refused=True)  # no cost table
    # Now remove all projection rows. The native save must still be playable.
    with closing(sqlite3.connect(queue)) as db, db:
        db.execute("DELETE FROM character_state WHERE system IN "
                   "('inventory','abilities','attributes','tradeskill','loadouts')")
        db.execute("CREATE TABLE client_salvage(definition INTEGER PRIMARY KEY,coins INTEGER,category TEXT)")
        db.executemany("INSERT INTO client_salvage VALUES(?,?,?)",[(7,17,"ui_weapon"), (10,3,"ui_weapon")])
    with closing(sqlite3.connect(root/"mastery.sqlite")) as db, db:
        db.execute("CREATE TABLE refunds(rank INTEGER PRIMARY KEY, azoth INTEGER NOT NULL)")
        db.execute("INSERT INTO refunds VALUES(2,5)")
    extras = {slot:str(uuid.uuid4()) for slot in (2,3,4,6)}
    with closing(sqlite3.connect(save)) as db, db:
        db.execute("""INSERT INTO everward_journals VALUES(1,7,'')
                      ON CONFLICT(entity_id) DO UPDATE SET azoth=7""")
        db.executemany("INSERT INTO everward_items VALUES(1,0,?,?,7,1,0,0,0,0,0,0,0,0,0)",extras.items())
    with run(token,persist=True,saved=True):
        active = dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
        state = view()
        assert state["loadouts"][0]["slots"][0]["instance"] == blade
        assert state["coins"] == 120 and state["progress"]["attributes"][2] == 9
        reply = order("mastery",dict(respec=123))
        assert reply == dict(respec=123,rank=2,left=2,back=1,cost=5,azoth=2,slots=[0,0,0])
        order("mastery",dict(respec=123),refused=True)
        order("mastery",purchase)
        order("mastery",dict(respec=123),refused=True)  # insufficient Azoth
        order("salvage",dict(bag=2,instance=extras[3]),refused=True)
        order("salvage",dict(bag=1,instance=ore),refused=True)  # stack
        order("lock",dict(instance=extras[4],bag=4,locked=True))
        order("salvage",dict(bag=4,instance=extras[4]),refused=True)
        order("salvage-class",{"class":"ui_other"},refused=True)
        assert view()["coins"] == 120
        assert order("salvage",dict(bag=2,instance=extras[2])) == dict(item=7,slots=[2],coins=17)
        order("salvage",dict(bag=2,instance=extras[2]),refused=True)
        assert order("salvage-class",{"class":"UI_Weapon"}) == dict(slots=[3,6],coins=34)
        order("salvage-class",{"class":"UI_Weapon"},refused=True)
        remaining = view()
        assert remaining["coins"] == 171
        assert [i["slot"] for i in remaining["inventory"]["bag"]] == [1,4,5]
        assert ask("link-leave",active)["result"]["state"] == "left"
    with run(token,persist=True):
        active = dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
        assert view()["inventory"] == remaining["inventory"]
    with closing(sqlite3.connect(save)) as db:
        assert db.execute("SELECT azoth FROM everward_journals WHERE entity_id=1").fetchone() == (2,)
        assert db.execute("SELECT purchased FROM everward_mastery WHERE pool_id=123").fetchone() == ("11",)
    # Two quick slots share a cooldown. Verify denial never consumes an item.
    first, second = str(uuid.uuid4()), str(uuid.uuid4())
    with closing(sqlite3.connect(save)) as db, db:
        db.executemany("INSERT INTO everward_items VALUES(1,1,?,?,?,1,0,0,0,0,0,0,0,0,0)",
                       [(14,first,201),(15,second,202)])
        db.execute("UPDATE everward_vitals SET mana=1 WHERE entity_id=1")
    with closing(sqlite3.connect(queue)) as db, db:
        db.execute("CREATE TABLE client_potions(definition,item,cooldown_id,seconds,shared,health,percent,mana,effects,shown,share)")
        db.execute("CREATE TABLE client_potion_perks(perk,score,part)")
        db.executemany("INSERT INTO client_potions VALUES(?,?,'potion',?,'potion',0,0,15,'[]','[]',0.8)",
                       [(201,"One",15),(202,"Two",40)])
    with run(token,persist=True,saved=True):
        active = dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
        order("consume",dict(instance=second,slot=14),refused=True)
        answer=order("consume",dict(instance=first,slot=14))
        assert answer["left"]==0 and answer["cooldown"]["ticks"]==450 and abs(answer["mana"]-15)<1e-5
        order("consume",dict(instance=first,slot=14),refused=True)
        order("consume",dict(instance=second,slot=15),refused=True)
        assert ask("link-leave",active)["result"]["state"] == "left"
    with closing(sqlite3.connect(save)) as db:
        assert db.execute("SELECT count(*) FROM everward_items WHERE definition_id=201").fetchone()==(0,)
        assert db.execute("SELECT count(*) FROM everward_items WHERE definition_id=202").fetchone()==(1,)
    print("Native inventory, equipment, consumption, salvage, mastery, points, stale request refusal and restart passed")
