"""Sign in through the local Python account service for one native CLI request."""
import argparse
import getpass
from pathlib import Path
import subprocess
import sys
import warnings

CORE = Path(__file__).resolve().parents[1]
COMMANDS = ("characters", "create", "profile", "inventory", "bag-move", "equip", "unequip",
            "spend", "respec", "grant-item", "grant-xp", "body", "walk", "jump")


def request(service, executable, config, action, arguments, name, password):
    _, token = service.login(name, password, dashboard=True)
    try:
        command = [executable, "--config", config, "--sql", CORE / "sql", "--" + action, *arguments]
        return subprocess.run(command, cwd=CORE, input=(token + "\n").encode("ascii"), check=False).returncode
    finally:
        service.logout(token)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=COMMANDS, nargs="?", default="characters")
    parser.add_argument("arguments", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    executable = CORE / ("build-win/Release/worldserver.exe" if sys.platform == "win32" else "build/worldserver")
    config = CORE / "configs/phase5.local.conf"
    service_file = CORE.parent / "server/accounts.py"
    if not all(path.is_file() for path in (service_file, config, executable)):
        parser.error("Needs the parent server checkout, phase5.local.conf and a native Release build")
    sys.path.insert(0, str(CORE.parent))
    from server.accounts import Accounts, Refused

    service = Accounts()
    paths = []
    for line in config.read_text(encoding="utf-8-sig").splitlines():
        key, sep, value = line.partition("=")
        if sep and key.strip() == "accounts":
            paths.append((config.parent / value.strip()).resolve())
    if paths != [service.path.resolve()] or not service.path.is_file():
        parser.error("Expected the parent project's existing local account store")
    if not sys.stdin.isatty():
        parser.error("Sign in from an interactive terminal")
    name = input("Launcher account name > ").strip()
    warnings.simplefilter("error", getpass.GetPassWarning)
    try:
        return request(service, executable, config, args.action, args.arguments, name, getpass.getpass())
    except Refused as error:
        parser.error(str(error))


if __name__ == "__main__":
    sys.exit(main())
