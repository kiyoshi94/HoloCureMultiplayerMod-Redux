# HoloCure Co-op crash capture v2

This is an optional host-side Aurie plugin for Preview 2 Hotfix 2. It records a short local stack trace for access violations, including the execute fault seen in Windows' report. It records first-chance exceptions, so some entries can be from errors the game recovered from. It does not intercept recovery or send any files.

Version 2 can recover the caller stack when the faulting instruction address is zero.

1. Close HoloCure. Put `HoloCureCoopCrashCapture.dll` in the host's `mods/aurie` folder alongside the existing multiplayer DLL. Replace the previous capture DLL if present.
2. Host the game normally over Steam. Guests can keep playing on Hotfix 2 with no changes.
3. If the game closes again, save the newest `Logs/Coop-crash-capture-*.log` and the usual timestamped game log from that session. The capture log contains timestamps, module names, and addresses, with no process memory dump.
4. Close HoloCure and remove `HoloCureCoopCrashCapture.dll` when the capture is no longer needed.

The included C++ file and build script go in `tools/` in the mod's source tree. Run `tools/build-reward-crash-capture.ps1` with the VS2022 v143 x64 build tools. The build uses the same Aurie headers as Hotfix 2.
