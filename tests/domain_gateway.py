"""Run with built native exe, private host checkout and Docker. Uses no real accounts."""
import json
import os
from pathlib import Path
import secrets
import sqlite3
import subprocess
import sys
import tempfile
import time
from contextlib import closing
from unittest.mock import patch

import pymysql
from client_gateway import CORE, journal, physics, LocalWorld, Accounts, RuntimeLink, saved_world, configuration
from split_mysql import migrate
from server.accounts import Refused


def test(exe, root, container):
    folder=root/"mysql"
    folder.mkdir()
    secret=folder/"root.secret"
    secret.write_text(secrets.token_hex(32))
    password=secrets.token_hex(32)
    subprocess.run(["docker","run","--rm","-d","--name",container,"--tmpfs","/var/lib/mysql",
                    "-p","127.0.0.1::3306","--mount",f"type=bind,source={secret},target=/run/secrets/root,readonly",
                    "-e","MYSQL_ROOT_PASSWORD_FILE=/run/secrets/root","-e","MYSQL_PASSWORD",
                    "-e","MYSQL_DATABASE=everward_world","-e","MYSQL_USER=everward_world","mysql:8.4"],
                   env=dict(os.environ,MYSQL_PASSWORD=password),check=True)
    port=int(subprocess.check_output(["docker","port",container,"3306"]).split(b":")[-1])
    conf=dict(host="127.0.0.1",user="everward_world",password=password,database="everward_world",port=port)
    (folder/"connection.local.json").write_text(json.dumps(conf))
    for _ in range(90):
        try:
            pymysql.connect(**conf, connect_timeout=2).close()
            break
        except pymysql.MySQLError:
            time.sleep(1)
    journal.fixtures(root)
    physics.fixtures(root)
    levels=root/"levels.json"
    levels.write_text(json.dumps(dict(json.loads(levels.read_text()),events={},ranks={})))
    config=root/"host.conf"
    config.write_text("backend=sqlite\ndatabase=world.sqlite\naccounts=accounts.sqlite\nlevels=levels.json\n"
                      "equipment=equipment.json\ncombat=.\npopulation=on\ntrades=on\nquests=on\n"
                      "terrain=map.terrain\nscene=geometry.sqlite\n")
    profile=root/"profile.sqlite"
    accounts=Accounts(profile)
    pw=secrets.token_urlsafe(24)
    accounts.provision_local("PreviewHost",pw)
    _,old=accounts.login("PreviewHost",pw)
    owner=accounts.owner_of(old)
    with LocalWorld(profile, initialize="Isolated") as world:
        char=world.create(owner,"Traveler")
    args=[exe,"--config",config,"--sql",CORE/"sql"]
    subprocess.run([*args,"--create","Traveler","254","2","2"],input=(old+"\n").encode(),check=True)
    seed=root/"world.sqlite"
    with closing(sqlite3.connect(seed)) as db, db:
        db.execute("UPDATE everward_characters SET character_uuid=? WHERE entity_id=?", (char.uuid,char.id))
    config.write_text(config.read_text().replace("backend=sqlite\ndatabase=world.sqlite","backend=mysql"))
    env=dict(os.environ,**{"EVERWARD_MYSQL_"+k.upper():str(v) for k,v in conf.items()})
    for action in (["--migrate"],["--seed-sqlite",seed]):
        subprocess.run([*args,*action],env=env,check=True)
    migrate(folder,root/"accounts.sqlite",container)
    (folder/"domains.enabled").touch()
    settings=configuration(config)
    with patch.dict(os.environ,EVERWARD_AUTH_DIRECTORY=str(folder)):
        login=Accounts(profile)
        assert not login.owner_of(old)
        _,token=login.login("previewhost",pw)
        assert login.owner_of(token)==owner and login.inspect(token)["rank"]==3
        assert login.list_accounts()[0]["name"]=="PreviewHost"
        ticket=login.issue_operator(token)
        assert login.consume_operator(ticket) and not login.consume_operator(ticket)
        _,guest=login.register("OtherPlayer",pw)
        assert login.owner_of(guest)!=owner and login.inspect(guest)["rank"]==0
        replacement=secrets.token_urlsafe(24)
        login.change_password(guest,pw,replacement)
        assert not login.owner_of(guest)
        _,guest=login.login("OtherPlayer",replacement)
        login.manage(2,"ban")
        assert not login.owner_of(guest)
        try:
            login.manage(1,"ban")
            raise AssertionError("Last admin could be banned")
        except Refused:
            pass
        lease=login.acquire(token)
        assert login.heartbeat(lease)==owner
        try:
            login.acquire(token)
            raise AssertionError("Duplicate lease accepted")
        except Refused:
            pass
        for i in range(2):
            with saved_world(exe,settings,profile,token,"") as (q,service),RuntimeLink(q,owner,lease=lease) as link:
                assert link.enter(char.id)["position"]==[254+i,2,2]
                if i==0:
                    link.send_and_poll("check-in",dict(ref="b"*32,name="Inn"))
                else:
                    assert link.send_and_poll("home",None)["result"]["inn"]["position"]==[254,2,2]
                link.send_and_poll("track",[255,2,2])
                time.sleep(.3)
            assert service.saved
        login.release(lease)
        assert login.playtime_for(owner)>0
        login.logout(token)
        assert not login.owner_of(token) and not login.lease_owner(lease)
    assert accounts.owner_of(old)==owner and not accounts.owner_of(token)
    counts=subprocess.check_output(["docker","exec","-i",container,"sh","-c",
        'MYSQL_PWD="$(cat /run/secrets/root)" mysql -uroot -BN'],
        input=b"SELECT COUNT(*) FROM everward_logs.checkpoints; SELECT COUNT(*) FROM everward_logs.account_events;")
    saves,events=map(int,counts.split())
    assert saves==2 and events>=4
    print("Split auth, login policy, leases, world saves, reconnect and baseline isolation passed")


if __name__=="__main__":
    name="ew-split-test-"+secrets.token_hex(8)
    with tempfile.TemporaryDirectory() as temp:
        try:
            test(Path(sys.argv[1]).resolve(),Path(temp),name)
        finally:
            subprocess.run(["docker","stop",name],timeout=45)
