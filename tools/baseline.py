"""Create a private rollback point for the standalone server without stopping it."""
import argparse
import datetime
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from ops.recovery import backup, check, restore  # noqa: E402


def sources():
    # The working tree includes untracked modules. Take source from disk.
    allowed = set(".py .cs .csproj .xaml .manifest .ps1 .sh .bat .md .html .css .js .ico .jpg .png "
                  ".json .toml .yml .yaml .java .lua .cpp .proto .sql .dockerignore".split())
    for name in ("server", "ops", "launcher", "tests", "tools", "docs"):
        for path in sorted((ROOT / name).rglob("*")):
            if set(path.parts) & {"bin", "obj", "__pycache__", "node_modules", ".pytest_cache", "build"}:
                continue
            if not path.is_file() or path.is_symlink() or not (path.suffix in allowed or path.name == "Dockerfile"):
                continue
            if any(key in path.name.lower() for key in ("secret", "password.json", "token.json", "credentials")):
                continue
            yield path
    yield from ROOT.glob("*.bat")
    for name in (".gitignore", "pytest.ini", "client/run-test.sh"):
        if (ROOT / name).is_file():
            yield ROOT / name


def sha(data):
    return hashlib.sha256(data).hexdigest()


def verify(folder):
    meta = json.loads((folder / "manifest.json").read_text(encoding="utf8"))
    if set(meta["databases"]) != {"terrain-world.sqlite", "accounts.sqlite"}:
        raise ValueError("Unexpected database list")
    with zipfile.ZipFile(folder / "source.zip") as archive:
        if sorted(meta["source"]) != sorted(archive.namelist()):
            raise ValueError("Source list mismatch")
        for name, digest in meta["source"].items():
            if sha(archive.read(name)) != digest:
                raise ValueError(f"Source verification failed for {name}")
    for name, state in meta["databases"].items():
        check(folder / name, state["sha256"])
    print(f"Verified {len(meta['source'])} source files and {len(meta['databases'])} database snapshots in {folder}")
    return meta


def rehearse(folder):
    meta = verify(folder)
    with tempfile.TemporaryDirectory(prefix="everward-restore-") as scratch:
        root = Path(scratch)
        with zipfile.ZipFile(folder / "source.zip") as archive:
            for name, digest in meta["source"].items():
                target = (root / name).resolve()
                if not target.is_relative_to(root):
                    raise ValueError("Unexpected archive path")
                target.parent.mkdir(exist_ok=True, parents=True)
                with target.open("xb") as stream:
                    stream.write(archive.read(name))
                if sha(target.read_bytes()) != digest:
                    raise ValueError("Source restore mismatch")
        for name, state in meta["databases"].items():
            restore(folder / name, root / name, state["sha256"])
            check(root / name, state["sha256"])
    print("Temporary restore verified and removed")


def create(folder):
    if folder.is_relative_to(ROOT):
        raise ValueError("Keep private baselines outside the repository")
    folder.mkdir(mode=0o700, parents=True, exist_ok=False)
    sources_before = {}
    with zipfile.ZipFile(folder / "source.zip", "x", zipfile.ZIP_DEFLATED) as archive:
        for path in sources():
            name = path.relative_to(ROOT).as_posix()
            data = path.read_bytes()
            archive.writestr(name, data)
            sources_before[name] = sha(data)
    databases = {}
    for name in ("terrain-world.sqlite", "accounts.sqlite"):
        databases[name] = backup(ROOT / "data/local" / name, folder / name)
    # Catalog external assets separately. Do not package installations or credentials.
    assets = {}
    for item in ["PaksList.lst", "Assets/zz_nwpreserve_storage.pak", "Assets/zz_nwpreserve_windsward.pak"]:
        path = ROOT / "client/test" / item
        if path.is_file():
            assets[item] = sha(path.read_bytes())
    meta = dict(created=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                commit=subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
                source=sources_before, databases=databases, test_client_hashes=assets)
    (folder / "manifest.json").write_text(json.dumps(meta, indent=2), encoding="utf8")
    verify(folder)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    actions = parser.add_mutually_exclusive_group()
    actions.add_argument("--verify", action="store_true")
    actions.add_argument("--rehearse", action="store_true")
    args = parser.parse_args()
    action = rehearse if args.rehearse else verify if args.verify else create
    action(args.folder.resolve())
