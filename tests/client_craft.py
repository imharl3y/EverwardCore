"""Synthetic crafting lifecycle through the native client exchange."""
from contextlib import closing
import json
import sqlite3
import time
import uuid


def test(root, run, ask, base, token):
    save, catalog = root/"world.sqlite", root/"stations.json"
    originals = {p:p.read_bytes() for p in (save,catalog,root/"preview.sqlite")}

    def view():
        return ask("view",dict(active,from_tick=None))["result"]["data"]

    def order(action, value=None, ok=True):
        answer = ask("exchange",dict(active,action=action,value=value))
        assert ("result" in answer)==ok, (action,answer)
        return answer.get("result")

    recipe=dict(station="forge",recipe=123,ingredients=[None],quantity=1)
    try:
        with closing(sqlite3.connect(save)) as db, db:
            db.execute("UPDATE everward_characters SET copper=20 WHERE entity_id=1")
            db.execute("INSERT INTO everward_items VALUES(1,0,0,?,10,4,0,0,0,0,0,0,0,0,0)",(str(uuid.uuid4()),))
        data=json.loads(catalog.read_bytes())
        data["stations"][0].update(x=255,y=2,z=2)
        catalog.write_text(json.dumps(data),encoding="utf8")
        with run(token,persist=True,saved=True):
            active=dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
            before=view()
            assert before["crafting"] is None and before["first_crafts"]==[]
            for bad in (dict(recipe,recipe=-1),dict(recipe,station="missing"),dict(recipe,quantity=True),
                        dict(recipe,ingredients=[False]),dict(recipe,ingredients=[11]),dict(recipe,quantity=3),
                        dict(recipe,fee=0),dict(recipe,ingredients=[None,None])):
                order("craft",bad,False)
            first=order("craft",recipe)
            assert first["name"]=="Bar" and first["state"]=="crafting"
            assert first["end_tick"]-first["start_tick"]==32
            order("craft",recipe,False)
            assert order("cancel-craft")["cancelled"] and not order("cancel-craft")["cancelled"]
            after=view()
            assert after["crafting"]["state"]=="cancelled" and after["coins"]==20
            assert after["inventory"]==before["inventory"]
            second=order("craft",dict(recipe,ingredients=[10]))
            assert second["id"]>first["id"]
            deadline=time.monotonic()+4
            while time.monotonic()<deadline:
                snapshot=view()
                if snapshot["crafting"]["state"]!="crafting":
                    break
                time.sleep(.05)
            outcome=snapshot["crafting"]
            assert outcome["id"]==second["id"] and outcome["state"]=="completed", outcome
            assert outcome["items"]==[[11,1]] and snapshot["tick"]>=second["end_tick"]
            assert snapshot["coins"]==19 and snapshot["first_crafts"]==[15]
            assert [(i["item_index"],i["count"]) for i in snapshot["inventory"]["bag"]]==[(10,2),(11,1)]
            order("craft",recipe,False)  # cooldown
            assert ask("link-leave",active)["result"]["state"]=="left"
        with run(token):
            active=dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
            saved=view()
            assert saved["crafting"] is None and saved["first_crafts"]==[15]
            assert saved["inventory"]==snapshot["inventory"] and saved["coins"]==19
            order("craft",recipe,False)
            assert ask("link-leave",active)["result"]["state"]=="left"
    finally:
        for path, before in originals.items():
            path.write_bytes(before)
    print("Native crafting validation, cancellation, atomic completion, first craft and restart passed")
