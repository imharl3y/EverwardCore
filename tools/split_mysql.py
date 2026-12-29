"""Offline, one-time split of a migrated local EverwardCore MySQL 8.4 world."""
import argparse
from contextlib import closing
import json
from pathlib import Path
import secrets
import sqlite3
import subprocess
import time

import pymysql

ROOT = Path(__file__).resolve().parents[1]
TABLES = ("characters items mastery vitals cooldowns trades recipes storage journals quests "
          "quest_tasks achievements standing").split()


def migrate(directory, accounts, container):
    base = json.loads((directory/"connection.local.json").read_text(encoding="utf-8-sig"))
    if base["database"] != "everward_world" or base["host"] != "127.0.0.1":
        raise ValueError("Expected the local EverwardCore world")

    def admin(sql):
        args = ["docker","exec","-i",container,"sh","-c",
                'MYSQL_PWD="$(cat /run/secrets/root)" mysql -uroot -BN']
        result = subprocess.run(args,input=sql,text=True,capture_output=True,timeout=60)
        if result.returncode:
            # SQL errors can include literals. Never echo the statement.
            raise RuntimeError("Administrative SQL failed. Check the server and schema before retrying.")
        return result.stdout.strip()

    with closing(sqlite3.connect(accounts.resolve().as_uri()+"?mode=ro",uri=True)) as source:
        source.execute("BEGIN")
        if source.execute("SELECT 1 FROM game_leases WHERE expires_at>?",(time.time(),)).fetchone():
            raise ValueError("Wait for the last active launcher lease to end")
        users = source.execute("SELECT id,name,owner,salt,hash,created_at FROM accounts ORDER BY id").fetchall()
        policy = source.execute("SELECT account,rank,banned,suspended_until,playtime FROM account_policy ORDER BY account").fetchall()
        if not users or [x[0] for x in users] != [x[0] for x in policy]:
            raise ValueError("Expected a policy for every imported account")
    bindings = {row[2]:f"{row[0]}:{row[5]}" for row in users}
    file = directory/"auth.local.json"
    with pymysql.connect(**base,autocommit=True) as db, db.cursor() as cur:
        cur.execute("SELECT @@server_uuid")
        if cur.fetchone()[0] != admin("SELECT @@server_uuid;"):
            raise ValueError("Wrong database container")
        cur.execute("SELECT COUNT(*) FROM everward_migrations")
        if cur.fetchone()[0] != 28:
            raise ValueError("Expected the Phase 9 world schema")
        cur.execute("SELECT COUNT(*) FROM everward_participants")
        if cur.fetchone()[0]:
            raise ValueError("World must be offline")
        cur.execute("SHOW TABLES")
        world = {r[0] for r in cur}
        names = {"everward_"+t for t in TABLES}
        if not names.issubset(world):
            raise ValueError("Expected a complete unsplit world")
        cur.execute("SELECT owner_key,account_ref FROM everward_characters")
        if any(bindings.get(key)!=ref for key,ref in cur):
            raise ValueError("Character binding mismatch")
        if admin("SELECT COUNT(*) FROM information_schema.tables WHERE table_schema IN "
                 "('everward_characters','everward_auth','everward_logs');") != "0" or file.exists():
            raise ValueError("Target domains already exist. Refusing to merge.")
        counts = {}
        for table in names:
            cur.execute("SELECT COUNT(*) FROM "+table)
            counts[table] = cur.fetchone()[0]
        auth = dict(base, user="everward_login",database="everward_auth",password=secrets.token_hex(32))
        with file.open("x", encoding="utf8") as out:
            json.dump(auth,out)
        admin("CREATE USER 'everward_login'@'%' IDENTIFIED BY '"+auth["password"]+"';\n"+
              (ROOT/"sql/domains/001_structure.sql").read_text(encoding="utf8"))
        with pymysql.connect(**auth,binary_prefix=True) as login, login.cursor() as writer:
            writer.executemany("INSERT INTO accounts VALUES(%s,%s,%s,%s,%s,%s)",users)
            writer.executemany("INSERT INTO account_policy VALUES(%s,%s,%s,%s,%s)",policy)
            for table, original in (("accounts", users),("account_policy", policy)):
                writer.execute("SELECT * FROM "+table+" ORDER BY 1")
                if list(writer.fetchall()) != original:
                    raise RuntimeError("Account import verification failed")
            login.commit()
        # All tables stay on the same InnoDB server. One atomic rename moves
        # the original objects together and preserves foreign key references.
        admin("RENAME TABLE "+", ".join(f"everward_world.{t} TO everward_characters.{t}" for t in sorted(names))+";")
        for table in names:
            cur.execute("SELECT COUNT(*) FROM everward_characters."+table)
            if cur.fetchone()[0] != counts[table]:
                raise RuntimeError("Character count changed during split")
        print(f"Verified {len(users)} account bindings and {len(names)} moved tables. Existing tokens were not imported.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--accounts", type=Path, required=True)
    parser.add_argument("--directory",type=Path,default=ROOT/"var/mysql")
    parser.add_argument("--container",default="everwardcore-world-mysql-1")
    args = parser.parse_args()
    migrate(args.directory,args.accounts,args.container)
