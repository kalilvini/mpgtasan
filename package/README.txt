SA:COOP DE v0.2.0 (pre-release) - co-op for GTA San Andreas - The Definitive Edition (x64), 2 to 4 players
Based on SA:COOP 0.3.3 by Karimov-Akbar. https://github.com/RAZORRZR0/sa-coop-de

INSTALL (every player)
1. Game folder: ...\GTA San Andreas - Definitive Edition\Gameface\Binaries\Win64
2. Needs an x64 ASI loader. If that folder has no version.dll (Ultimate ASI Loader), copy asi-loader\version.dll there.
3. Copy coop.asi and the coop\ folder into the same Win64 folder (over an older version: replace the files).
4. Start the game and load a save. coop\coop.ini is created on the first start.
All players need this same version. Mods that change the map must be the same on every PC.

PLAY
- F9 opens the SA:COOP window: set your name, then Host a game, or Join a game with the host's code or IP.
- Host: UDP port 7788 must be reachable (same LAN, or allow/forward it in the firewall and router).
- T = chat, B = push-to-talk, G = enter a car as passenger, F2 = player list (gifts, /tp),
  U = animations (Space or F stops one), Y / N = answer a request, F7 = hide the interface.
- While connected, the game's autosaves and save points do NOT write your own save slots.

KNOWN BUGS
- Another player's aiming (ADS) animations can stay raised, come late or point the wrong way. Switching weapons resets it.
- Joining a world the host saved indoors can leave the partner in a wall. Workaround: /tp to the host.

IF SOMETHING BREAKS
Send coop\coop.log and, if present, coop\crash.log and coop\crash.dmp. Set verbose_log = 1 in coop\coop.ini for more detail.
Uninstall: delete coop.asi and the coop\ folder (and version.dll if you added it).

Licenses of the bundled components are in coop\licenses.
