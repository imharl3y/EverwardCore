"""Sign in through the local Python account service for one native CLI request.

Run python -B tools/character.py to list your characters. The helper prefers
configs/phase8.local.conf and falls back to Phase 7, 6 or 5 configs for
earlier actions. It prompts for credentials in your terminal and passes the
one-request session token to worldserver on standard input.

For example, python -B tools/character.py mastery 1 24 lists the first
equipped weapon's progress and available nodes for character 1. Combat uses
weapon slots 24 and 25, bar indices 0 through 2 and attack kinds light,
heavy or charged. Use node 0 with bind to clear a slot. The grant-item,
grant-xp, spawn-enemy and enemy commands require rank 3.
"""
import argparse
import getpass
from pathlib import Path
import subprocess
import sys
import warnings

CORE = Path(__file__).resolve().parents[1]
CHARACTER = {
    "characters": "", "create": "NAME X Y Z", "profile": "ID", "inventory": "ID",
    "bag-move": "ID FROM TO COUNT UUID", "equip": "ID BAG SLOT UUID", "unequip": "ID SLOT UUID",
    "spend": "ID ATTRIBUTE COUNT", "respec": "ID", "grant-item": "ID DEFINITION COUNT",
    "grant-xp": "ID AMOUNT", "body": "ID", "walk": "ID VX VY TICKS", "jump": "ID VX VY TICKS",
}
COMBAT = {
    "combat": "ID", "mastery": "ID SLOT", "learn": "ID SLOT NODE", "bind": "ID SLOT INDEX NODE",
    "attack": "ID TARGET SLOT KIND", "cast": "ID TARGET SLOT INDEX", "respawn": "ID",
    "spawn-enemy": "ID BASE LV X Y Z", "enemy": "ID",
}
POPULATION = {"enter": "ID", "leave": "ID", "population": "ID", "loot": "ID", "pickup": "ID BAG"}
TRADES = {
    "resources": "ID RADIUS", "gather": "ID NODE", "activity": "ID", "cancel": "ID",
    "trades": "ID", "waters": "ID", "fish": "ID X Y", "stations": "ID RADIUS",
    "recipes": "ID STATION", "recipe": "ID RECIPE", "craft": "ID STATION RECIPE COUNT [CHOICES...]",
    "sheds": "ID RADIUS", "storage": "ID KEY", "deposit": "ID KEY SLOT COUNT UUID",
    "withdraw": "ID KEY SLOT COUNT UUID",
}
COMMANDS = CHARACTER | COMBAT | POPULATION | TRADES


def request(service, executable, config, action, arguments, name, password):
    _, token = service.login(name, password, dashboard=True)
    try:
        command = [executable, "--config", config, "--sql", CORE / "sql", "--" + action, *arguments]
        return subprocess.run(command, cwd=CORE, input=(token + "\n").encode("ascii"), check=False).returncode
    finally:
        service.logout(token)


def main():
    actions = "\n".join(f"  {name:16} {args}".rstrip() for name, args in COMMANDS.items())
    parser = argparse.ArgumentParser(description=__doc__, epilog=actions,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("action", choices=COMMANDS, nargs="?", default="characters", metavar="ACTION")
    parser.add_argument("arguments", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if (len(args.arguments) < 4 if args.action == "craft" else len(args.arguments) != len(COMMANDS[args.action].split())):
        parser.error(f"Expected {args.action} {COMMANDS[args.action]}".rstrip())
    executable = CORE / ("build-win/Release/worldserver.exe" if sys.platform == "win32" else "build/worldserver")
    config = CORE / "configs/phase8.local.conf"
    if not config.exists() and args.action not in TRADES:
        config = CORE / "configs/phase7.local.conf"
    if not config.exists() and args.action not in POPULATION | TRADES:
        config = CORE / "configs/phase6.local.conf"
    if not config.exists() and args.action in CHARACTER:
        config = CORE / "configs/phase5.local.conf"
    service_file = CORE.parent / "server/accounts.py"
    if not all(path.is_file() for path in (service_file, config, executable)):
        parser.error(f"Needs the parent server checkout, {config.name} and a native Release build")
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
