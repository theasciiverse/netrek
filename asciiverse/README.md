# Netrek in your terminal

Four empires, forty planets, sixteen ships, and nobody waits for a
turn. Netrek has been played across the Internet since 1988: you fly
one ship of a team, bomb the enemy's armies off their planets, carry
your own over and take them, and keep your friends alive while they do
the same. A dogfight lasts seconds; a game lasts an hour.

This is the real thing, the Netrek Client COW and the Vanilla server,
drawn in the terminal.

## Start

Run `netrek` and pick one:

- **Play here**: a game on this machine against robots. They fill each
  team up to four ships and make room as people join. Quit and the
  server stops with you.
- **Host**: the same game, open to your local network. The menu shows
  the addresses your friends type into Join.
- **Join**: someone's server, by name or address.
- **Server list**: the public games, from the Netrek metaservers.

The first time, you pick the name you fly under. You then choose a team
from the four corners of the galaxy and a ship: scouts are fast and
fragile, battleships slow and terrible, cruisers the place to start.

## Flying

The left picture is the space around you, the right one the whole
galaxy.

- **With a mouse**: right button steers toward the pointer, left fires a
  torpedo at it, middle a phaser.
- **Without one**: Left and Right turn the aim marker round your ship,
  Up steers along it, `t` fires a torpedo along it, `p` a phaser.
- Number keys set speed, `s` raises and lowers shields, `b` bombs a
  planet, `z` beams armies up and `x` beams them down, `o` orbits.
- `h` shows every key, `O` the options, `P` the planet list.
- **F2** switches the picture: sextants, Braille, half blocks, chafa.
  Ships are drawn in their team's colour, yours in white, and larger
  than the game's own scale so their heading shows; `shipPix: on` in
  your `netrekrc` brings back the colour ship pictures.
- **Ctrl-Q** leaves.

A wider terminal shows more: from 150 columns the messages and the
player list get a column of their own.

## Sound

Torpedoes, phasers, shields, explosions and the red alert klaxon are
heard. To play quietly, put `sound: off` in your `netrekrc`; `soundvol:
64` plays at half volume (0 to 128).

## Where things live

Your options, login and the local server's players are in
`~/.local/state/netrek` (`$XDG_STATE_HOME/netrek`); `netrekrc` there is
yours to edit. Each session leaves a log in `logs/`.

## Credits

Netrek: Chris Guthrie's Xtrek (1986), Scott Silvey and Kevin Smith's
Netrek (1988), and everyone since. Netrek Client COW and the Vanilla
server are kept by James Cameron. See `PATCHES.md` for what this edition
changes.

## Licence

Netrek is under its own MIT-style permission notice (`copyright.h`).
The terminal client links Aftershock's GPL frontend and chafa, so the
`netrek-client` here is distributed under GPL-3.0-or-later
(`LICENSES/GPL-3.0.txt`).
