# Patch notes

Changes since PippleCultist's multiplayer mod, newest first. The current download includes all three previews.

## Preview 3, update 1.4.14

- Guests now predict their own movement and camera locally. The host confirms each input, and the guest blends small corrections into the movement.
- Added a short smoothing buffer for teammates and enemy drawing on guest screens.
- Movement packets now carry sequence numbers. Pausing clears old movement, and Dash, death and large position changes reset or rebase the prediction.
- Fixed the host crash when one Ollie touched merch without having Simp Of All Time. That Ollie leaves the pickup available for a player who has the skill. Eligible pickups use the collecting player's build.
- Removed more temporary allocations from the guest's input checks.

Everyone needs this version. The movement messages have changed.

## Preview 3, hotfix 1.4.13

- Fixed a guest crash on loading Grassy Plains (Night). Some XP pickups start without the animation data that the mod expected.
- Fixed guest XP drops staying invisible until a menu opened. New drops now get their visible state and animation as soon as they arrive. Updates skip pickups that have already disappeared, and gem merges only release network IDs that were assigned.
- Fixed the guest buff callback error reported after taking Pekora's Rocket Launcher upgrade. Buff effects are applied by the host, and guests keep the timers and stacks they need for the HUD.
- Added combat sound playback for guests using the game's sound helper and the guest's volume settings.
- Added damage numbers for guests using the game's damage text.

Everyone in the lobby needs this update. It adds a new network message for combat sounds and damage text.

## Preview 3, hotfix 1.4.12

- Golden anvils used to share part of their weapon check across the party. Say you have maxed BL Book and your friend has maxed Psycho Axe. That pair could count toward a golden anvil even though neither of you could make the collab. Now a living player has to own the whole recipe. Drop odds are the same as before.
- Found Oni Slash in Ayame's box? That box stays with Ayame. Pass loot is disabled if any slot offers the opener's main weapon, and the host double-checks before handing it over.
- Addressed two occasional crashes from Steam runs. The host's game could try to give an idol their starter weapon before their attack list existed. On the guest's side, drawing an attack could crash with `bool argument is unset`. Still waiting on more Steam runs with these fixes.

## Preview 3

- Moved **Pass loot** into the box, anvil, golden anvil and ground-stamp menus. F9 used to make you pick a teammate ahead of time. Now you can open a box, see what's inside and decide who should take it. In a duo there's one button. Larger groups get a list of names.
- Passing keeps the game paused. Boxes keep every slot, the super-box roll and any coins already uncovered. The recipient uses their own gear and prices at an anvil.
- Fixed guests getting stuck waiting after passing something back to the host. The handoff could pause the game a second time or lose track of the current stage.
- Choosing what to do with a stamp closes its chance to pass. The next stamp on the ground gets a fresh menu.
- Replaced the F6 build window with small teammate cards on the right. Up to three friends fit, with their portraits, HP, special charge, weapon and item icons, and levels. Cards use Steam names when available and player labels on LAN. The background is clear all the way through the inventory slots. A spectator's card dims. Opening a menu, emotes or the report hides the cards.
- F7 now uses HoloCure's font and colors. Narrower columns leave more of the results screen visible.

## Preview 2, hotfix 5

- Guest Dash could go on cooldown while your idol stood still. It now moves in the direction you're running, or the direction you're facing from a stop, with the usual collision checks.
- Fixed an attack warning that could crash the game if its direction was missing. This turned up late in a run when both players used their specials.
- Both profiles now get the final coin payout on defeat or stage clear. If the host dies first and a friend keeps playing, the coins stay in the run until it ends.
- Shrunk the old F6 build window to fit in a corner.

## Preview 2, hotfix 4

- Blacksmith's Gear could give you three anvil uses and the menu would close after one. You can now take the remaining upgrades. Spent anvils disappear from both screens after the last use.
- Each player can pick an unlocked support after choosing their idol. Fixed guests being unable to use their support during the run.
- Dying as host with boss revives on could send everyone to Game Over. The first player down now spectates, whichever player was hosting.
- The end report used to show up only for the host and cover the results buttons. Both players get a smaller report now. Also shrank the function-key hints.

## Preview 2, hotfix 3

- Fixed the reward-menu crash that could hit on the third level-up or the eighth, before anyone picked an item. GameMaker sometimes freed choices the mod still needed. Each player's options, held reward, rerolls and summons now stay in game-managed storage, including copied menu lists.
- Upgrades waiting to be applied now wait for the pause to end.

## Preview 2, hotfix 2

- A guest's held item now comes back on the next level-up.
- Fixed old enchant text showing up on a new offer. The anvil menu keeps the offered enchant separate from one already on the weapon.
- A failed paid enhancement still costs coins and leaves the weapon at its current level.
- Guests open the level-up screen once the choices arrive in full. Picking a slot also checks that a reward exists there.

## Preview 2, hotfix 1

- When your friend opens a box, anvil or stamp, you see “Waiting for teammate...” over a dim screen. Previously you'd get the Escape menu. Your controls lock until they've chosen and the host has applied the reward.
- Fixed a guest crash on ground-stamp pickup. Each stamp gets its own ID, and a refresh reuses the copy already on the guest's screen.
- Fixed the game looking at the wrong player's build after handling an upgrade. Choices that have to wait keep their reward names, and missing rewards are skipped.
- Cut repeated checks of every attack and large debug dumps that slowed movement. Limited how much movement can queue up and cleared old inputs on resume.
- Fixed the host's special sometimes doing nothing. Guest specials now use the normal input handler too.

## Preview 2

- Added **duets**. Fire two living players' specials close together and you'll hear a cue, see a pixel handshake, then see a spark between the pair. Supported special hits get a 1.5x bonus during the overlap.
- Added **boss revives**, an optional host setting. Downed players keep their builds and shared level-up choices. They can watch a teammate until the surviving players clear a miniboss or boss encounter, then return at half HP with five seconds of protection.
- Added the original one-pass loot shortcut. The button in Preview 3 replaces it.
- Fixed guests losing a valid upgrade when opening the menu temporarily hid the player objects. Pauses now keep the party list, builds, active duets and spectators. The last survivor's death uses that player's own game state.

## Preview 1

- Added the first F6 team build view and the F7 report. The host shares the builds and records damage dealt, damage taken, healing received and time alive.
- Added checks for Select, Hold, Eliminate and Reroll. Double-confirming a choice or eliminating the same slot twice no longer applies it again. Refreshing the options discards queued choices for the old menu.
- Starting another run clears pending upgrades and old option names.
- Fixed a memory leak while reading input every frame. Fixed reads of incomplete network messages and text with an invalid length.
- A stalled LAN message can now time out or be cancelled. Previously the game could keep polling for the rest of it.
