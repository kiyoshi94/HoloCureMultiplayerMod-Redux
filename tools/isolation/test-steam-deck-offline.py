"""Exercise the pinned game extension's Steam Deck query against the offline stub.

Regression for the observed Steamworks_x64.dll+0x1f3fd null-context fault.
Does not launch HoloCure or initialize a real Steam SDK.
"""
import argparse
import ctypes
from ctypes import wintypes
from pathlib import Path
import struct

ROOT = Path(__file__).resolve().parents[2]


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stub', type=Path, default=ROOT / 'local/isolation/offline-steam/steam_api64.dll')
    args = parser.parse_args()
    stub_path = args.stub.resolve(strict=True)
    # All accepted stubs are workspace-owned candidates or retained regression twins.
    require(stub_path.is_relative_to(ROOT / 'local'), 'Stub must be in private workspace')
    data = stub_path.read_bytes()
    pe = struct.unpack_from('<I', data, 60)[0]
    optional = pe + 24
    require(data[pe:pe + 4] == b'PE\0\0' and struct.unpack_from('<H', data, pe + 4)[0] == 0x8664, 'Invalid x64 stub')
    require(struct.unpack_from('<I', data, optional + 16)[0] == 0, 'Stub must have no entrypoint')
    for directory in (1, 9, 13):
        require(struct.unpack_from('<II', data, optional + 112 + directory * 8) == (0, 0),
                'Stub must have no import/TLS/delay-import directory')
    stub = ctypes.CDLL(str(stub_path), winmode=0x100 | 0x800)
    context = stub.SteamInternal_ContextInit
    context.argtypes = (ctypes.c_void_p,)
    context.restype = ctypes.c_void_p
    slot = context(None)
    require(slot and ctypes.c_void_p.from_address(slot).value is None,
            'Regression: SDK accessor context must point to a null interface slot')

    extension = ctypes.CDLL(str(ROOT / 'local/instances/host/Steamworks_x64.dll'), winmode=0x100 | 0x800)
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.GetModuleHandleW.argtypes = (wintypes.LPCWSTR,)
    kernel.GetModuleHandleW.restype = wintypes.HMODULE
    kernel.GetModuleFileNameW.argtypes = (wintypes.HMODULE, wintypes.LPWSTR, wintypes.DWORD)
    module = kernel.GetModuleHandleW('steam_api64.dll')
    loaded = ctypes.create_unicode_buffer(32768)
    require(module and kernel.GetModuleFileNameW(module, loaded, len(loaded)) and
            Path(loaded.value).resolve() == stub_path, 'Extension did not resolve the private stub')

    # Pinned extension disassembly and the SDK header establish this 16-byte ABI.
    class RValue(ctypes.Structure):
        _fields_ = [('real', ctypes.c_double), ('flags', ctypes.c_int), ('kind', ctypes.c_int)]

    require(ctypes.sizeof(RValue) == 16 and RValue.kind.offset == 12, 'Unexpected result ABI')
    query = getattr(extension, '?steam_utils_is_steam_running_on_steam_deck@@YAXAEAURValue@@PEAVCInstance@@1HPEAU1@@Z')
    query.argtypes = (ctypes.POINTER(RValue), ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p)
    query.restype = None
    result = RValue(3.5, 0, 0)
    query(ctypes.byref(result), None, None, 0, None)
    require(result.kind == 13 and result.real == 0.0, 'Actual extension did not return offline false')
    print('PASS: actual Steam Deck extension query returns false using the private offline context slot.')
    print('No Steam SDK initialization or HoloCure launch performed.')


if __name__ == '__main__':
    try:
        main()
    except Exception as error:
        print(f'FAIL: {error}')
        raise SystemExit(1)
