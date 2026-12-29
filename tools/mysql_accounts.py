"""Storage adapter for the local account service, selected only in native mode."""
from contextlib import contextmanager
import json
from pathlib import Path
import re
import sqlite3
import threading

import pymysql


class Queries:
    """Adapt only the host account service's fixed, parameterized statements."""
    def __init__(self, connection):
        self.connection = connection

    def execute(self, sql, args=None):
        sql = sql.replace("INSERT OR REPLACE INTO login_attempts", "REPLACE INTO login_attempts")
        sql = sql.replace("owner=? COLLATE NOCASE", "LOWER(owner)=LOWER(?)")
        sql = sql.replace("owner = ? COLLATE NOCASE", "LOWER(owner)=LOWER(?)")
        sql = re.sub(r"\brank\b", "`rank`", sql)
        sql = re.sub(r":([a-z_]+)", r"%(\1)s", sql).replace("?", "%s")
        cursor = self.connection.cursor()
        cursor.execute(sql, args)
        event = {"INSERT INTO tokens": "login", "INSERT INTO game_leases": "lease_acquired",
                 "DELETE FROM game_leases WHERE lease": "lease_released",
                 "UPDATE accounts SET salt": "password_changed", "UPDATE account_policy SET `rank`": "rank_changed",
                 "UPDATE account_policy SET banned": "access_changed", "DELETE FROM tokens WHERE hash": "logout"}
        if cursor.rowcount:
            for prefix, label in event.items():
                if sql.startswith(prefix):
                    with self.connection.cursor() as audit:
                        audit.execute("INSERT INTO everward_logs.account_events(event) VALUES(%s)", (label,))
                    break
        return cursor


class Store:
    def __init__(self, directory):
        values = json.loads((Path(directory)/"auth.local.json").read_text(encoding="utf-8-sig"))
        if (set(values) != {"host","port","user","database","password"} or values["host"] != "127.0.0.1"
                or values["database"] != "everward_auth"):
            raise ValueError("Invalid local account configuration")
        self.options = values
        self.local = threading.local()

    def connect(self):
        return pymysql.connect(**self.options, connect_timeout=4, read_timeout=6, write_timeout=6,
                               autocommit=True, binary_prefix=True)

    @contextmanager
    def transaction(self):
        # Match BEGIN IMMEDIATE for concurrent registration, rate limits,
        # lease acquisition, heartbeat accounting and last-admin protection.
        try:
            with self.connect() as db:
                db.begin()
                try:
                    with db.cursor() as cursor:
                        cursor.execute("SELECT id FROM account_writer WHERE id=1 FOR UPDATE")
                        if cursor.fetchone() != (1,):
                            raise sqlite3.OperationalError("Account writer unavailable")
                    yield Queries(db)
                    db.commit()
                except BaseException:
                    db.rollback()
                    raise
        except pymysql.MySQLError:
            raise sqlite3.OperationalError("Account database unavailable") from None

    def read(self, sql, params):
        try:
            if not hasattr(self.local, "reader"):
                self.local.reader = self.connect()
            with Queries(self.local.reader).execute(sql, params) as cursor:
                return cursor.fetchone()
        except pymysql.MySQLError:
            if hasattr(self.local, "reader"):
                del self.local.reader
            return None
