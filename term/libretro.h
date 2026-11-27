/* libretro.h, the part av_keys.c uses: key numbers and modifier bits.
 *
 * av_keys.c comes from Aftershock, a libretro frontend, and names keys by
 * libretro's RETROK_* numbers.  Netrek has no libretro, so this header
 * gives those names the same values libretro.h does (below 128 they are
 * ASCII).  termwindow.c turns them into Netrek's key characters.
 */
#ifndef TERM_LIBRETRO_KEYS_H
#define TERM_LIBRETRO_KEYS_H

enum retro_key {
    RETROK_BACKSPACE = 8,
    RETROK_TAB = 9,
    RETROK_RETURN = 13,
    RETROK_ESCAPE = 27,
    RETROK_SPACE = 32,
    RETROK_BACKQUOTE = 96,
    RETROK_DELETE = 127,
    RETROK_UP = 273,
    RETROK_DOWN = 274,
    RETROK_RIGHT = 275,
    RETROK_LEFT = 276,
    RETROK_INSERT = 277,
    RETROK_HOME = 278,
    RETROK_END = 279,
    RETROK_PAGEUP = 280,
    RETROK_PAGEDOWN = 281,
    RETROK_F1 = 282,
    RETROK_F2 = 283,
    RETROK_F3 = 284,
    RETROK_F4 = 285,
    RETROK_F5 = 286,
    RETROK_F6 = 287,
    RETROK_F7 = 288,
    RETROK_F8 = 289,
    RETROK_F9 = 290,
    RETROK_F10 = 291,
    RETROK_F11 = 292,
    RETROK_F12 = 293,
    RETROK_RSHIFT = 303,
    RETROK_LSHIFT = 304,
    RETROK_RCTRL = 305,
    RETROK_LCTRL = 306,
    RETROK_RALT = 307,
    RETROK_LALT = 308,
    RETROK_LAST
};

enum retro_mod {
    RETROKMOD_NONE = 0x0000,
    RETROKMOD_SHIFT = 0x01,
    RETROKMOD_CTRL = 0x02,
    RETROKMOD_ALT = 0x04,
    RETROKMOD_META = 0x08
};

#endif
