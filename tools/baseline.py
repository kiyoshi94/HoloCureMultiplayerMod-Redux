"""Record a local game identity and prepare verified, non-launching test copies.

No network access, patching, save edits, account access, or game launches.
Private reports and game files are written only below this checkout's local/.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
LOCAL = ROOT / "local"


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inventory(folder):
    result = {}
    for path in sorted(folder.rglob("*")):
        if path.is_symlink() or path.is_junction():
            raise ValueError(f"Refusing linked path: {path}")
        if path.is_file():
            result[path.relative_to(folder).as_posix()] = sha256(path)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", required=True, type=Path)
    parser.add_argument("--steam-manifest", required=True, type=Path)
    parser.add_argument("--prepare-test-copies", action="store_true")
    args = parser.parse_args()
    game = args.game.resolve(strict=True)
    if not (game / "HoloCure.exe").is_file():
        parser.error("Game directory must contain HoloCure.exe")
    if not (game / "version.ini").is_file():
        parser.error("Game directory must contain version.ini")
    # Refuse redirected private output, including a redirected ancestor.
    for path in [LOCAL, *LOCAL.parents]:
        if path.exists() and (path.is_symlink() or path.is_junction()):
            parser.error("Private output must not be a link or junction")
    LOCAL.mkdir(exist_ok=True)
    report_path = LOCAL / "game-identity.json"
    if report_path.exists() or report_path.is_symlink():
        parser.error("Identity report already exists; archive it before a new capture")
    files_before = inventory(game)
    manifest_text = args.steam_manifest.read_text(encoding="utf-8")
    import re
    build = re.search(r'"buildid"\s+"(\d+)"', manifest_text)
    if not build:
        parser.error("Steam manifest has no buildid")
    revision = subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=ROOT, text=True
    ).strip()
    report = {
        "game_directory": str(game), "store": "Steam",
        "version_ini": (game / "version.ini").read_text(),
        "steam_build_id": build.group(1),
        "executable_sha256": files_before["HoloCure.exe"],
        "source_commit": revision, "original_files": files_before,
        "test_copies": [], "game_launched": False,
        "save_isolation": "UNVERIFIED; do not launch these copies",
    }
    if args.prepare_test_copies:
        for name in ("host", "guest"):
            target = LOCAL / "instances" / name
            if target.exists() or target.is_symlink():
                parser.error(f"Refusing to overwrite existing test copy: {target}")
        instances = LOCAL / "instances"
        if instances.is_symlink() or (instances.exists() and instances.is_junction()):
            parser.error("Instances directory must not be a link or junction")
        for name in ("host", "guest"):
            target = instances / name
            shutil.copytree(game, target)  # Real copies, never hardlinks.
            if inventory(target) != files_before:
                raise RuntimeError(f"Copy verification failed: {name}")
            report["test_copies"].append({"name": name, "hashes_match": True})
    if inventory(game) != files_before:
        raise RuntimeError("Original game files changed during preparation")
    with report_path.open("x", encoding="utf-8") as stream:
        json.dump(report, stream, indent=2)
    print("Original files unchanged; identity recorded locally.")
    print(f"Verified test copies: {len(report['test_copies'])}. No game launched.")
    print("BLOCKED: save isolation must be proven before launching.")


if __name__ == "__main__":
    main()
