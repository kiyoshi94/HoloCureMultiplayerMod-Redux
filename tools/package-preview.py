"""Package the ordinary preview DLL and its corresponding source; never installs."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', default='preview-build')
    parser.add_argument('--name', default='HoloCureCoop-TeamPreview-1.4.2-1')
    parser.add_argument('--release-docs', action='store_true', help='Include the player guide, cumulative changelog, credits and known issues')
    args = parser.parse_args()
    for value in (args.build, args.name):
        if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.-]{0,100}', value):
            raise RuntimeError('Use a simple build/package name')
    build = ROOT / 'local' / args.build
    identity = json.loads((build / 'build-identity.json').read_text(encoding='utf-8-sig'))
    dll = build / 'bin/HolocureMultiplayerMod.dll'
    data = dll.read_bytes()
    if identity.get('EnableCoopTestBridge') is not False or hashlib.sha256(data).hexdigest() != identity.get('sha256'):
        raise RuntimeError('Only the identified ordinary build can be packaged')
    project = ROOT / 'HolocureMultiplayerMod/HolocureMultiplayerMod'
    for name, expected in identity['source_files'].items():
        source = project / name if name.endswith('.vcxproj') else project / 'source' / name
        if hashlib.sha256(source.read_bytes()).hexdigest() != expected:
            raise RuntimeError('Source changed since this DLL was built: ' + name)
    for marker in ('COOP_TEST_ROOT', 'bridge-ready.json', 'CoopTestGuard'):
        if marker.encode() in data or marker.encode('utf-16le') in data:
            raise RuntimeError('Test helper marker in distribution DLL')
    output = ROOT / 'dist'
    output.mkdir(exist_ok=True)
    package = output / (args.name + '.zip')
    source_zip = output / (args.name + '-source.zip')
    release_docs = []
    if args.release_docs:
        release_docs = [(ROOT / 'docs/player-guide' / name, name) for name in
                        ('README.txt', 'CHANGELOG.md', 'KNOWN-ISSUES.md', 'CREDITS.md', 'SOURCE-BUILD.md')]
        for path, _ in release_docs:
            if not path.is_file():
                raise RuntimeError('Missing release document: ' + path.name)
    files = subprocess.check_output(['git', 'ls-files', '--cached', '--others', '--exclude-standard', '-z'], cwd=ROOT).decode().split('\0')
    with zipfile.ZipFile(source_zip, 'x', compression=zipfile.ZIP_DEFLATED) as archive:
        for relative in sorted(set(filter(None, files))):
            path = ROOT / relative
            if not path.is_file() or path.is_symlink() or path.is_junction() or not path.resolve().is_relative_to(ROOT):
                raise RuntimeError('Unsafe or missing source input: ' + relative)
            if any(part in ('local', 'dist', '.git', '__pycache__') for part in path.relative_to(ROOT).parts):
                raise RuntimeError('Private/generated source input refused')
            archive.write(path, relative)
    with zipfile.ZipFile(package, 'x', compression=zipfile.ZIP_DEFLATED) as archive:
        archive.write(dll, 'HolocureMultiplayerMod.dll')
        packaged_files = [(dll, 'HolocureMultiplayerMod.dll'),
                          (ROOT / 'PREVIEW.md', 'PREVIEW-NOTES.md' if args.release_docs else 'README.md'),
                          (ROOT / 'LICENSE', 'LICENSE'),
                          (ROOT / 'dependencies.lock.json', 'dependencies.lock.json'),
                          (build / 'build-identity.json', 'build-identity.json'),
                          (source_zip, 'source.zip'), *release_docs]
        for source, name in packaged_files[1:]:
            archive.write(source, name)
        if args.release_docs:
            checksums = ''.join(hashlib.sha256(path.read_bytes()).hexdigest() + '  ' + name + '\n'
                                for path, name in packaged_files)
            archive.writestr('SHA256SUMS.txt', checksums)
    print('Ordinary DLL SHA-256:', identity['sha256'])
    print('Package:', package)
    print('Source:', source_zip)


if __name__ == '__main__':
    main()
