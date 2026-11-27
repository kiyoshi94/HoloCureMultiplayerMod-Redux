"""Verify staged Aurie test copies without launching or changing game files.

Writes one private, exclusive-create report. This verifies installation integrity,
not runtime compatibility, save isolation, or Steam isolation.
"""
import hashlib
import json
import ntpath
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
LOCAL = ROOT / "local"
REPORT = LOCAL / "runtime-install-verification.json"
PLUGINS = ("YYToolkit.dll", "CallbackManagerMod.dll", "HoloCureMenuMod.dll",
           "HolocureMultiplayerMod.dll")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unlinked(path):
    for candidate in (path, *path.parents):
        require(not candidate.is_symlink() and not candidate.is_junction(),
                "Redirected path refused")


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inventory(folder):
    unlinked(folder)
    require(folder.is_dir(), "Expected directory missing")
    files = {}
    for path in sorted(folder.rglob("*")):
        require(not path.is_symlink() and not path.is_junction(),
                "Redirected inventory entry refused")
        if path.is_file():
            files[path.relative_to(folder).as_posix()] = sha256(path)
    return files


def parse_aurie_pe(data):
    """Validate bounded PE headers/sections and locate file-backed Aurie entrypoint."""
    def read(fmt, offset):
        size = struct.calcsize(fmt)
        require(0 <= offset <= len(data) - size, "Truncated PE structure")
        return struct.unpack_from(fmt, data, offset)

    require(data[:2] == b"MZ", "Missing DOS signature")
    pe, = read("<I", 60)
    require(data[pe:pe + 4] == b"PE\0\0", "Missing PE signature")
    machine, count = read("<HH", pe + 4)
    require(machine == 0x8664, "PE is not x64")
    optional_size, = read("<H", pe + 20)
    optional = pe + 24
    require(optional_size >= 112 and optional + optional_size <= len(data),
            "Truncated PE optional header")
    magic, = read("<H", optional)
    require(magic == 0x20B, "PE is not PE32+")
    entry, = read("<I", optional + 16)
    table = optional + optional_size
    require(0 < count <= 96 and table + count * 40 <= len(data),
            "Invalid PE section table")
    sections = []
    for index in range(count):
        offset = table + index * 40
        name = data[offset:offset + 8].rstrip(b"\0")
        virtual_size, address, raw_size, raw_offset = read("<IIII", offset + 8)
        flags, = read("<I", offset + 36)
        require(raw_offset <= len(data) and raw_size <= len(data) - raw_offset,
                "Truncated PE section data")
        if name == b".aurie":
            sections.append((virtual_size, address, raw_size, raw_offset, flags))
    require(len(sections) == 1, "Expected exactly one .aurie section")
    virtual_size, address, raw_size, raw_offset, flags = sections[0]
    require(address <= entry < address + virtual_size and
            entry - address < raw_size, "Entrypoint is outside file-backed .aurie")
    require(flags & 0x20000000, "Aurie section is not executable")
    payload = data[raw_offset:raw_offset + raw_size]
    paths = []
    for match in re.finditer(rb"(?:[\x20-\x7e]\x00){8,}", payload):
        value = match.group().decode("utf-16le")
        if "auriecore.dll" in value.lower():
            paths.append(value)
    return {"machine": "x64", "entrypoint_rva": entry,
            "aurie_section_rva": address, "aurie_section_bytes": raw_size,
            "embedded_core_paths": paths}


def parser_regressions():
    """Small in-memory PE fixtures; never mutate a staged executable."""
    data = bytearray(1024)
    data[:2] = b"MZ"
    struct.pack_into("<I", data, 60, 128)
    data[128:132] = b"PE\0\0"
    struct.pack_into("<HH", data, 132, 0x8664, 1)
    struct.pack_into("<H", data, 148, 240)
    struct.pack_into("<H", data, 152, 0x20B)
    struct.pack_into("<I", data, 168, 0x1000)
    data[392:400] = b".aurie\0\0"
    struct.pack_into("<IIII", data, 400, 512, 0x1000, 512, 512)
    struct.pack_into("<I", data, 428, 0x60000020)
    parse_aurie_pe(data)
    bad = [data[:32], data[:160], data[:410], data[:-1]]
    for offset, fmt, value in ((132, "<H", 0x14C), (168, "<I", 0x2000),
                               (412, "<I", 4096)):
        copy = bytearray(data)
        struct.pack_into(fmt, copy, offset, value)
        bad.append(copy)
    for fixture in bad:
        try:
            parse_aurie_pe(fixture)
        except ValueError:
            continue
        raise AssertionError("Malformed PE fixture was accepted")
    return {"valid_fixture_accepted": True, "malformed_fixtures_rejected": len(bad)}


def verify_instance(name, original, original_directory, assets):
    folder = LOCAL / "instances" / name
    actual = inventory(folder)
    expected_added = {"HoloCure.exe.before-aurie": original["HoloCure.exe"],
                      "mods/AurieCore.dll": assets["AurieCore.dll"]["sha256"]}
    expected_added.update({f"mods/aurie/{plugin}": assets[plugin]["sha256"]
                           for plugin in PLUGINS})
    expected = dict(original)
    expected.update(expected_added)
    require(set(actual) == set(expected), "Test copy has missing or unexpected files")
    for relative, digest in expected.items():
        if relative != "HoloCure.exe":
            require(actual[relative] == digest, "Test copy file hash mismatch")
    require(actual["HoloCure.exe"] != original["HoloCure.exe"],
            "Test executable has not been patched")
    data = (folder / "HoloCure.exe").read_bytes()
    pe = parse_aurie_pe(data)
    expected_core = str(folder / "mods" / "AurieCore.dll")
    paths = pe["embedded_core_paths"]
    require(len(paths) == 1 and
            ntpath.normcase(ntpath.normpath(paths[0])) ==
            ntpath.normcase(ntpath.normpath(expected_core)),
            "Embedded core path does not target its own private copy")
    source_path = str(original_directory)
    require(source_path.lower().encode("utf-8") not in data.lower() and
            source_path.lower().encode("utf-16le") not in data.lower(),
            "Patched executable contains original install path")
    return {"name": name, "file_manifest_verified": True,
            "original_backup_verified": True, "dependency_hashes_verified": True,
            "changed_original_files": ["HoloCure.exe"],
            "added_files": sorted(expected_added), "executable_sha256": actual["HoloCure.exe"],
            "pe": pe}


def main():
    unlinked(LOCAL)
    require(not REPORT.exists() and not REPORT.is_symlink(),
            "Verification report already exists; refusing to overwrite")
    identity = json.loads((LOCAL / "game-identity.json").read_text())
    lock = json.loads((ROOT / "dependencies.lock.json").read_text())
    assets = {asset["name"]: asset for asset in lock["assets"]}
    original = identity["original_files"]
    require(original["HoloCure.exe"] == identity["executable_sha256"],
            "Identity executable hashes disagree")
    original_directory = Path(identity["game_directory"])
    report = {"scope": "Static runtime installation integrity only",
              "game_launched": False, "runtime_compatibility": "UNVERIFIED",
              "save_isolation": "UNVERIFIED", "steam_isolation": "UNVERIFIED",
              "instances": []}
    try:
        report["parser_regressions"] = parser_regressions()
        require(inventory(original_directory) == original,
                "Original install manifest changed")
        report["original_install_unchanged_before"] = True
        for name in ("host", "guest"):
            report["instances"].append(verify_instance(name, original, original_directory, assets))
        require(inventory(original_directory) == original,
                "Original install manifest changed during verification")
        report["original_install_unchanged_after"] = True
        report["passed"] = True
    except (ValueError, OSError, KeyError) as exc:
        report["passed"] = False
        report["private_error"] = str(exc)
    with REPORT.open("x", encoding="utf-8") as stream:
        json.dump(report, stream, indent=2)
        stream.write("\n")
    if not report["passed"]:
        print("FAIL: installation integrity check; details recorded in private report.")
        return 1
    print("PASS: original install unchanged; host and guest runtime manifests verified.")
    print("PASS: x64 Aurie entrypoints, private core paths, backups and locked DLL hashes.")
    print("PASS: seven malformed PE fixtures rejected in memory. No game launched.")
    print("BLOCKED: save/Steam isolation and runtime compatibility remain unverified.")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError, KeyError, json.JSONDecodeError):
        print("FAIL: verification prerequisites unavailable; no game launched.")
        sys.exit(1)
