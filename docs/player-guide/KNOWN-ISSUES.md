# Before you play

Use the same DLL on every PC. LAN still lets different versions try to join. If somebody disconnects mid-stage and the game stays paused waiting for them, you may need to make a new lobby.

**Steam crashes.** Earlier fixes cover the host's starter-weapon error and the guest's attack-drawing error. Both happened only occasionally. A clean Stage 4 start over LAN doesn't tell us how often they'll turn up on Steam. The older Ame and Haachama upgrade crash reports are still open.

**Late level-up choices.** If a pick was queued before a reroll, the host can discard it. A pick delayed on the network until a later menu with identical slots is trickier. The original message only contains the choice, so the host can't tell which menu it came from.

**Duets and stats.** An instant special might land before the second player triggers theirs. Only supported hits during the overlap get the bonus. The F7 totals can also miss damage or healing from effects the mod doesn't track.

**Guest movement.** Walking and the camera are predicted locally, with the host confirming the result. Hits, pickups and Dash still use the host's result. A sudden speed change, teleport or an uneven connection can cause a position correction. Teammates and enemy drawing use a short smoothing buffer.

**Guest combat feedback.** This update sends combat sounds and numeric damage text from the host. Some text labels such as MISS are outside the current damage message. Sound and damage events are capped during busy frames to keep their network traffic bounded.

## Things that still need a run

- A golden anvil dropping naturally, finishing a collab after passing one, and making a super collab. The tests so far checked which player qualifies and whether the menu changes hands.
- Boss revives with Chicken's Feather, overlapping bosses, the last kill in Stage Mode, and continuing in Endless. The five-second grace covers damage. A boss with its own targeting rules can still aim at a player who's just come back.
- A full three- or four-player lobby, especially choosing who gets a box. Most runs used two players. Steam display names, longer runs and more idol and support combinations could use a check too.

House visits, fishing at a friend's house and co-op challenge events are still on the wish list.
