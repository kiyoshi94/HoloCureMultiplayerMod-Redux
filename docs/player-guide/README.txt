HoloCure Co-op Expansion
v1.4.14-team-preview.3 | Steam, Windows x64 | HoloCure 0.7.1746645739

Already have PippleCultist's mod installed?

1. Close HoloCure. In Steam, go to Properties > Installed Files > Browse.
2. Open mods/aurie. Move HolocureMultiplayerMod.dll out of that folder.
   Keep it somewhere handy in case you want to switch back.
3. Drop the DLL from this ZIP in its place. Have your friends do the same.
   Your loader, menu and callback plugins, and emotes can stay where they are.

If this is your first time modding HoloCure, follow PippleCultist's setup
first, then swap the DLL as above. The setup guide is here:
https://github.com/PippleCultist/HoloCureMultiplayerMod#installation-steps

Versions used for this preview:
  Plugins and emotes    https://github.com/PippleCultist/HoloCureMultiplayerMod/releases/tag/v1.4.1
  Aurie 2.0.2           https://github.com/AurieFramework/Aurie/releases/tag/v2.0.2
  YYToolkit 5.0.0c      https://github.com/AurieFramework/YYToolkit/releases/tag/v5.0.0c

Everyone needs this version for the new movement messages. Guest movement
prediction is automatic, with the camera following your local movement.

Getting everyone into the lobby

On Steam the host opens Play > Multiplayer > Create
friend Steam lobby. Everyone else stays at the title screen, right-clicks
the host in their Steam friends list and picks Join Game. Once their names
show up in HoloCure, the host clicks each name and chooses Invite user.

On LAN, open Play > Multiplayer and pick the adapter for your shared network
(or your VPN). One player picks Host LAN Session, the others Join LAN Session.

Pick your idol, then your support if you've unlocked one. The host chooses
the stage and mode and starts the run once everyone's ready.

Controls worth knowing

  F6           Show or hide your friends' HP, special charge and builds.
  F7           Open the team stats. They also pop up when the run ends.
  F8           Turn boss revives on or off. Host only, off by default.
  Page Up/Down Switch who you're watching after you die.
  Tab / pad Y  Pass the open box, anvil, golden anvil or stamp.
  E / pad Y    Open emotes during play. On pad, use the right stick and A.

Passing loot also works with the Pass loot button. In a duo the menu goes
straight to your friend. With more players, click a name, or use Up/Down
and Enter (D-pad and A). Esc or B backs out. Pass before choosing anything.
Each reward gets one pass. Everyone stays paused until the new owner finishes.
A revealed box keeps its items and coins. Your idol's starting weapon stays
with you. If you pass an anvil, your friend sees upgrades and prices for
their own build.

For a duet, get within 160 game units of a friend and hit your specials
within two seconds of each other. The handshake means you got it. While
both specials are active, supported special attacks hit for 1.5x damage.

With boss revives on, a dead player watches the survivors and still picks
level-up rewards. Beat the next miniboss or boss to bring them back. If two
bosses are up together, finish both. The returning player gets half health,
five seconds of damage protection, and a break from enemies that use the
usual chase behavior. Extra lives get used first. If everyone dies, that's
the run. See KNOWN-ISSUES.md for stage endings and Endless.

Coins pay out to each player's profile when the party wipes or clears the
stage. A clear includes the stage bonus.

Something broke?

If Multiplayer is missing from the menu, check the loader and both plugins.
If a friend made it into your Steam lobby but can't play, check Invite user.
On LAN, double-check everyone's DLL version.

For a crash report, grab the files from the same run on both PCs. Look in
Logs next to HoloCure.exe and include Aurie.log and a crash-capture log if
you have them. Say who hosted, which idols and stage you picked, the game
and mod versions, and what was on screen when it crashed. Check the logs
for personal details before posting. To roll back, close HoloCure and put
your old DLL back on each PC.

CHANGELOG.md has the patch history. PREVIEW-NOTES.md has the playtest
results. For credits, source and build instructions, see CREDITS.md,
source.zip and SOURCE-BUILD.md.
