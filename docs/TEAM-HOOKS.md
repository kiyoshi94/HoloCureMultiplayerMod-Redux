# Team expansion source map

Read-only source findings at upstream commit
`405d501468e8ea687b8c5142f7050ce183568149`. These are integration candidates,
not evidence that expansion features work. Stage co-op must pass before integration.
All paths below are under `HolocureMultiplayerMod/HolocureMultiplayerMod/source/`.

| Area | Existing hook/data | Constraint |
|---|---|---|
| Ownership | `getPlayerID`, `CodeEvents.cpp:119`; `playerMap` | Host ID0, unknown sentinel100000. Use `.find()`; never insert unknown IDs while inspecting. |
| Weapons | `playerWeaponMap`; `ScriptFunctions.cpp:415,563` | Per-player weapon structs. Acquired-versus-available filtering still needs live stage observation. |
| Items | `playerItemsMap` and `playerItemsMapMap` | Mutable acquired items and copied definition DS map are different things. Verify acquired item value/level shape. |
| Skills | `playerCharPerksMap`, `playerPerksMap`, `playerPerksMapMap` | Initial character skill levels are zero; definition maps are separate from mutable build state. |
| Other build fields | `playerStatUpsMap`, `currentStickersMap`, weapon collab maps | Serialize only verified scalar/string fields. Label unavailable data explicitly. |

`swapPlayerDataHelper` (`ScriptFunctions.cpp:879`) substitutes singleton manager
fields for the currently executing player. Snapshot the per-player maps directly
on the game thread, then copy plain bounded data to the networking layer. Never
send live `RValue` references between threads.

Upgrade application reaches `processLevelUp` (`NetworkFunctions.cpp:245`) and the
queued application in `CodeEvents.cpp:676`; boxes/anvils/collabs have other paths.
Snapshot after actual changes rather than counting selection packets.

Run identity must survive double initialization: character initialization at
`ScriptFunctions.cpp:275` can run twice. Stage-start intent is `clickLobbyStart`
(`Button.cpp:601`); cleanup is `cleanupPlayerGameData` (`ScriptFunctions.cpp:1877`).
Client cleanup resets `curUnusedPlayerID` to1. Use session nonce/run generation,
and never let a reused player ID inherit another player's contributions.

| Contribution | Candidate | Required observation |
|---|---|---|
| Damage | `TakeDamageBaseMobCreateBefore/After`, `ScriptFunctions.cpp:1785,1833` | Victim=`Self`; source=`Args[1]`, attack creator/origPlayerCreator. Measure HP delta with nested-call-safe records; coverage of direct HP writes, summons, shields and reflection is unknown. |
| Effective healing | `HealBefore/After`, `ScriptFunctions.cpp:2167,2178` | `Args[0]` and swapped `curPlayerID` identify recipient, not healer. Received healing can be measured; healer attribution needs separate evidence. |
| Death/revive | `OnDeathBaseMobCreate*`, dynamic death callbacks | Existing flags/callbacks do not define a complete down/revive state machine. Player death and self-revive ordering remain unverified. |
| Specials/duets | `ExecuteSpecialAttackBefore`, `ScriptFunctions.cpp:1699`; `handleClientSpecialAttackMessage`, `NetworkFunctions.cpp:1916` | Guest activation goes through original trampoline; a regular script After hook alone misses it. Receipt is not proof of accepted activation. |

Packet types are `MessageTypes : char` (`MessageStructs.h:5`), receive dispatch is
`NetworkFunctions.cpp:3152`, and game-thread queue draining is `CodeEvents.cpp:389`.
`playerData` carries identity, position, HP/basic stats and special meter, but no
build inventories or contribution totals. Unknown message types have no generic
payload-length framing and return an error. Preserve existing numeric IDs and
negotiate a separately versioned, bounded reliable snapshot/report protocol with
session/run/revision identities before adding packets.

Source: https://github.com/PippleCultist/HoloCureMultiplayerMod/tree/405d501468e8ea687b8c5142f7050ce183568149
