"""Capture/compare hashes of original saves without writing to their directory."""
import argparse
import json
import os
from pathlib import Path
import winreg

from baseline import LOCAL, inventory


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--capture", action="store_true", help="Capture once; otherwise verify")
    args = parser.parse_args()
    # Do not trust the inherited LOCALAPPDATA of an agent's redirected shell.
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER,
                        r"Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders") as key:
        value, _ = winreg.QueryValueEx(key, "Local AppData")
    save_root = Path(os.path.expandvars(value)) / "HoloCure"
    if not save_root.is_dir():
        parser.error("Original save folder was not found; no capture/verification performed")
    captured = {"directory": str(save_root), "files": inventory(save_root)}
    if not captured["files"]:
        parser.error("Save folder is empty; refuse a hollow verification")
    for path in [LOCAL, *LOCAL.parents]:
        if path.exists() and (path.is_symlink() or path.is_junction()):
            parser.error("Private output must not be redirected")
    LOCAL.mkdir(exist_ok=True)
    report = LOCAL / "original-save-hashes.json"
    if args.capture:
        with report.open("x", encoding="utf-8") as stream:
            json.dump(captured, stream, indent=2)
        print(f"Captured hashes for {len(captured['files'])} original save/settings files; no save writes.")
    else:
        previous = json.loads(report.read_text(encoding="utf-8"))
        if previous != captured:
            raise SystemExit("FAIL: original save/settings files changed or directory differs")
        print(f"PASS: all {len(captured['files'])} original save/settings files are unchanged.")
    print("This detects changes; it does not establish launch isolation by itself.")


if __name__ == "__main__":
    main()
