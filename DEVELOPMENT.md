# HoloCure co-op expansion workspace

Based on [PippleCultist's mod](https://github.com/PippleCultist/HoloCureMultiplayerMod), commit `405d501468e8ea687b8c5142f7050ce183568149`. Original source and AGPL license are retained. Current installation instructions and test results are in [the player guide](docs/player-guide/README.txt) and [PREVIEW.md](PREVIEW.md). The dated notes below record earlier development.

## Observed results (2026-11-10)

- Matching Steam HoloCure `0.7.1746645739` identified by executable and full-install hashes. Private machine identity, paths, logs and copied assets remain in ignored `local/`.
- With owner approval, VS2022 v143 C++ Build Tools were installed. Unmodified Release/x64 baseline and opt-in test builds compiled with zero warnings/errors. A v145 experiment previously failed linking; use v143.
- Official Aurie 2.0.2, YYTK 5.0.0c and upstream mod dependencies were pinned and SHA-256 checked. Both private executable copies were backed up and patched after approval. The cosmetic emotes archive is omitted.
- Two actual game processes completed normal first-run setup, connected over real loopback LAN and entered Stage 1 through normal character/stage menus. Both had two distinct live player instances, advancing clocks, enemies/replicas and converging positions.
- F6 Team Overview rendered in both clients with matching host-owned acquired starter weapons, health/speed/special values and empty acquired item/skill collections. The host's snapshot reaches guests over a bounded, versioned extension of the existing reliable connection.
- F7 Team Run Report matched exactly on both clients after normal Pause -> Quit. The follow-up observed actual combat damage (8 and 16), 449 observed alive frames per player and no missing damage observations. Corrected title layout was visually checked. Both processes exited normally; healing and longer-run coverage remain unverified.
- All original install files and six original save/settings files retained their recorded hashes after the run.

## Protected testing

Test copies are actual copies, not hardlinks. Each launch uses a restricted Windows token, private desktop and owned kill-on-close process job. Before launch, a same-token probe must fail every tested mutation-right request against the original game/save paths. Native Local/Roaming AppData APIs redirect into the private profile before game initialization. A test-only Steam replacement returns unavailable and has no imports, TLS callbacks or entrypoint; no Steam account is used.

The original Steam DLL and every changed private component have backups. The offline replacement was corrected after a real startup crash exposed the Steam SDK context-slot ABI requirement; an actual extension call now verifies that case. Fixture results and process-scoped evidence remain private. Debugger-mode game launch is currently incompatible with the loader breakpoint behavior; ordinary protected launches are used.

`EnableCoopTestBridge=true` enables sequenced bot commands and measured state. Ordinary builds have no bridge behavior; enabled and disabled builds compiled successfully and the disabled artifact lacked bridge markers. Test commands validate private root, token, guard, offline Steam sentinel and current process identity. Selector commands call normal game methods; guest stage entry must occur through the existing network packet. Telemetry never creates players or changes stage state.

## Tools

- `tools/baseline.py`: capture identity and make verified private copies; refuses overwrite.
- `tools/build-baseline.ps1`: clean v143 baseline build using the matching developer environment.
- `tools/stage-dependencies.ps1`: download or reverify pinned small dependencies.
- `tools/install-test-runtime.ps1`: review by default; approved `-Apply` affects private copies only.
- `tools/check-original-saves.py`: capture once, then verify original save/settings hashes.
- `tools/isolation/`: native restricted launcher, folder guard, offline Steam replacement and harmless fixture checks. See its launcher README for limits.
- `tools/run-lan-baseline.py`: real two-client lobby, identities, sockets, heartbeat and normal shutdown.
- `tools/run-stage-baseline.py`: real stage entry, live player/world evidence, matching team builds, rendered panels, shared ended report and normal stage exit. Initial run passed; focused combat and corrected layout check is next.
- `tools/build-preview.ps1` and `tools/package-preview.py`: ordinary/test build variants and a DLL/source preview package. Packaging refuses an enabled test bridge or mismatching source/artifact hashes.
- `tools/archive-test-run.py`: preserve evidence from an inactive private copy while retaining its disposable profile.
- `tools/stage-test-build.py`: verify, back up and deploy an opt-in DLL to inactive private copies.

Machine-specific commands and test reports remain in `local/`. Scorer unit tests reject incomplete or stale evidence; they are harness controls, not simulated gameplay proof.

## Early work notes (2026-11-10)

1. Preserve the passing focused combat/report and corrected layout check. Input-driven movement, healing, live upgrades and long-run coverage remain unverified.
2. Preserve the completed parsing, queue/reset, input-memory and partial-LAN-read fixes with their targeted tests. Remaining stability issues are listed in `BUGS.md`; reported upstream upgrade crashes are not claimed fixed.
3. Build on host-owned team data, overview and report with revives and duet specials. See `docs/TEAM-HOOKS.md` and the owner's expansion plan.
4. Investigate Holo House visits separately after stage stability. Steam transport, 3–4 players, real network latency/loss and friend-ready packaging remain unverified.

No accounts were used and nothing was published. Original game files and original saves are never deployment targets.


## Expansion preview 2

Implemented modules: TeamLoot (F9 one-shot recipient routing), TeamRevives (host-opt-in boss-clear returns and spectator camera), and DuetSpecials (native special-family overlap and damage hook, original procedural handshake/tether). The design follows the owner's revised rules; no rescue channel or healing duet remains.

Focused actual-client observations cover synchronized duet activation/expiry with special hits through the 1.5x hook, box transfers with verified opener/recipient in both directions, native spectator upgrade choices/resumption, and native Shrimp miniboss clear returning the spectator at half HP with a 300-frame grace window. A separate actual-client full-party check passed fatal native collision, game-over navigation, matching final reports and clean exits. This is not universal boss/character/network coverage.

The first preview's guest-choice admission incorrectly used instance_exists on actors deactivated by native menus. Preview 2 uses retained party/build ownership and pending-choice generation instead. Spectator state and duet ancestry survive native menu deactivation. See PREVIEW.md and BUGS.md for limits; Chicken's Feather/self-revive ordering is still unverified and boss returns default off.
