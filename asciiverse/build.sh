#!/bin/sh
# Builds Netrek for the Asciiverse catalog into av-build/netrek/:
#   netrek          the menu (asciiverse/src/netrek-menu.c): Play here,
#                   Host, Join, Server list
#   netrek-client   the COW client with its terminal backend (term/)
#   pixmaps/        the client's ship, planet and explosion pictures
#   sounds/         our own sounds (asciiverse/sounds/make-sounds.py)
#   server/         the Vanilla server as installed (bin, lib, etc),
#                   run by the menu with its state in the state folder
#
#   sh asciiverse/build.sh            with chafa when pkg-config finds it
#   CHAFA=0 sh asciiverse/build.sh    without (the release uses chafa, so
#                                     netrek-client is GPL-3.0-or-later)
#   STATIC=1 sh asciiverse/build.sh   as the release: libpng, chafa and
#                                     GLib linked into the client, GNU dbm
#                                     into the server, from their static
#                                     archives (asciiverse/static-libs.sh),
#                                     so players need only libc, libm and
#                                     libcrypt
#
# Needs: a C compiler, autoconf, automake, libtool, pkg-config, libpng,
# gdbm (the server's player database); ALSA's headers for sound (the
# library itself is loaded at run time, so players need not have it).
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
build="$root/av-build"
out="$build/netrek"
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
[ "$jobs" -gt 4 ] && jobs=4

chafa=--with-chafa=auto
[ "${CHAFA:-}" = 0 ] && chafa=--without-chafa
static=${STATIC:-0}

rm -rf "$out"
mkdir -p "$build" "$out"

# CROSS_HOST (aarch64-apple-darwin) builds on another Mac: the workflow
# builds macOS ARM on an Intel runner with CC="clang -arch arm64", and
# MAC_DEPS is a folder with the ARM libpng, gdbm and gettext (lib/,
# include/) unpacked from Homebrew's arm64 bottles. Nothing built here is
# run during the build, so a cross build needs no more than that.
host=${CROSS_HOST:+--host=$CROSS_HOST}
brewdep() { if [ -n "${MAC_DEPS:-}" ]; then echo "$MAC_DEPS"; else brew --prefix "$1"; fi; }

# Homebrew's libtool calls itself glibtoolize; autogen.sh asks for libtoolize
if [ "$(uname -s)" = Darwin ] && ! command -v libtoolize >/dev/null; then
  mkdir -p "$build/bin"
  ln -sf "$(command -v glibtoolize)" "$build/bin/libtoolize"
  PATH="$build/bin:$PATH"
fi

# The client, in a copy of the tree so the repository stays clean.
echo "client..."
rm -rf "$build/client"
mkdir -p "$build/client"
(cd "$root" && git ls-files -z | grep -zv '^server/' | xargs -0 tar cf - ) \
  | (cd "$build/client" && tar xf -)
cd "$build/client"
sh autogen.sh >autogen.log 2>&1 || { tail -20 autogen.log; exit 1; }
if [ "$static" = 1 ]; then
  # pkg-config's answers, but with the libraries' static archives
  if [ -n "${MAC_DEPS:-}" ]; then
    PNG_LIBS="$MAC_DEPS/lib/libpng16.a -lz"
    PNG_CFLAGS="-I$MAC_DEPS/include/libpng16"
    export PNG_CFLAGS
  else
    PNG_LIBS=$(sh "$root/asciiverse/static-libs.sh" libpng)
  fi
  export PNG_LIBS
  if [ "${CHAFA:-}" != 0 ]; then
    CHAFA_LIBS=$(sh "$root/asciiverse/static-libs.sh" chafa)
    export CHAFA_LIBS
    chafa=--with-chafa
  fi
fi
./configure $host --with-backend=term "$chafa" >configure.log 2>&1 \
  || { tail -40 configure.log; exit 1; }
make -j "$jobs" >make.log 2>&1 || { tail -40 make.log; exit 1; }
cp netrek-client-cow "$out/netrek-client"
cp -R pixmaps "$out/pixmaps"
# Our own sounds (asciiverse/sounds/make-sounds.py), found as sounds/
# beside the client, which the menu runs from its own folder.
mkdir -p "$out/sounds"
cp "$root"/asciiverse/sounds/nt_*.wav "$out/sounds/"

# The server, installed into a folder of its own; the menu points it at
# the state folder through BINDIR, LIBDIR, SYSCONFDIR and LOCALSTATEDIR.
echo "server..."
rm -rf "$build/server" "$build/server-install"
mkdir -p "$build/server"
(cd "$root/server" && git ls-files -z | xargs -0 tar cf - ) \
  | (cd "$build/server" && tar xf -)
cd "$build/server"
sh autogen.sh >autogen.log 2>&1 || { tail -20 autogen.log; exit 1; }
serverld=
if [ "$static" = 1 ]; then
  # A folder holding only libgdbm.a, searched first, so -lgdbm takes it.
  if [ "$(uname -s)" = Darwin ]; then
    gdbm=$(brewdep gdbm)/lib/libgdbm.a
  else
    gdbm=$(${CC:-cc} -print-file-name=libgdbm.a)
  fi
  [ -f "$gdbm" ] || { echo "no libgdbm.a" >&2; exit 1; }
  mkdir -p "$build/static"
  ln -sf "$gdbm" "$build/static/libgdbm.a"
  serverld="-L$build/static"
  if [ "$(uname -s)" = Darwin ]; then
    # Homebrew's gdbm speaks through gettext's libintl; on ARM Homebrew is
    # in /opt/homebrew, which the compiler does not search by itself
    LIBS="$(brewdep gettext)/lib/libintl.a -liconv -framework CoreFoundation ${LIBS:-}"
    CPPFLAGS="-I$(brewdep gdbm)/include ${CPPFLAGS:-}"
    CFLAGS="${CFLAGS:--g -O2} -I$(brewdep gdbm)/include"
    export LIBS CPPFLAGS CFLAGS
  fi
fi
LDFLAGS="$serverld ${LDFLAGS:-}" \
  ./configure $host --prefix="$build/server-install" >configure.log 2>&1 \
  || { tail -40 configure.log; exit 1; }
# serially on macOS: the server's "make depend" races there under -j
sjobs=$jobs; [ "$(uname -s)" = Darwin ] && sjobs=1
make -j "$sjobs" >make.log 2>&1 || { tail -40 make.log; exit 1; }
make install >install.log 2>&1 || { tail -40 install.log; exit 1; }
mkdir -p "$out/server"
cp -R "$build/server-install/bin" "$build/server-install/lib" \
      "$build/server-install/etc" "$out/server/"
# make install links bin/netrekd to lib/newstartd by its absolute path,
# which would point nowhere once the folder is moved: relative links.
find "$out/server" -type l | while read -r link; do
  target=$(readlink "$link")
  case $target in
  "$build/server-install"/*)
    inner=$out/server/${target#"$build/server-install"/}
    ln -sfn "$(python3 -c 'import os,sys; print(os.path.relpath(sys.argv[1], sys.argv[2]))' "$inner" "$(dirname "$link")")" "$link" ;;
  /*) echo "absolute link outside the server: $link -> $target" >&2; exit 1 ;;
  esac
done

# The menu.
echo "menu..."
${CC:-cc} -O2 -Wall -Wno-format-truncation -o "$out/netrek" \
  "$root/asciiverse/src/netrek-menu.c"

# What goes with the programs: the notes and the licences.
cp "$root/asciiverse/README.md" "$out/README.md"
cp "$root/PATCHES.md" "$out/"
mkdir -p "$out/licenses"
cp "$root"/LICENSES/* "$root"/asciiverse/licenses/* "$out/licenses/"

echo "built: $out"
