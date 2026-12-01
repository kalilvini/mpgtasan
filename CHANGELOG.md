# Changelog

## v0.2.2-de — based on SA:COOP 0.3.3

Works with v0.2.0-de and v0.2.1-de players (same network protocol).

### Fixed
- Another player stayed in the aiming pose or fight stance on your screen after they aimed, fired or punched and then
  walked on (until a weapon swap). The copy's gun or fight task now ends one second after its owner stops aiming and
  firing, the way the game itself aborts it.

### New
- Android: a **TP** button next to each player in the SA:COOP window (Menu), the same request as `/tp`. Greyed when
  the host turned `/tp` off for partners.

## v0.2.1-de — based on SA:COOP 0.3.3

Works with v0.2.0-de players (same network protocol), but update everyone to get the fix.

### New
- **Android (experimental).** `libcoop.so` for the Android version (arm64) of the Definitive Edition, loaded by the
  game's mod loader like other Android DE mods. Touch buttons along the top of the screen stand for the PC keys. A phone
  joins a PC host or another phone, and hosts other phones (a PC cannot join a phone yet). See "Android" in the README.

### Fixed
- Garage doors (safe houses, Pay 'n' Spray, mod and bomb shops) jumped between open and shut while you were
  hosting, even alone. The map-object sync took a door moved by its garage for one a player had pushed and kept
  putting it back.
- Partners could not go into or out of any interior (the marker showed, walking in did nothing). The Definitive
  Edition asks "can the player start a mission?" at every door, and partners always got "no" so they would not start
  the host's missions. Now only the game's scripts get that answer.
- Joining by invite code on the same network as the host could connect to another SA:COOP server in that network
  (you became the host of an empty game). The joiner now asks for the server of its code. Hosts need v0.2.1 for this.

## v0.2.0-de — based on SA:COOP 0.3.3

Not compatible with v0.1.0-de: every player needs this version.

### New
- **Three and four players.** The host picks 2, 3 or 4 players in the F9 window.
- **Animations window (U).** 250 animations: emotes, poses, dances, animations for two and dance packs. Your own `.ifp`
  files go into `coop\anims`.
- **Gifts.** Give money and weapons to another player from the F2 window.
- **One radio per car.** Passengers hear the driver's station.
- **Races for two**, including story races, with your own checkpoints and position.
- **More of the story together:** the mission waits for the partner, shared life (optional), second gunner seats,
  the partner's own vehicle when the host's car is full, Zero's RC missions, the export list at the docks.
- **Pool for money**, shared garages, per-game partner progress.
- **Keys page** in the F9 window, **F7** hides the interface.

### Fixed
- Partners in cutscenes walk with CJ and play their animations instead of standing still.
- Map objects (lamp posts, signs, fences) that one player breaks with a car now break for everyone.
- A passenger's minimap no longer zooms in and out while riding in another player's car.
- Space, F and the other keys now work with the keyboard in animations, pool, minigames and mission actions.
- Works together with CLEO Redux and other mods that load before it.

## v0.1.0-de — based on SA:COOP 0.3.2

First release of the Definitive Edition port.
