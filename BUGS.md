# Baseline audit, 2026-11-10

Source: PippleCultist/HoloCureMultiplayerMod at
`405d501468e8ea687b8c5142f7050ce183568149` (AGPL-3.0).
Paths below are relative to `HolocureMultiplayerMod/HolocureMultiplayerMod/source`.
Source fixes below have a separate Release x64 build and bounded parser tests.
These fixes have not been deployed or verified in a live upgrade menu.

## Confirmed in source; runtime reproduction outstanding

| Finding | Evidence | Required regression |
|---|---|---|
| In-stage guest disconnect is not removed from the upgrade wait set | `NetworkFunctions.cpp:217`; `ScriptFunctions.cpp:959`; `NetworkFunctions.cpp:1676` | Disconnect guest in stage; next host upgrade completes without waiting for guest |
| Delayed old choice arriving during a later menu cannot be distinguished on the wire | Existing choice payload is only one option byte; no run/menu generation | Add a versioned protocol generation before claiming complete stale-message protection |

## Reported upstream; unresolved

- [#57 upgrade crashes](https://github.com/PippleCultist/HoloCureMultiplayerMod/issues/57): reporter identifies Ame pistol / Haachama cooking, including v1.4.1. The malformed-packet findings above do **not** establish this report's cause.
- [#56 lobby version mismatch](https://github.com/PippleCultist/HoloCureMultiplayerMod/issues/56): reported 1.4.0/1.4.1 discrepancy; origin unknown.
- [#55 startup](https://github.com/PippleCultist/HoloCureMultiplayerMod/issues/55): loader configuration and runtime diagnosis outstanding.

## Fixed in source; live upgrade-menu regression outstanding

| Change | Verification |
|---|---|
| Upgrade, eliminate and hold choices enqueue only after a successful complete one-byte read; malformed indices are ignored and each queue is bounded at 64 entries | Production-extracted C++ receiver tests cover failed reads and all 256 byte values. Select/eliminate/hold accept only 0–3; reroll only 4 |
| Handlers require a current pending menu, connected live participant and existing option entry; completed selection consumes its ticket and erases its options, repeated elimination of a slot is rejected | Production helper tests cover duplicate selections, duplicate elimination and selecting an eliminated slot; handlers compile in Release x64 |
| Each options refresh creates a local generation; a receive captures it before reading, and queued work from an earlier refresh cannot consume the new options | Production helper/receiver tests cover old generation rejection, a refresh during receive, reroll consumption and no-pending-menu input. This does not identify an old packet that first arrives after the refresh |
| `receiveString` rejects signed negative lengths before allocation, uses owned temporary string storage and preserves the destination after incomplete reads | All 32,768 negative 16-bit lengths, partial prefix/payload reads, empty and 32,767-byte strings, and retained embedded-NUL strings pass. Return count now includes the two length bytes; all existing callers use it only for success and accumulated message byte counts |
| `ResetPendingUpgradeChoices()` invalidates pending menu tickets and clears the three choice queues and option-name map without resetting the ticket counter | Production-extracted reset regression verifies all queues/maps empty, old tickets rejected and next generation strictly newer. The lifecycle caller and live retry flow must also be included in the feature build/runtime checks |
| Per-frame `getInputState` uses stack-owned argument values instead of leaking three heap allocations on every call | Source change preserves the synchronous script call and arguments; included in the next full feature build |
| LAN partial payload reads wait with `select` instead of busy-spinning, observe connection cancellation, and abort a stalled frame after 10 seconds | Production-extracted helper tested with real ephemeral loopback TCP sockets: fragmented payload, peer close, timeout, cancellation and empty nonblocking header polling. A timeout shuts down that connection so remaining payload bytes cannot become a new message type |

The separate Release x64 build completed successfully with the test bridge
disabled. A C++20 regression harness compiled with `/W4 /WX` and passed
**169,418 assertions** using functions extracted from the current production
source. Reproduce with `tools/test-stability.ps1`; generated output stays below
ignored `local/stability-regression/`. It exercises parsing, queue admission,
the pure choice state helper, reset behavior and real loopback TCP reads;
it does not execute GameMaker upgrade callbacks or establish that an upstream
upgrade crash has been fixed. Private build logs and the harness are in
`local/stability-build/` and `local/stability-regression/`; backups precede these
source changes. The later reset/input/receive changes compile in the targeted
regression; the integrated feature DLL build is tracked separately.

## Refuted

None yet.

## Deferred

Team overview/report, duet specials and one-shot loot passing are implemented in the expansion preview. Boss returns are experimental and host opt-in; native self-revive ordering and full boss/stage coverage remain unverified. Optional challenges and shared Holo House visits are deferred.

The README's request for AurieInstaller from the latest release does not match
Aurie v2.0.2 assets (AuriePatcher is present; AurieInstaller is in v2.0.0b).
Do not substitute installers without checking the actual loader workflow.


## Expansion fixes observed during integration

- Reward menus deactivate world actors. Loot membership now follows the retained party roster during those menus, preventing valid recipient snapshots from being rejected solely because their actors are temporarily inactive.
- Pausing retains the previous acquired-build snapshot and tracked duet effect families. Spectator resolution does not treat menu deactivation as party defeat.
- Native death callbacks may have a different Other actor and arguments. Earlier deaths are retained as spectators; the last survivor's native death executes immediately with its original context. No old enemy pointers are replayed later. Interception also requires nonpositive native HP, avoiding unrelated live-player death-effect callbacks. Native self-revive ordering remains unverified.
- Focused real-client checks have observed one synchronized duet with native special hits through the 1.5x hook and bonus expiry, plus actual box selection/resumption with opener and recipient verified in each direction. Anvils, all characters and all boss types are not covered by those observations.

- Corrected a regression in the preview's upgrade validation: native menu deactivation made `instance_exists(player)` false and rejected legitimate guest choices. Admission now uses the retained main-thread player/build maps, connected roster, pending menu and generation, with an active manager. This includes spectators. The first preview package predates this correction.


## Preview 2 hotfix 1

The four user-provided logs end around reward or level-up work and contain no native crash stack. One was from Preview 1. Upstream [issue #57](https://github.com/PippleCultist/HoloCureMultiplayerMod/issues/57) also reports host upgrade crashes in v1.4.1. These observations support an inherited issue; they do not identify one exact cause for every crash.

Concrete fixes: corrected ground-stamp slot handling and bounds, guarded missing replicated reward objects, kept reward completion behind choice application, and corrected nested player context restoration. Deferred upgrade IDs now own C++ strings; menu argument arrays use stack storage. Removed large weapon-config debug dumps and repeated attack enumeration, and kept newer queued movement. Waiting players use a separate overlay and input lock.

House work is paused and excluded from the hotfix. Cross-PC Steam latency, every character-specific crash and the complete golden-anvil path remain unverified.

A private fixture exposed a native stamp crash before the ordinary registration alarm: `StickerCollisionPlayerBefore` tried to convert an undefined network ID to a number. This is a concrete inherited assumption, even though the provided logs do not prove their crashes were identical. The pickup now ensures registration first, and client refreshes reuse an existing stamp replica instead of creating duplicates.

## Preview 2 hotfix 2

The guest now opens a level-up menu only after receiving a complete payload and finding all four native option structs. Confirmation validates the cursor and slot before reading the reward. The packet regression exercises every truncated prefix of a complete menu and round-trips both kinds of enchant metadata.

The host stores a guest's native Hold result in the guest's own build context. An unsuccessful paid anvil enhancement has a separate outcome that deducts the coins without applying a weapon upgrade.

## Preview 2 hotfix 3

Crash Capture v2 recorded an execute fault at address zero and a caller at HoloCure.exe+0x375bfbc. The preceding instruction is a virtual call at slot 0x18, matching `YYObjectBase::Mark4GC` in the runner types. The caller above it enters the runner path labelled `Garbage Collector`. This identifies the crashing subsystem. The stack does not identify the individual object that became invalid.

Each player's mutable options, Hold, reroll state and retained summon are now rooted through a GameMaker struct for the run. Player switches save updated references through the native struct setter. The mod also uses native array writes when cloning objects and waits for the native pause to end before applying deferred rewards.

## Preview 2 hotfix 5

The owner's game log records a GameMaker numeric-conversion error in `CautionAttackStepBefore`. The matching Hotfix 4 source line reads the optional direction of `obj_cautionattack` as a number. The warning packet now requires valid numeric lifetime, direction and coordinates before serialization. The host's native Step event still runs.

The native Dash support invokes the player's StartDash method. On the host, guests have direct control disabled to prevent them receiving the host's inputs. The support now grants control during that synchronous Dash call and supplies the guest's movement direction or facing. The native player Step applies movement and collision.
