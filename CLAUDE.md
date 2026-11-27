# Netrek for Asciiverse

This repo is Asciiverse's home for **Netrek** (`netrek`), the team space
battle game (1988 on, from Chris Guthrie's 1986 Xtrek): sixteen players in
four teams fight over forty planets in real time. Set up 2026-11-27 for
David; the job is `ASSIGNMENTS-2026-11-27-netrek.md` beside the games
folder. Everything from "Netrek Client COW" down is upstream's own file,
kept unchanged.

**Which rules apply.** Upstream's "How the maintainer works" section is
James Cameron's workflow for his own repo (commit on `master`, no push,
his sign-off). It does not apply here: in this repo we commit as David on
our branch `asciiverse` with the Co-Authored-By line, and push. It applies
again only to a patch written to be offered upstream (see Upstream below).
Upstream's "Project rules" do apply here: never change the network
protocol, treat every packet as hostile, keep X11 and SDL2 building.

## What is in the repo

- The client: Netrek Client COW, github.com/quozl/netrek-client-cow
  (remote `upstream`), full history, 3.3.4 the newest tag. C, a ~50
  function window layer (`Wlib.h`) with backends for X11, SDL2 and Win32.
- `server/`: the Vanilla Netrek server, github.com/quozl/netrek-server
  (remote `server`), added as a git subtree with full history, 2.20.0 the
  newest tag. Pull later upstream work with
  `git subtree pull --prefix=server server master`.
- Licence of both: the Guthrie 1986, Smith and Silvey 1989 permission
  notice (`copyright.h`, `server/include/copyright.h`), MIT-style.
  Rights are settled; nothing written later restates them.

## The plan

1. **A terminal backend for Wlib** (`term/`, `./configure
   --with-backend=term`), beside x11/ and sdl2/. Game code stays as it is;
   only the window layer is new. Model it on the SDL2 backend
   (`sdl2-theory-of-operation.md`): every window is an off-screen canvas,
   `W_Flush` composes them.
   - The tactical and galactic windows (500x500 each, lines, circles,
     bitmaps) are pictures: drawn into RGB canvases and shown with the
     Asciiverse picture modes (half blocks, sextants, Braille, chafa),
     the shared frontend in Aftershock's `src/av_*.c`
     (github.com/theasciiverse/aftershock; render thread, terminal setup,
     key decoding, pointer, pad).
   - Text windows (messages, player list, planet list, dashboard, help,
     options, menus) are real terminal text, laid out around the two
     pictures, not pixels.
   - Mouse: Netrek aims with the pointer (left fires torpedoes, middle
     phasers, right steers). Terminal mouse via SGR any-event tracking
     (Aftershock's `av_pointer.c`), mapped from cells to the picture's
     pixels. A keyboard way to aim (turn a heading with keys, fire along
     it) so it plays without a mouse too.
   - Layout follows a resize; a true `min_terminal` measured, not guessed.
2. **Play alone out of the box.** A launcher (the `netrek` binary av
   starts) that runs the bundled server on localhost with its state in
   `$XDG_STATE_HOME/netrek` (sysdef `PRET=1`, `IS_ROBOT_BY_HOST=0`, see
   `server/README.md` "Playing against robots": seven robots within half
   a minute), connects the client to it, and stops the server when the
   client quits. Plus: host a game for the LAN, join a server by name,
   and the public list from the metaserver (COW's `parsemeta.c`).
3. Asciiverse packaging as for every title: state folder, data beside the
   binary, session logging (raw input, state changes, periodic snapshot),
   sound if the terminal build can keep COW's (off in tests), a 100x30
   `.cast` preview of a robot game, catalog `.toml` and `.md` in hub.
   Linux and macOS (the server needs SysV shared memory and fork);
   Windows can be client-only, joining servers, if that builds.

## Upstream

The terminal backend is a new Wlib port and James Cameron keeps COW
active (releases this month, his own CLAUDE.md), so write it so it could
be offered upstream: his style (`STYLE` in server/, the existing
backends), `manifest` entries, no protocol change, no warnings on Ubuntu
24.04. Keep what is only ours (launcher, av packaging) outside the Wlib
port. Whether and when to offer it is David's call; never contact anyone.

## Testing

Builds under `systemd-run --user --scope -p MemoryMax=4G`, `-j4`. Tests
run in a pty sized with `stty` inside `script`, with a scratch `HOME` and
`XDG_STATE_HOME`, sound off. Live play only against our own local server
(never the public servers). Playback of a recording (`-F game.rec`)
exercises drawing with no server at all.

---

# CLAUDE.md — Netrek Client COW

Guidance for AI assistants working with the maintainer on this repository:
how the maintainer works, rules for the project, and things about the code
that are not obvious from reading it.  This file is not listed in
`manifest`, so it is not in the release tarball.

## Quick reference

| Item | Value |
|---|---|
| Maintainer's backend | X11, in `x11/` |
| Other backends | SDL2 in `sdl2/` (contributed, beta), Win32 in `win32/` |
| Default build | `./configure` selects `--with-backend=x11` |
| Program flow | `main()` → `cowmain()` → `input()`; playback is `pbmain()` |
| Netrek server port | 2592 |
| Release process | `README.releasing`; `make dist` packs the files listed in `manifest` |
| Recording and playback | `RECORDING-AND-PLAYBACK.md` |

## How the maintainer works

- Commit only when asked.  The maintainer reviews each change, and play
  tests it, before saying "reviewed, commit this" or similar.  Until then,
  leave work uncommitted.
- Commit on `master`.  Do not create branches.  The history has no merge
  commits, and releases are built from `master`.
- One commit per fix.  Each commit builds and works on its own, because the
  maintainer reviews them one at a time in gitk.  When a fix comes with a
  new or changed test, commit the test first, separately, which helps
  with bisecting.
- Update the documentation a change affects in the same commit.
- Commit messages have a short subject, optionally prefixed with the file or
  area, as in `x11window: ...`.  The body says what was wrong and how it
  showed, then what the change does.  Wrap at 72 columns.  End with
  `Signed-off-by: James Cameron <quozl@netrek.org>`, then a
  `Co-Authored-By:` line naming the model that actually did the work.
- Author and committer identity come from `GIT_AUTHOR_*` and
  `GIT_COMMITTER_*` in the environment.  Do not change git config, and do
  not pass `--author`.
- Do not push.  The maintainer pushes, sometimes from other systems, so
  `origin` can move between sessions.  Fetch before starting and before
  committing.  Rebase unpushed work onto it when asked.
- Ask before installing packages, and name them.  Add any new build
  dependency to the documentation.
- Say what was tested, how, and what could not be tested.  The maintainer
  play tests on real displays and reports back.
- Ask before changing anything outside the repository, such as the
  maintainer's display or a running server.
- When asked to pause, stop after the step in hand.

## Project rules

- Do not change the netrek network protocol.
- Treat everything from a server, a metaserver or a recording as hostile.
  Check every index, count and size taken from a packet before using it,
  as `readFromServer()` and the packet handlers do (see the fixes for
  CVE-2026-121968 and CVE-2026-121969).  Server packet validation, once
  under `#ifdef CORRUPTED_PACKETS`, is unconditional; keep it that way.
- Work on the X11 backend unless asked otherwise.  The SDL2 backend came
  from merged patches; keep it building, but do not make it the default.
  Say when a change to `Wlib.h` behaviour is made in only one backend.
- Add new files that belong in a release to `manifest`.  `CLAUDE.md` and
  `sdl2-theory-of-operation.md` were contributed, and are deliberately left
  out.
- Releases are built on Ubuntu 24.04.  Keep the build working, and free of
  warnings, there and with newer GCC.

## Build

```sh
sudo apt install libx11-dev libxt-dev libxxf86vm-dev libxrender-dev \
    libimlib2-dev libsdl-mixer1.2-dev libsdl1.2-dev
sh autogen.sh
./configure
make
```

After pulling changes that touch `configure.ac` or `system.mk.in`, run
`sh autogen.sh` and `./configure` again before `make`.

```sh
make -f system.mk foo.o   # recompile one object
make install
make clean                # removes .o and the binary
make reallyclean          # also removes config.h, system.mk, configure outputs
```

`./configure --with-backend=sdl2` builds the SDL2 backend, and
`--with-backend=auto` picks SDL2 if its development packages are present,
otherwise X11.  See [SDL2 backend](#sdl2-backend-contributed).

Standalone programs are not built by `make`; each has its compile command
in a comment at the top, as `mkkey.c` and `vidmode-reset.c` do.  The
`spike/` directory holds proofs of concept, also built by hand.

## Testing

The unit tests in `tests/` cover only the SDL2 backend, using SDL2's dummy
video and audio drivers.  All 7 suites must pass:

```sh
cd tests && make check
```

They do not exercise X11.  Test X11 changes by running the client under
Xvfb, driving it with xdotool, and taking screenshots with `import`:

```sh
Xvfb :99 -screen 0 2048x1536x24 &
DISPLAY=:99 ./netrek-client-cow --sprite-test
```

- `--sprite-test` shows the main window and animates every pixmap, with
  no server.
- Playback of a recording exercises drawing, keys and most packet handlers
  with no server: `./netrek-client-cow -F game.rec`.  Record one with
  `-f game.rec --server HOST`.
- For live tests, ask the maintainer which server to use.  Do not connect
  to the public servers in the server list, unless an operational task in
  hand needs it; then say plainly that you are connecting, and to which.
- Xvfb has no XFree86-VidMode extension.  To test full screen mode,
  preload (`LD_PRELOAD`) a small shim that provides the `XF86VidMode*`
  calls and logs them.
- Run the client from the repository directory, so that it finds
  `pixmaps/`.

Pitfalls:

- `pgrep -f` and `pkill -f` also match the shell running them when the
  pattern is in its own command line, and so can kill it.  Match on the
  process name, with `pgrep -x`, instead.
- A background job started by a non-interactive shell ignores SIGINT and
  SIGQUIT.  Start it with `env --default-signal=INT,QUIT` to test how the
  client handles them.

## Architecture

### The Wlib abstraction layer

Every platform backend implements the same ~50 windowing functions
declared in `Wlib.h`.  Game logic calls only `W_*` functions, never X11,
Win32 or SDL2 directly.

- Window lifecycle: `W_Initialize`, `W_MakeWindow`, `W_MakeTextWindow`,
  `W_MakeScrollingWindow`, `W_MakeMenu`, `W_DestroyWindow`, `W_MapWindow`,
  `W_UnmapWindow`, `W_Deinitialize`
- Drawing: `W_WriteText`, `W_WriteBitmap`, `W_OverlayBitmap`,
  `W_MakeLine`, `W_MakePhaserLine`, `W_MakeTractLine`, `W_WriteCircle`,
  `W_WriteTriangle`, `W_FillArea`, `W_ClearArea`, `W_ClearWindow`
- Events: `W_NextEvent`, `W_EventsPending`, `W_EventsQueued`,
  `W_SpNextEvent`, typed `W_EV_EXPOSE`, `W_EV_KEY`, `W_EV_BUTTON`,
  `W_EV_CLOSED`
- Fonts: `W_BigFont`, `W_RegularFont`, `W_HighlightFont`, `W_UnderlineFont`
- Colors: `W_White`, `W_Black`, `W_Red`, `W_Green`, `W_Yellow`, `W_Cyan`,
  `W_Grey`
- Misc: `W_StoreBitmap`, `W_Beep`, `W_Flush`, `W_Socket`, `W_Mono`,
  `W_FullScreenToggle`

`W_Window`, `W_Icon`, `W_Font` and `W_Color` are opaque handles, `char *`
or `int`, cast from each backend's own structures.

| Files | Backend |
|---|---|
| `x11/x11window.c`, `x11/x11sprite.c`, `x11/audio.c`, `camera.c` | X11 |
| `sdl2/sdl2window.c`, `sdl2/sdl2sprite.c` | SDL2 |
| `win32/mswindow.c`, `win32/winsprite.c`, `win32/winsndlib.c` | Win32 |

`system.mk.in` selects the backend.  Each backend's object list is gated by
an `@NO<BACKEND>@` substitution, which is `#` (commenting it out) when the
backend is not chosen.

### Build system flow

`configure.ac` → autoconf → `configure`, which writes `config.h` and
`system.mk` (from `system.mk.in`).  The top level `Makefile` is a thin shim
that runs `make -f system.mk`; all real build rules are in `system.mk`.

### Game loop

`main()` → `cowmain()` (`cowmain.c`) → `newwin()` (calls `W_Initialize`)
→ `input()`.  `input()` in `input.c` is the main event loop: a
`select()` on `W_Socket()` and the server sockets, then `W_NextEvent` or
`W_SpNextEvent`.

Playback (`-F`) runs `pbmain()` in `playback.c` instead, reading packets
from the recording.  `playback` is non-zero, and `sock` is -1, so nothing
is sent to a server.

### X11 backend

- Scaling: `--scale N` or the `scale` default sets `W_Scale`, which
  `x11_resolve_scale()` turns into `x11_scale`.  Above 1, each window draws
  into a buffer of its logical size, and XRender composites it to the
  window N times larger.  `PHYS()` and `LOGICAL()` convert between the two,
  and event coordinates are converted to logical in `W_SpNextEvent()`.
- Full screen mode (`"`) switches the video mode with the XFree86-VidMode
  extension, to 1024x768 times the scale.  The mode belongs to the X
  server and outlives the client, so it is restored however the client
  ends, including on signals.  `video_mode_initialise()` also deals with an
  X server that refuses mode changes from another machine, as when the
  display is forwarded by ssh, and with a stale record of the current mode
  left behind after xrandr.  `vidmode-reset.c` repairs a display left
  wrong.
- Imlib2 loads the PNG pixmaps (`W_GetPixmaps`, `W_ReadImage`,
  `W_DrawImage`) and writes snapshots of the tactical window (`camera.c`).

### Sound

`sound.c` uses SDL_mixer (`#ifdef HAVE_SDL`), initialised by
`Init_Sound()` from `cowmain.c`.  `x11/audio.c` and `audio.h` are an older
fork-based sound player, compiled only in X11 builds.

### Key data structures

- `struct.h`: game entities, `struct player`, `struct planet`,
  `struct torp`, `struct ship`
- `data.h` and `data.c`: global game state
- `packets.h`: wire protocol packet structures, shared with the server
- `defs.h`: game constants, such as galaxy size, speeds and window sizes

### Window naming

The main windows are global `W_Window` variables in `data.c`: `w` is the
tactical (local) window, `mapw` the galactic window, and `baseWin` the
parent of both.  Others include `tstatw`, `statwin`, `messagew` and
`phaserWindow`.  Before entering the game, `w` is also the team selection
window, where the server's message of the day is shown.

### SDL2 backend (contributed)

The SDL2 backend is in beta.  `sdl2-theory-of-operation.md` describes it in
detail.  In brief:

- One SDL window; each `W_Window` is an `SDL_TEXTUREACCESS_TARGET`
  texture, and `W_Flush()` composites the mapped ones.
- `W_Socket()` returns the read end of a self-pipe, written by
  `W_EventsQueuedCk()` when SDL events are pending, so that the
  `select()` in `input()` works unchanged.
- Text is drawn by SDL2_ttf from a glyph atlas, using
  `fonts/DejaVuSansMono.ttf` or a system font.
- `sound.c` maps `HAVE_SDL2` to `HAVE_SDL`, and differs only in
  `Init_Sound()`.
- `sdl2_test_translate()`, under `#ifdef UNIT_TEST`, lets the unit tests
  inject mouse button events, which the dummy driver filters on macOS.

To build it, and the macOS app bundle:

```sh
brew install sdl2 sdl2_image sdl2_ttf sdl2_mixer dylibbundler   # macOS
sh autogen.sh
./configure --with-backend=sdl2
make
make bundle      # macOS: builds Netrek.app
```

To run one unit test, from the project root so that the font is found:

```sh
cd tests && make test_drawing && cd ..
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy tests/test_drawing
```
