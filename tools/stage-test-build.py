"""Verify and deploy an opt-in bridge build only to inactive private test copies."""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import shutil
import uuid

from baseline import sha256

ROOT = Path(__file__).resolve().parents[1]
LOCAL = ROOT / 'local'
spec = importlib.util.spec_from_file_location('archive', ROOT / 'tools/archive-test-run.py')
archive = importlib.util.module_from_spec(spec)
spec.loader.exec_module(archive)
require = archive.require


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', help='Build directory name below ignored local/')
    parser.add_argument('seats', nargs='+', choices=('host', 'guest'))
    args = parser.parse_args()
    require(re.fullmatch('[a-z0-9][a-z0-9-]{0,63}', args.build), 'Invalid build name')
    build = LOCAL / args.build
    archive.unlinked(build)
    identity = json.loads((build / 'build-identity.json').read_text())
    source = build / 'bin/HolocureMultiplayerMod.dll'
    require(identity.get('EnableCoopTestBridge') is True and sha256(source) == identity.get('sha256'),
            'Opt-in artifact identity mismatch')
    game = json.loads((LOCAL / 'game-identity.json').read_text())
    verified = json.loads((LOCAL / 'runtime-install-verification.json').read_text())
    for seat in args.seats:
        root = LOCAL / 'instances' / seat
        archive.unlinked(root)
        archive.require_inactive(root)
        require((root / '.coop-test-instance').read_text().strip() == 'HoloCureCoop-Test-v1', 'Missing private marker')
        previous = json.loads((root / 'test-profile-manifest.json').read_text())
        for name, key in (('steam_api64.dll', 'offline_stub_sha256'),
                          ('mods/aurie/00_CoopTestGuard.dll', 'native_guard_sha256'),
                          ('mods/aurie/HolocureMultiplayerMod.dll', 'test_mod_sha256')):
            require(sha256(root / name) == previous.get(key), f'{seat}: current component identity mismatch')
        install = next(item for item in verified['instances'] if item['name'] == seat)
        require(sha256(root / 'HoloCure.exe') == install['executable_sha256'], 'Private executable changed since loader verification')
        for name, expected in game['original_files'].items():
            if name not in ('HoloCure.exe', 'steam_api64.dll'):
                require(sha256(root / name) == expected, f'{seat}: copied game asset changed')
        for name in ('guard-ready.json', 'bridge-ready.json', 'state.json', 'command.json', 'protected-result.txt'):
            require(not (root / name).exists(), f'{seat}: archive previous evidence before staging')
        backup = LOCAL / 'backups' / (args.build + '-' + seat + '-' + uuid.uuid4().hex[:8])
        backup.mkdir(parents=True)
        shutil.copy2(root / 'mods/aurie/HolocureMultiplayerMod.dll', backup / 'HolocureMultiplayerMod.dll')
        shutil.copy2(root / 'test-profile-manifest.json', backup / 'test-profile-manifest.json')
        shutil.copy2(build / 'build-identity.json', backup / 'incoming-build-identity.json')
        shutil.copy2(source, root / 'mods/aurie/HolocureMultiplayerMod.dll')
        previous['test_mod_sha256'] = identity['sha256']
        previous['staged_build'] = args.build
        for entry in previous.get('source_files', []):
            entry['sha256'] = sha256(ROOT / 'HolocureMultiplayerMod/HolocureMultiplayerMod/source' / entry['name'])
        (root / 'test-profile-manifest.json').write_text(json.dumps(previous, indent=2), encoding='utf-8')
        print(f'{seat}: verified test assets/components, backed up and staged {args.build}; no launch.')


if __name__ == '__main__':
    try:
        main()
    except Exception as error:
        print(f'FAIL: {error}')
        raise SystemExit(1)
