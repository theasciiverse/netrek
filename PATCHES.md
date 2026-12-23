# Changes from upstream

This is the Asciiverse packaging of [Netrek](https://www.netrek.org/),
the team space battle game: sixteen players in four teams fight over
forty planets in real time. It grew from Chris Guthrie's Xtrek (1986)
into Netrek in 1988 and has been played on the Internet ever since.

Two upstreams live in this repository:

- **Netrek Client COW**, github.com/quozl/netrek-client-cow (remote
  `upstream`), kept by James Cameron. Our branch `asciiverse` is built
  on `master` after 3.3.4.
- **The Vanilla Netrek server**, github.com/quozl/netrek-server (remote
  `server`), as a git subtree in `server/`, after 2.20.0.

The `asciiverse` branch carries the changes below. The game itself, its
rules and the network protocol are untouched.

## The terminal backend, written as a COW port

COW draws through `Wlib.h`, a window layer of about fifty functions
with backends for X11, SDL2 and Win32. `term/` is a fourth, for text
terminals, chosen with `./configure --with-backend=term`. Game code
changed in one place, `parsemeta.c`, under `HAVE_TERM`: the server list
starts the chosen game in its own place rather than beside it (two
clients cannot share one screen and keyboard), with the same defaults
file (`-r`). It is written in COW's style so it could be offered upstream;
whether to do that is David's call.

- **`term/av_*.c`: Aftershock's terminal frontend**, copied from
  github.com/theasciiverse/aftershock in one commit, then changed in a
  second: output can go to a descriptor of its own (COW prints to
  stdout, which now goes to the session log), the kitty keyboard
  protocol can be turned off (Netrek wants typed characters, not key
  codes), and the mouse can report in cells when a terminal does not
  tell its size in pixels.
- **`term/termwindow.c`: the window layer.** Every graphics window is
  an RGB canvas, as in the SDL2 backend. The tactical and galactic
  windows are pictures, side by side, shown in sextants (the default),
  Braille, half blocks or chafa; F2 cycles them. Text drawn into them
  (planet names, the message of the day, the ship's letters) is laid
  over the picture as real terminal text. As in X11, each picture is
  framed, in the alert colour once it changes, and windows inside it
  (the team boxes, the quit clock) have borders, drawn with box
  characters that join the frame. The team colours are X11's
  defaults: Federation yellow, Romulan red, Klingon green, Orion cyan.
  Sprites in the tactical window (ships, shields, torpedoes, planets,
  explosions) are drawn larger than the game draws them, at the
  terminal's own resolution, so that a ship is about nine cells wide
  and its heading can be read; positions are the game's, only the
  pictures grow (NETREK_SMALL_SPRITES=1 turns it off). Planets on the
  galactic map grow the same way, to about 5% of its width. Ships are the
  one-bit bitmaps in team colours, which stay sharp in two-colour
  cells; "shipPix: on" brings back the colour pictures.
  Text windows (the dashboard,
  the warning line, messages, reviews, the player list) are terminal
  text in a dock under the pictures, two columns from 150 columns wide;
  the dashboard's gauges are drawn in its cells in eighth blocks;
  other windows (help, options, planet and rank lists, the entry
  window) open as framed boxes over the pictures. The layout follows a
  resize.
- **Aiming.** With a mouse, Netrek plays as it always has: left fires a
  torpedo, middle a phaser, right steers, all at the pointer (SGR
  any-event tracking, in pixels where the terminal gives them). Without
  one, Left and Right turn an aim marker around your ship, Up steers
  along it, and the fire keys (t, p, and the rest) fire along it.
  Moving the mouse over the picture puts aiming back on the pointer.
- **Keys.** Typed characters go to the game as typed, so every COW key
  binding and macro works. Ctrl-Q, as everywhere in Asciiverse, quits
  the way closing the window would.
- **`term/termsprite.c`**: the PNG ships, planets and explosions of the
  SDL2 backend, read with libpng.
- **Sound.** COW's own sound code (`sound.c`, its SDL_mixer path) plays
  through `term/termmix.c`, a small mixer with the few SDL_mixer calls it
  uses, into ALSA by Aftershock's `term/av_sound.c`, which loads
  libasound when sound starts: without it, or without a device, the
  client plays silently. The sounds are our own, synthesised by
  `asciiverse/sounds/make-sounds.py` (oscillators, noise, filters,
  seeded), one for each of the 19 files COW loads. `sound: off` in
  netrekrc turns it off, `soundvol` (0 to 128) sets the volume, and
  `NETREK_ALSA_DEVICE` picks the ALSA device. Linux only for now;
  `./configure --without-sound` builds without it.
- **Session log.** What the client prints, the layout whenever it
  changes, every key and mouse button, the ship's state, and every 30
  seconds the text on the screen go to the file named by `NETREK_LOG`.
- `configure.ac`, `system.mk.in`, `config.h.in`, `manifest`: the term
  backend and `--without-chafa`. The X11 and SDL2 builds are as before.

## The server

- **Robot names.** One of the twenty pre-T robot names is gone:
  "Emasculator" is now "Vaporizer" (`robots/pret.c`, `basep.c`,
  `newbie.c`).
- **A relocatable server.** `getpath()` already took `BINDIR` and
  `LIBDIR` from the environment, but the netrekd pid file, the ports
  file, the metaservers list, the ban and robot files and a few more
  still used the directories compiled in. They all go through
  `getpath` now, with `SYSCONFDIR` and `LOCALSTATEDIR` as well, so one
  installed server can run with its configuration and its players in
  any folder.

## The Asciiverse package

- **One menu** (`asciiverse/src/netrek-menu.c`, the `netrek` program in
  the archive):
  - **Play here**: the Vanilla server on this machine only
    (127.0.0.1, port 2592) with pre-T robots (`PRET=1`), and you.
    Robots come in until each team has four ships and leave as people
    join. When you quit, the server stops.
  - **Host**: the same game, open to the local network on port 2592,
    with this machine's addresses on screen for friends (not those of
    Docker or virtual machine bridges). Friends' Server list finds it
    as "Name's game", unless you have written your own `etc/comment`.
  - **Join**: a server by name or address (`host` or `host:port`).
    When a game cannot start (no answer, no such server, a server
    that turns you away), the menu says why under its items.
  - The server we start shows a card of the terminal's controls as its
    message of the day, on the team screen, in place of the shipped
    sample; a motd you have edited in the state folder stays yours.
  - **Server list**: COW's own metaserver list (`-m`), the public
    games. Nothing contacts a metaserver unless you choose this, and
    your own server is never listed on one.
  - The same as options: `--play`, `--host`, `--join HOST[:PORT]`,
    `--list`, and `--picture sextant|braille|half|chafa`.
- **State folder**: `$XDG_STATE_HOME/netrek` (`~/.local/state/netrek`):
  `netrekrc` (the client's options, made once, then yours), `login`
  (the name you play under and a password made for your own server),
  `server/etc` and `server/var` (the server's configuration and its
  player database), and `logs/` with one log a session for the menu,
  the client and the server. The programs, the server and the pictures
  sit beside the binary.
- **Terminal size**, measured in a game against the robots: 80x24 is
  the least that plays (both pictures, the dashboard, the warning and
  message lines and two lines of messages; the planet list and the
  team window are cut off at the bottom). 100x30 is comfortable, and
  from about 150x45 the player list and more messages fit beside the
  dashboard.
- **Preview**: `asciiverse/netrek.cast`, Play here at 100x30, 47
  seconds: the team screen with its controls card, then a Romulan
  cruiser flying out with its squadron into a Federation raid at Indi
  and Capella, red alert, and the cruiser lost (at about 35 seconds a
  good still frame). Recorded by a script playing through the mouse
  (`av-build/tools`, not shipped) and cut with hub's `casttrim.py`.
- **Test recording**: `asciiverse/tests/robot-game.rec`, a minute of a
  robot game for playback (`-F`) with no server.
- **Build** (`asciiverse/build.sh`): the client with the term backend
  and the server, each in a copy of the tree, into `av-build/netrek/`.
  `CHAFA=0` builds without chafa. The sounds go in `sounds/` beside
  the client. `STATIC=1` builds as the release does: libpng, chafa and
  GLib linked into the client and GNU dbm into the server, so the
  programs need only libc, libm and libcrypt.
- **Release** (`.github/workflows/release.yml`): a tag such as
  `v3.3.4-av.1` builds Linux x86-64 and ARM64 on Ubuntu 22.04 (glibc
  2.35 and newer), checks that Play here starts the server and reaches
  the team screen, and attaches `netrek-<target>.tar.gz` and
  `SHA256SUMS` to the release.

## Licence

The client and the server keep Netrek's own permission notice
(`copyright.h`, `server/include/copyright.h`). The terminal build links
`term/av_*.c`, which are GPL-2.0-or-later, and chafa, which is
LGPL-3.0-or-later, so the `netrek-client` in the Asciiverse archive is
distributed under GPL-3.0-or-later (`LICENSES/GPL-3.0.txt`); the
release's server links GNU dbm, GPL-3.0-or-later, so it is too. The
archive carries the licence texts and notices of everything linked in
(`asciiverse/licenses/`). The X11 and SDL2 builds are not affected.

## macOS (Intel from v3.3.4-av.3, ARM from av.5)

- Intel and ARM, both built on an Intel runner (ARM runners were too
  scarce: av.3 and av.4 shipped without ARM), `MACOSX_DEPLOYMENT_TARGET`
  11.0. ARM is cross-built (from av.5): `CC="clang -arch arm64"`,
  `--host=aarch64-apple-darwin` for both configures (nothing the build
  compiles is run during it), with libpng, gdbm and gettext taken from
  Homebrew's arm64 bottles (address and sha256 from Homebrew's API) and
  `MAC_DEPS` pointing `asciiverse/build.sh` at them; the workflow checks
  that every program is arm64. libpng, GNU dbm and gettext's libintl
  (which Homebrew's gdbm calls) are linked in from Homebrew's static
  archives (`asciiverse/static-libs.sh` keeps zlib as the system's); the
  workflow fails a build that links anything outside the system.
- No chafa there (GLib does not link statically from Homebrew), so the
  pictures are the built-in ones, and no sound (it goes through ALSA).
- The server runs as it is: macOS has SysV shared memory and semaphores
  (its segment fits the default 4 MB limit). `asciiverse/build.sh` points
  autogen.sh's `libtoolize` at Homebrew's `glibtoolize`, builds the server
  serially (its `make depend` races under `-j` there) and writes the
  server's relative links with Python instead of GNU `realpath -m`.
- Smoke-tested like Linux (Play here in a 100x30 pseudo-terminal through
  BSD `script`: the server starts, the client connects and reaches the
  team screen, and no server is left behind) on Intel only: the ARM build
  cannot run on the Intel runner, so its connect test is skipped there
  and left to the catalog's own test on an ARM Mac.
- The server's configure is given gdbm's include folder: Homebrew's (in
  /opt/homebrew on ARM, which the compiler does not search) or the
  bottles'.

## Left out

- **Windows.** The server needs SysV shared memory and fork, so Play
  here and Host are Unix only.
- The X11 and SDL2 clients and sound: this edition is for terminals.
