"""Sign in through the local Python account service for one native CLI request.

Run python -B tools/character.py to list your characters. The helper prefers
configs/phase9.local.conf and falls back to Phase 8, 7, 6 or 5 configs for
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
QUESTS = {
    "npcs": "ID RADIUS", "talk": "ID NPC [TOPIC]", "accept": "ID NPC QUEST",
    "journal": "ID", "quest": "ID QUEST", "pin": "ID QUEST", "unpin": "ID QUEST",
    "abandon": "ID QUEST", "turn-in": "ID NPC QUEST",
}
COMMANDS = CHARACTER | COMBAT | POPULATION | TRADES | QUESTS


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
    count = len(args.arguments)
    valid = count == len(COMMANDS[args.action].split())
    if args.action == "craft":
        valid = count >= 4
    elif args.action == "talk":
        valid = count in (2, 3)
    if not valid:
        parser.error(f"Expected {args.action} {COMMANDS[args.action]}".rstrip())
    executable = CORE / ("build-win/Release/worldserver.exe" if sys.platform == "win32" else "build/worldserver")
    minimum = next(n for n, group in enumerate((CHARACTER, COMBAT, POPULATION, TRADES, QUESTS), 5)
                   if args.action in group)
    for phase in range(9, minimum-1, -1):
        config = CORE / f"configs/phase{phase}.local.conf"
        if config.exists():
            break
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
