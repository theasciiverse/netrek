/* termwindow.h - internal types for the terminal Wlib backend */

#ifndef _h_termwindow
#define _h_termwindow

#include <stdint.h>

#ifndef _h_Wlib
typedef char *W_Window;
#endif

#define TWIN_GRAPH   1
#define TWIN_TEXT    2
#define TWIN_MENU    3
#define TWIN_SCROLL  4

#define TERM_NCOLORS 12

/* One character of a window's text grid.  ch 0 is empty; bg TERM_NOBG
 * leaves the paper as it is. */
#define TERM_NOBG 0xff
struct term_cell {
  uint32_t ch;
  uint8_t fg, bg;
};

/* Text written into a graphics window, kept at its pixel position so that
 * a picture window can show it as terminal text. */
#define TERM_ITEM_MAX 96
struct term_item {
  int x, y, len, color;
  char text[TERM_ITEM_MAX];
};

#define TERM_SCROLL_KEEP 200
#define TERM_TEXT_MAX 160
struct term_line {
  char text[TERM_TEXT_MAX];
  int color;
};

struct term_menuitem {
  char text[TERM_TEXT_MAX];
  int column, color;
};

struct term_window {
  char *name;
  int type;                     /* TWIN_* */
  int x, y;                     /* pixels, relative to the parent */
  int width, height;            /* pixels */
  int cols, rows;               /* text grid */
  struct term_window *parent;
  int mapped, border, border_color;
  int mapseq;                   /* order of mapping, for popups */
  int seen;                     /* has had a place on the screen */
  int tiled;                    /* W_TileWindow: shown as not available */
  int put_away;                 /* unmapped by the layout for want of room */
  uint32_t *px;                 /* GRAPH: width x height, 0xRRGGBB */
  struct term_cell *cells;      /* cols x rows */
  struct term_item *items;
  int nitems, capitems;
  struct term_line *lines;      /* SCROLL: a ring of TERM_SCROLL_KEEP */
  int nlines, firstline;
  struct term_menuitem *menu;   /* MENU: rows entries */
  void (*handle_keydown) (void *ev);
  void (*handle_keyup) (void *ev);
  void (*handle_button) (void *ev);
  void (*handle_expose) (void *ev);
};

/* W_Icon is a cast of this. */
struct term_icon {
  int width, height;
  unsigned char *bits;          /* one byte a pixel */
  struct term_window *target;
};

extern int term_dirty;
extern const uint32_t term_palette[TERM_NCOLORS];

/* Drawing helpers shared with termsprite.c. */
void term_blend_rgba(struct term_window *w, int x, int y, int width,
                     int height, const uint8_t *rgba, int stride);
void term_fill_px(struct term_window *w, int x, int y, int width,
                  int height, uint32_t rgb);

/* Sprites and bitmaps drawn into the tactical window are kept as a list
 * and drawn enlarged at the terminal's resolution (termwindow.c).  Each
 * returns 1 when it took the drawing, 0 when it is for the canvas. */
int term_sprite_capture(struct term_window *w, int x, int y, int width,
                        int height, const uint8_t *rgba, int stride);
void term_sprite_forget(const uint8_t *rgba, size_t len);

/* termsprite.c */
void term_GetPixmaps(W_Window tactical, W_Window galactic);

/* termoverlay.c: the text laid over the picture, handed to the render
 * thread.  A cell with ch 0 shows the picture; paper TERM_PAPER_PICTURE
 * is the picture darkened. */
#define TERM_PAPER_PICTURE 0xffffffffu
struct term_ocell {
  uint32_t ch, ink, paper;
};
void term_overlay_submit(const struct term_ocell *cells, int cols, int rows);

/* Before the server list runs the chosen game in its place. */
void term_hand_over(void);

#endif /* _h_termwindow */
