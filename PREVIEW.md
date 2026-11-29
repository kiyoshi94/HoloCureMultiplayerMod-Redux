# Preview 3 playtest notes

**v1.4.14-team-preview.3** for Steam HoloCure 0.7.1746645739 on Windows x64. To install over PippleCultist's multiplayer mod, close the game, back up the multiplayer DLL and replace it in `mods/aurie` on each PC. Full setup is in the player guide.

The LAN tests below used two copies on one PC and separate save profiles. The test build has extra controls for setting up situations like a particular box roll. The player download has those controls turned off. The original saves and game files matched before and after testing.

## Movement in 1.4.14

With an added 80 ms delay each way and up to 15 ms jitter, guest walking started within one frame, before the host acknowledged the input. Right, left and diagonal movement all settled at the host's position after release, and the camera followed the guest. Pausing stopped movement; resuming cleared the old input epoch and both positions agreed again.

Guest Dash moved 100.125 game units on a clear route and settled at the same position on both screens. The host's moving character used the guest's interpolation buffer, and enemy draw interpolation ran during combat. Both games quit normally. The independent movement model also passed speed changes, old snapshots and skipped acknowledgements.

The artificial delay covered movement commands and player snapshots. It did not delay every message on the connection, and this was not an internet Steam test. The successful run covered the ordinary pause menu. A level-up interrupted an earlier partial run; it is not counted as a completed movement check here.

## Ollie pickup fix in 1.4.14

Both players used Ollie. The host had Simp Of All Time and the guest did not. The guest's collision left the merch on the ground without crashing. After learning the skill, the guest collected that same pickup. Their heal queue and buff updated, their HP dropped from 30 to 25, and the host's heal queue stayed unchanged. The active player context returned to the host. Both games quit normally.

## Guest fixes in 1.4.13

The Grassy Plains (Night) run entered Stage 1 Hard with two live players. The guest stepped a pickup without replica animation fields, saw XP gems on the ground before opening any menu, and still saw them after two rounds of level-up choices. Seven combat damage labels were created on the guest during the first observation. The guest also replayed 15 sound groups, with the audio engine reporting active clips. Both games quit cleanly.

On Gelora Bung Yagoo, the guest used Pekora and took Rocket Launcher, Gambler, then two more Rocket Launcher upgrades through four native reward menus. Rocket Launcher reached level 4. With a display-only Gambler buff in place, the guest called the same OnPickUp(actor, HoloCoin, false) method used by Alarm 9. It reached the guest buff guard once, left the display data intact and returned safely. A separate direct ApplyBuff call also reached the guard. Both games quit normally.

These are focused LAN checks. The original intermittent Steam sessions have not been replayed, and three- or four-player combat feedback still needs testing.

The menu tests use temporary protection for the idle test characters. The source and player build have separate build records, and the player DLL has the test bridge disabled.

## Stage 4 with Reine and Ayame (1.4.12)

Both idols got into the stage and fought. Reine could pass a regular box to Ayame. When Ayame opened a box with Oni Slash, the pass option was unavailable.

The golden-anvil check got two versions of the same recipe. First, the host held maxed BL Book and the guest held maxed Psycho Axe. Neither qualified. Then the guest got a maxed BL Book too, and qualified for the drop. The test ended before a random golden anvil appeared.

## What happened when loot changed hands

In Preview 3, each player opened a revealed box, regular anvil, golden anvil and ground stamp and passed it to the other. The stage clock stayed put the whole time.

| Reward | What the recipient saw or did |
| --- | --- |
| Box | Same offers and coin total the opener saw. |
| Regular anvil | Both recipients upgraded their own weapon. |
| Golden anvil | Both recipients opened and closed the menu. Neither made a collab in this test. |
| Stamp | Both recipients equipped it. |

Both HUDs showed the other idol's portrait, starting weapon and level-one Piggy Bank. The guest's view dimmed the teammate card on entering spectator mode. At Game Over both players got the report and the host could click the results buttons.

## Earlier runs

**Reward menus.** Sana and Flare reached eight level-ups on Stage 4 with hotfix 3. The test triggered GameMaker's memory cleanup during and between menus. The guest's held choice came back, Piggy Bank applied and both games closed normally. Players then reported two Steam matches without another reward-menu crash. Earlier checks covered incomplete menus, old enchant details, both waiting screens and ground-stamp pickup. A failed paid enhancement still needs a live check.

**Anvils and supports.** With hotfix 4, each player used a regular anvil three times and both anvils disappeared. A guest's Health Potion took them from 37.5 to 61.5 HP and both games agreed on the cooldown. With hotfix 5, guest Dash moved about 100 game units and ended in the same place on both screens.

**Coins.** A party wipe paid 137 coins to each profile. A clear in another run paid 25,137 each, including the bonus. Both balances survived closing the game. The first individual death paid nothing while someone was still alive.

**Duets.** Two Inas paired their specials. Six hits got the 1.5x bonus before the effects ended. A later test also handled an attack warning with its direction missing. The original late-run Steam crash during a duet hasn't been reproduced on demand.

**Spectating.** A downed guest picked Spider Cooking when the party hit level 2. The two-minute Shrimp miniboss brought them back with 37.5/75 HP, Spider Cooking still in their build and five seconds of protection. In later runs, an enemy killed the host first, then the guest first in a separate run. Both times the survivor kept playing until their own death, when both screens showed the final report.

For open bugs and untested cases, see KNOWN-ISSUES.md in the release or `docs/player-guide/KNOWN-ISSUES.md` in the source.
