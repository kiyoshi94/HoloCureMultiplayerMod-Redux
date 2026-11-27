"""Archive generated evidence in an inactive private game copy, retaining its saves.

Never accepts original game/save paths and never terminates processes.
"""
import argparse
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
LOCAL = ROOT / 'local'


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def unlinked(path):
    for parent in (path, *path.parents):
        require(not parent.is_symlink() and not parent.is_junction(), 'Redirected private path refused')


def require_inactive(root):
    state_file = next((root / name for name in ('state.json', 'bridge-ready.json', 'guard-ready.json')
                       if (root / name).exists()), None)
    if state_file is None:
        checked = subprocess.run([str(LOCAL / 'isolation-build/restricted_launcher.exe'),
                                  '--preflight-only', str(root)], capture_output=True, text=True, timeout=10)
        require(checked.returncode == 0, 'Cannot establish inactive root; native preflight refused')
        return
    pid = json.loads(state_file.read_text(encoding='utf-8-sig')).get('pid')
    require(type(pid) is int and pid > 0, 'Cannot establish prior process identity')
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.QueryFullProcessImageNameW.argtypes = (wintypes.HANDLE, wintypes.DWORD,
                                                wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD))
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    kernel.GetExitCodeProcess.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD))
    handle = kernel.OpenProcess(0x1000, False, pid)
    if not handle:
        require(ctypes.get_last_error() == 87, 'Process state is unverifiable; archive from permitted controller context')
        return
    try:
        code = wintypes.DWORD()
        require(kernel.GetExitCodeProcess(handle, ctypes.byref(code)), 'Cannot read prior process status')
        if code.value != 259:
            return
        name = ctypes.create_unicode_buffer(32768)
        size = wintypes.DWORD(len(name))
        require(kernel.QueryFullProcessImageNameW(handle, 0, name, ctypes.byref(size)), 'Cannot read active process image')
        require(Path(name.value).resolve() != root / 'HoloCure.exe', 'Private game is still running; no files moved')
    finally:
        kernel.CloseHandle(handle)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('seat', choices=('host', 'guest'))
    parser.add_argument('label')
    args = parser.parse_args()
    require(re.fullmatch('[a-z0-9][a-z0-9-]{0,63}', args.label), 'Use a short alphanumeric archive label')
    root = LOCAL / 'instances' / args.seat
    destination = LOCAL / 'game-runs' / (args.seat + '-' + args.label)
    unlinked(root)
    unlinked(destination)
    require(root.resolve(strict=True) == root and destination.resolve().is_relative_to(LOCAL), 'Private path mismatch')
    require((root / '.coop-test-instance').read_text().strip() == 'HoloCureCoop-Test-v1', 'Missing private marker')
    require(not destination.exists(), 'Archive exists; refusing to overwrite evidence')
    for path in root.rglob('*'):
        unlinked(path)
    require_inactive(root)
    destination.mkdir(parents=True)
    names = ['Logs', 'aurie.log', 'guard-ready.json', 'bridge-ready.json', 'state.json',
             'command.json', 'protected-result.txt', 'native-first-chance.log', 'startup.png',
             'startup-images', 'name-confirm-inspect.json', 'post-display-inspect.json',
             'state.json.tmp', 'bridge-ready.json.tmp', 'command-results']
    names += [path.name for path in root.glob('debug-crash-*') if path.is_file()]
    for name in names:
        source = root / name
        if source.exists():
            require(source.resolve().is_relative_to(root) and (destination / name).resolve().is_relative_to(destination),
                    'Archive move escaped private root')
            shutil.move(str(source), destination / name)
    if (root / 'profile').exists():
        shutil.copytree(root / 'profile', destination / 'profile-backup')
    if (root / 'test-profile-manifest.json').exists():
        shutil.copy2(root / 'test-profile-manifest.json', destination / 'test-profile-manifest.json')
    components = destination / 'components'
    components.mkdir()
    for relative in ('mods/aurie/HolocureMultiplayerMod.dll', 'mods/aurie/00_CoopTestGuard.dll', 'steam_api64.dll'):
        source = root / relative
        if source.exists():
            shutil.copy2(source, components / source.name)
    print(f'Archived inactive {args.seat} evidence; private profile retained. Originals were not accessed.')
    print(destination)


if __name__ == '__main__':
    try:
        main()
    except Exception as error:
        print(f'FAIL: {error}')
        raise SystemExit(1)
