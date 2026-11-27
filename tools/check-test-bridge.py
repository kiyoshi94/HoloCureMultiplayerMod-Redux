"""Check a running, already-isolated test build; never launches processes.

Waits for current-process readiness and advancing heartbeats, tests command
rejection and a state snapshot, then asks this verified test process to quit.
"""
import argparse
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
LOCAL = ROOT / "local"


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def read(path):
    require(not path.is_symlink() and not path.is_junction(), "Redirected evidence refused")
    # The game atomically replaces state files. Delete sharing lets an old read
    # finish without blocking that replacement and aborting the test process.
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateFileW.argtypes = (wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                                  ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE)
    kernel.CreateFileW.restype = wintypes.HANDLE
    kernel.GetFileSizeEx.argtypes = (wintypes.HANDLE, ctypes.POINTER(ctypes.c_longlong))
    kernel.ReadFile.argtypes = (wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
                               ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p)
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    kernel.GetFileInformationByHandleEx.argtypes = (wintypes.HANDLE, ctypes.c_int,
                                                   ctypes.c_void_p, wintypes.DWORD)
    handle = kernel.CreateFileW(str(path), 0x80000000, 1 | 2 | 4, None, 3, 0x00200000, None)
    if handle == ctypes.c_void_p(-1).value:
        error = ctypes.get_last_error()
        if error in (2, 3):
            raise FileNotFoundError(path)
        raise ctypes.WinError(error)
    try:
        attributes = (wintypes.DWORD * 2)()
        require(kernel.GetFileInformationByHandleEx(handle, 9, attributes, ctypes.sizeof(attributes)) and
                not attributes[0] & (0x400 | 0x10), 'Redirected/directory evidence refused')
        size = ctypes.c_longlong()
        require(kernel.GetFileSizeEx(handle, ctypes.byref(size)) and 0 <= size.value <= 1024 * 1024,
                'Evidence file size is invalid')
        buffer = ctypes.create_string_buffer(size.value)
        count = wintypes.DWORD()
        require(kernel.ReadFile(handle, buffer, size.value, ctypes.byref(count), None) and count.value == size.value,
                'Evidence read was incomplete')
        return json.loads(buffer.raw.decode('utf-8-sig'))
    finally:
        kernel.CloseHandle(handle)


def process_matches(pid, root):
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.QueryFullProcessImageNameW.argtypes = (wintypes.HANDLE, wintypes.DWORD,
                                                wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD))
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    kernel.GetExitCodeProcess.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD))
    handle = kernel.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        return False
    try:
        name = ctypes.create_unicode_buffer(32768)
        size = wintypes.DWORD(len(name))
        exit_code = wintypes.DWORD()
        return (kernel.QueryFullProcessImageNameW(handle, 0, name, ctypes.byref(size)) and
                kernel.GetExitCodeProcess(handle, ctypes.byref(exit_code)) and
                exit_code.value == 259 and Path(name.value).resolve() == root / "HoloCure.exe")
    finally:
        kernel.CloseHandle(handle)


def validate(state, guard, ready, expected_pid):
    require(all(item.get("pid") == expected_pid for item in (state, guard, ready)), "Stale process evidence")
    require(guard.get("restricted") is True and guard.get("offline_stub") == 1 and
            guard.get("native_folders_checked") is True, "Native guard is not ready")
    require(ready.get("test_build") is True and ready.get("hooks_ready") is True and
            ready.get("isSteamInitialized") is False, "Test hooks are not ready")
    require(state.get("test_build") is True and state.get("hooks_ready") is True and
            state.get("isSteamInitialized") is False, "Invalid test state")
    require(type(state.get("frame")) is int and state["frame"] > 0 and
            type(state.get("heartbeat_ms")) is int and state["heartbeat_ms"] >= 0,
            "No measured game heartbeat")


def poll(operation, timeout):
    until = time.monotonic() + timeout
    while True:
        try:
            result = operation()
            if result is not None:
                return result
        except (FileNotFoundError, json.JSONDecodeError):
            pass
        if time.monotonic() >= until:
            raise TimeoutError("Test bridge did not produce the required evidence")
        time.sleep(0.1)


def command(root, sequence, verb):
    temporary = root / ("command-" + uuid.uuid4().hex + ".tmp")
    with temporary.open("x", encoding="utf-8") as stream:
        json.dump({"sequence": sequence, "verb": verb}, stream)
    deadline = time.monotonic() + 1
    while True:
        try:
            temporary.replace(root / "command.json")
            return
        except OSError as error:
            if getattr(error, 'winerror', None) not in (5, 32, 33) or time.monotonic() >= deadline:
                raise
            time.sleep(.005)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--timeout", type=float, default=30)
    args = parser.parse_args()
    root = args.root.resolve(strict=True)
    require(root.is_relative_to(LOCAL.resolve()), "Only private workspace roots are accepted")
    for path in (root, *root.parents):
        require(not path.is_symlink() and not path.is_junction(), "Redirected test root refused")
    require((root / ".coop-test-instance").read_text().strip() == "HoloCureCoop-Test-v1", "Missing instance marker")

    def sample():
        require(process_matches(args.pid, root), "Expected test game is not alive at its private path")
        state, guard, ready = (read(root / name) for name in
                               ("state.json", "guard-ready.json", "bridge-ready.json"))
        validate(state, guard, ready, args.pid)
        return state

    first = poll(sample, args.timeout)

    def advanced():
        state = sample()
        return state if (state["frame"] > first["frame"] and
                         state["heartbeat_ms"] > first["heartbeat_ms"]) else None

    current = poll(advanced, args.timeout)
    sequence = current.get("last_sequence", 0)
    for verb, expected in (("unknown-regression-probe", "rejected"), ("snapshot", "accepted")):
        sequence += 1
        command(root, sequence, verb)

        def acknowledged():
            state = sample()
            if state.get("last_sequence") != sequence:
                return None
            require(state.get("result", {}).get("status") == expected, "Unexpected command result")
            return state

        current = poll(acknowledged, args.timeout)
    # Request normal engine shutdown only after identifying the live private process.
    require(process_matches(args.pid, root), "Refusing a quit command for stale process")
    quit_sequence = sequence + 1
    command(root, quit_sequence, "quit")

    def quit_acknowledged():
        # A normal exit may happen immediately after the flushed acknowledgment.
        state, guard, ready = (read(root / name) for name in
                               ("state.json", "guard-ready.json", "bridge-ready.json"))
        validate(state, guard, ready, args.pid)
        if state.get("last_sequence") != quit_sequence:
            return None
        result = state.get("result", {})
        require(result.get("sequence") == quit_sequence and result.get("verb") == "quit" and
                result.get("status") == "accepted", "Quit was not acknowledged")
        return state

    poll(quit_acknowledged, args.timeout)
    print("PASS: private test process, current-PID readiness, advancing heartbeat, rejection/snapshot/quit ack.")
    print("The owning launcher must separately verify clean process exit.")


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print(f"RESULT: FAIL: {error}")
        raise SystemExit(1)
