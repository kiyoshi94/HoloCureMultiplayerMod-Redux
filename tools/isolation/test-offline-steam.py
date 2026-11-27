"""Verify the compiled offline failure stub without loading a real Steam DLL."""
import ctypes
from pathlib import Path
import struct

ROOT = Path(__file__).resolve().parents[2]
DLL = ROOT / "local/isolation/offline-steam/steam_api64.dll"


def main():
    if not __debug__:
        raise SystemExit('FAIL: optimized Python disables safety assertions; run without -O')
    data = DLL.read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[pe:pe + 4] == b"PE\0\0"
    assert struct.unpack_from("<H", data, pe + 4)[0] == 0x8664
    optional = pe + 24
    assert struct.unpack_from("<H", data, optional)[0] == 0x20B
    assert struct.unpack_from("<I", data, optional + 16)[0] == 0, "Stub must have no entrypoint"
    assert struct.unpack_from("<II", data, optional + 112 + 8)[0] == 0, "Stub must have no imports"
    assert struct.unpack_from("<II", data, optional + 112 + 13 * 8)[0] == 0, "Stub must have no delay imports"
    assert struct.unpack_from("<II", data, optional + 112 + 9 * 8)[0] == 0, "Stub must have no TLS callbacks"
    stub = ctypes.CDLL(str(DLL))
    stub.HoloCureCoopOfflineStubVersion.restype = ctypes.c_uint
    assert stub.HoloCureCoopOfflineStubVersion() == 1
    for name in ("SteamAPI_Init", "SteamAPI_RestartAppIfNecessary"):
        function = getattr(stub, name)
        function.restype = ctypes.c_bool
        assert function(0) is False, f"{name} must report offline"
    for name in ("SteamAPI_GetHSteamPipe", "SteamAPI_GetHSteamUser"):
        assert getattr(stub, name)() == 0
    context = stub.SteamInternal_ContextInit
    context.argtypes = (ctypes.c_void_p,)
    context.restype = ctypes.c_void_p
    slot = context(None)
    assert slot, 'Steam SDK accessors require a non-null context-slot address'
    assert ctypes.c_void_p.from_address(slot).value is None, 'Offline interface must be unavailable'
    for name, args in (("SteamInternal_CreateInterface", (None,)),
                       ("SteamInternal_FindOrCreateUserInterface", (0, None)),
                       ("SteamInternal_FindOrCreateGameServerInterface", (0, None))):
        function = getattr(stub, name)
        function.restype = ctypes.c_void_p
        assert function(*args) is None
    for name, args in (("SteamAPI_Shutdown", ()), ("SteamAPI_RunCallbacks", ()),
                       ("SteamAPI_RegisterCallback", (None, 0)),
                       ("SteamAPI_UnregisterCallback", (None,)),
                       ("SteamAPI_RegisterCallResult", (None, 0)),
                       ("SteamAPI_UnregisterCallResult", (None, 0))):
        function = getattr(stub, name)
        function.restype = None
        function(*args)
    print("PASS: x64 offline stub has no entrypoint/imports; all 15 exports behave as expected.")
    print("No real Steam DLL loaded; no game launched.")


if __name__ == "__main__":
    main()
