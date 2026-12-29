"""Exercise the verified objective exchange against synthetic world data."""
from contextlib import closing
import sqlite3
import uuid
import zlib


def test(root,run,ask,base,token):
    save,book,speakers=root/"world.sqlite",root/"quests.sqlite",root/"dialogue.sqlite"
    originals={p:p.read_bytes() for p in (save,book,speakers,root/"preview.sqlite")}
    objective=zlib.crc32(b"main")

    def view():
        return ask("view",dict(active,from_tick=None))["result"]["data"]

    def order(action, *, reject=False, **values):
        answer=ask("exchange",dict(active,action="objective",value=dict(action=action,**values)))
        assert ("result" in answer)!=reject,(action,values,answer)
        return answer.get("result")

    try:
        with closing(sqlite3.connect(speakers)) as db, db:
            db.execute("UPDATE speakers SET x=255,y=2,z=2 WHERE npc='keeper'")
        with closing(sqlite3.connect(book)) as db, db:
            db.execute("UPDATE tasks SET type='taskconversationstate',topic='' WHERE id='chat'")
            db.execute("INSERT INTO achievements VALUES(42,'first')")
        with closing(sqlite3.connect(save)) as db, db:
            db.execute("INSERT INTO everward_items VALUES(1,0,0,?,10,2,0,0,0,0,0,0,0,0,0)",(str(uuid.uuid4()),))
        with run(token,persist=True,saved=True):
            active=dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
            before=view()
            assert before["objectives"]["active"]==[]
            assert order("client",bytes=3000)=={"client":3000}
            flags=[0,1]*18
            order("autopin",flags=[True],reject=True)
            order("autopin",flags=[2],reject=True)
            assert order("autopin",flags=flags)=={"autopin":flags}
            order("accept",id=objective,npc="guide",reject=True)
            order("accept",id=objective,npc="keeper",extra=1,reject=True)
            order("accept",id=True,npc="keeper",reject=True)
            stale=order("accept",id=objective,npc="keeper")["instance"]
            assert order("abandon",instance=stale)=={"abandoned":stale}
            current=order("accept",id=objective,npc="keeper")["instance"]
            assert current!=stale
            order("accept",id=objective,npc="keeper",reject=True)
            order("complete",id=objective,npc="keeper",reject=True)
            order("abandon",instance=stale,reject=True)
            order("pin",ids=[current,stale],reject=True)
            order("pin",ids=[current]*9,reject=True)
            state=view()["objectives"]
            assert state["active"]==[[objective,current,0,"00"*16,0,0,"01","00","00","00",0,"00",[]]]
            assert state["talks"]==["keeper"] and state["tracked"]==[current]
            assert state["client"]==3000 and state["autopin"]==flags
            assert order("pin",ids=[])=={"tracked":[]}
            assert order("pin",ids=[current])=={"tracked":[current]}
            order("talk",npc="guide",reject=True)
            assert order("talk",npc="keeper")=={"tasks":1}
            assert order("talk",npc="keeper")=={"tasks":0}
            rows=view()["objectives"]["tasks"]
            assert rows==[[current,0,zlib.crc32(b"chat"),1,2],[current,1,zlib.crc32(b"ore"),2,3],
                          [current,2,zlib.crc32(b"story"),2,3]]
            assert ask("link-leave",active)["result"]["state"]=="left"
        with run(token,persist=True,saved=True):
            active=dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
            state=view()["objectives"]
            assert state["autopin"]==flags and state["client"]==0 and state["turned"]==[]
            instance,=state["tracked"]
            assert instance!=current and all(t[0]==instance for t in state["tasks"])
            order("abandon",instance=current,reject=True)
            order("complete",id=objective,npc="guide",reject=True)
            paid=order("complete",id=objective,npc="keeper")
            assert paid["instance"]==instance and paid["coin"]==90 and paid["azoth"]==15
            assert paid["tasks"]==state["tasks"]
            order("complete",id=objective,npc="keeper",reject=True)
            after=view()
            assert after["objectives"]["turned"]==[paid]
            assert after["objectives"]["active"]==[] and after["objectives"]["achievements"]==[42]
            assert after["coins"]==before["coins"]+90
            assert [item["item_index"] for item in after["inventory"]["bag"]]==[7]
            assert ask("link-leave",active)["result"]["state"]=="left"
        with run(token):
            active=dict(base,activation_id=ask("link-enter",base)["result"]["activation_id"])
            assert view()["objectives"]["achievements"]==[42]
            order("accept",id=objective,npc="keeper",reject=True)
            assert ask("link-leave",active)["result"]["state"]=="left"
    finally:
        for path, before in originals.items():
            path.write_bytes(before)
    print("Native objective conversation, pinning, abandonment, reward and restart passed")
