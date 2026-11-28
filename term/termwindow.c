/* termwindow.c - a Wlib backend for a text terminal.
 *
 * Every W_Window keeps its contents off screen, as in the SDL2 backend:
 * graphics windows a pixel canvas, every window a grid of text.  W_Flush()
 * lays the windows out over the terminal and composes one frame:
 *
 *  - the tactical ("local") and galactic ("map") windows, with their child
 *    windows, are pictures.  Their canvases are scaled into an RGB frame
 *    that the presentation thread (av_render.c) turns into half blocks,
 *    sextants, Braille or chafa's symbols.  Text written into them is not
 *    drawn as pixels but laid over the picture as terminal characters.
 *
 *  - every other window (dashboard, messages, player list, menus, help) is
 *    shown as terminal text, docked below or beside the pictures, or as a
 *    framed popup over them when it does not belong to the dock.
 *
 * Input comes from the terminal on stdin: keys as characters, the pointer
 * through SGR mouse reports (pixel coordinates where the terminal gives
 * them), and a keyboard way to aim: Left and Right turn an aim marker
 * around the ship, Up steers along it, and while it shows, directional
 * keys (torpedo, phaser) fire along it.
 *
 * W_Socket() is stdin, so the select() in input() works unchanged.
 * stdout and stderr are redirected away from the terminal (to the file in
 * NETREK_LOG, or a temporary file), and the last lines are shown when the
 * client ends.
 */

#include "config.h"

#ifdef HAVE_TERM

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "Wlib.h"
#include "defs.h"
#include "struct.h"
#include "data.h"
#include "defaults.h"

#include "termwindow.h"
#include "av_clock.h"
#include "av_keys.h"
#include "av_pictures.h"
#include "av_render.h"
#include "av_term.h"
#include "libretro.h"

#ifdef WINDOWMAKER
char **wm_argv;
int wm_argc;
#endif

/* =========================================================================
 * Wlib globals
 * ========================================================================= */

static int fi0 = 0, fi1 = 1, fi2 = 2, fi3 = 3;
W_Font W_BigFont = (W_Font) & fi0;
W_Font W_RegularFont = (W_Font) & fi1;
W_Font W_HighlightFont = (W_Font) & fi2;
W_Font W_UnderlineFont = (W_Font) & fi3;
W_Font W_IndyFont = (W_Font) & fi1;
W_Font W_MyPlanetFont, W_FriendlyPlanetFont, W_EnemyPlanetFont;

int W_BigTextwidth = 6, W_BigTextheight = 10;
int W_Textwidth = 6, W_Textheight = 10;
int W_FastClear = 1;

W_Color W_White = 0;
W_Color W_Black = 1;
W_Color W_Red = 2;
W_Color W_Green = 3;
W_Color W_Yellow = 4;
W_Color W_Cyan = 5;
W_Color W_Grey = 6;
#ifdef RACE_COLORS
W_Color W_Rom = 7;
W_Color W_Kli = 8;
W_Color W_Fed = 9;
W_Color W_Ori = 10;
W_Color W_Ind = 11;
#endif

const uint32_t term_palette[TERM_NCOLORS] = {
  0xffffff,                     /* white */
  0x000000,                     /* black */
  0xff3c32,                     /* red */
  0x3cdc46,                     /* green */
  0xffe03c,                     /* yellow */
  0x3cdcff,                     /* cyan */
  0x8c8c8c,                     /* grey */
  0xff3c32,                     /* Romulan: red, as X11 resolves it */
  0x3cdc46,                     /* Klingon: green */
  0xffe03c,                     /* Federation: yellow */
  0x3cdcff,                     /* Orion: cyan */
  0x8c8c8c,                     /* Independent: grey */
};

/* Text is drawn a little softer than the pictures' pure colours. */
static uint32_t ink(int color)
{
  if (color < 0 || color >= TERM_NCOLORS)
    color = 0;
  if (color == W_Black)
    return 0x000000;
  if (color == W_Grey)
    return 0xa0a0a0;
  if (color == W_White)
    return 0xe6e6e6;
  return term_palette[color];
}

#define WIN_EDGE 5              /* as in the X11 backend */
#define MENU_PAD 6

int term_dirty = 1;

/* =========================================================================
 * Window table
 * ========================================================================= */

#define MAX_WINDOWS 256
static struct term_window *wins[MAX_WINDOWS];
static int nwins;
static void spr_drop_window(const struct term_window *w);  /* "Enlarged sprites" */
static int mapseq;

static struct term_window *win_of(W_Window w)
{
  return (struct term_window *) w;
}

static int is_named(const struct term_window *w, const char *name)
{
  return w && w->name && strcmp(w->name, name) == 0;
}

static struct term_window *find_named(const char *name)
{
  int i;

  for (i = nwins - 1; i >= 0; i--)
    if (is_named(wins[i], name))
      return wins[i];
  return NULL;
}

static int win_exists(const struct term_window *w)
{
  int i;

  for (i = 0; i < nwins; i++)
    if (wins[i] == w)
      return 1;
  return 0;
}

/* The tactical and galactic windows, shown as pictures. */
static int is_picture(const struct term_window *w)
{
  return is_named(w, "local") || is_named(w, "map");
}

/* The picture a window belongs to, or NULL. */
static struct term_window *picture_of(struct term_window *w)
{
  for (; w; w = w->parent)
    if (is_picture(w))
      return w;
  return NULL;
}

/* Rows of a graphics window's text grid.  Small windows (the dashboard,
 * the message and warning lines) space text 13 to 14 pixels apart, so
 * they get a row per line; tall ones use the font height. */
static int graph_rows(int height)
{
  int r;

  if (height < 64)
    r = (height + 2) / 13;
  else
    r = height / W_Textheight;
  return r < 1 ? 1 : r;
}

static void alloc_grid(struct term_window *w, int cols, int rows)
{
  if (cols < 1)
    cols = 1;
  if (rows < 1)
    rows = 1;
  free(w->cells);
  w->cols = cols;
  w->rows = rows;
  w->cells = calloc((size_t) cols * rows, sizeof(struct term_cell));
  if (!w->cells)
    {
      w->cols = w->rows = 0;
      return;
    }
  for (int i = 0; i < cols * rows; i++)
    w->cells[i].bg = TERM_NOBG;
}

static void alloc_canvas(struct term_window *w)
{
  free(w->px);
  w->px = NULL;
  if (w->type != TWIN_GRAPH || w->width <= 0 || w->height <= 0)
    return;
  w->px = calloc((size_t) w->width * w->height, sizeof(uint32_t));
}

static struct term_window *make_win(const char *name, int x, int y,
                                    int width, int height, int type,
                                    W_Window parent, int border)
{
  struct term_window *w = calloc(1, sizeof(*w));

  if (!w)
    {
      fprintf(stderr, "termwindow: out of memory\n");
      exit(1);
    }
  w->name = strdup(name ? name : "");
  w->type = type;
  w->x = x;
  w->y = y;
  w->width = width;
  w->height = height;
  w->parent = win_of(parent);
  w->border = border;
  w->border_color = W_White;
  if (nwins < MAX_WINDOWS)
    wins[nwins++] = w;
  else
    fprintf(stderr, "termwindow: too many windows\n");
  term_dirty = 1;
  return w;
}

/* =========================================================================
 * Window creation and life
 * ========================================================================= */

W_Window W_MakeWindow(char *name, int x, int y, int width, int height,
                      W_Window parent, int border, W_Color color)
{
  struct term_window *w = make_win(name, x, y, width, height, TWIN_GRAPH,
                                   parent, border);

  w->border_color = color;
  alloc_canvas(w);
  alloc_grid(w, (width + W_Textwidth - 1) / W_Textwidth, graph_rows(height));
  return (W_Window) w;
}

W_Window W_MakeTextWindow(char *name, int x, int y, int width, int height,
                          W_Window parent, int border)
{
  struct term_window *w = make_win(name, x, y,
                                   width * W_Textwidth + WIN_EDGE * 2,
                                   height * W_Textheight + MENU_PAD * 2,
                                   TWIN_TEXT, parent, border);

  alloc_grid(w, width, height);
  return (W_Window) w;
}

W_Window W_MakeScrollingWindow(char *name, int x, int y, int width,
                               int height, W_Window parent, int border)
{
  struct term_window *w = make_win(name, x, y,
                                   width * W_Textwidth + WIN_EDGE * 2,
                                   height * W_Textheight + MENU_PAD * 2,
                                   TWIN_SCROLL, parent, border);

  w->cols = width;
  w->rows = height;
  w->lines = calloc(TERM_SCROLL_KEEP, sizeof(struct term_line));
  return (W_Window) w;
}

W_Window W_MakeMenu(char *name, int x, int y, int width, int height,
                    W_Window parent, int border)
{
  struct term_window *w = make_win(name, x, y,
                                   width * W_Textwidth + WIN_EDGE * 2,
                                   height * (W_Textheight + MENU_PAD * 2),
                                   TWIN_MENU, parent, border);

  w->cols = width;
  w->rows = height;
  w->menu = calloc(height > 0 ? height : 1, sizeof(struct term_menuitem));
  return (W_Window) w;
}

static void push_expose(struct term_window *w);

void W_MapWindow(W_Window window)
{
  struct term_window *w = win_of(window);

  if (!w || w->mapped)
    return;
  w->mapped = 1;
  w->put_away = 0;
  w->mapseq = ++mapseq;
  term_dirty = 1;
  /* X11 sends an expose on mapping, and some windows draw only then. */
  if (w->type == TWIN_GRAPH || w->type == TWIN_TEXT)
    push_expose(w);
}

void W_UnmapWindow(W_Window window)
{
  struct term_window *w = win_of(window);

  if (!w)
    return;
  w->mapped = 0;
  w->put_away = 0;
  term_dirty = 1;
}

int W_IsMapped(W_Window window)
{
  struct term_window *w = win_of(window);

  /* X11 counts a window as mapped only while its parents are too. */
  for (; w; w = w->parent)
    if (!w->mapped)
      return 0;
  return window != NULL;
}

static void drop_events_for(struct term_window *w);

void W_DestroyWindow(W_Window window)
{
  struct term_window *w = win_of(window);
  int i;

  if (!w)
    return;
  spr_drop_window(w);
  for (i = 0; i < nwins; i++)
    {
      if (wins[i] == w)
        {
          memmove(&wins[i], &wins[i + 1],
                  (size_t) (nwins - i - 1) * sizeof(wins[0]));
          nwins--;
          i--;
        }
      else if (wins[i]->parent == w)
        wins[i]->parent = NULL;
    }
  drop_events_for(w);
  free(w->name);
  free(w->px);
  free(w->cells);
  free(w->items);
  free(w->lines);
  free(w->menu);
  free(w);
  term_dirty = 1;
}

void W_ResizeWindow(W_Window window, int neww, int newh)
{
  struct term_window *w = win_of(window);

  if (!w)
    return;
  w->width = neww;
  w->height = newh;
  if (w->type == TWIN_GRAPH)
    {
      alloc_canvas(w);
      alloc_grid(w, (neww + W_Textwidth - 1) / W_Textwidth,
                 graph_rows(newh));
      w->nitems = 0;
    }
  term_dirty = 1;
}

void W_ResizeTextWindow(W_Window window, int neww, int newh)
{
  struct term_window *w = win_of(window);

  if (!w)
    return;
  w->width = neww * W_Textwidth + WIN_EDGE * 2;
  w->height = newh * W_Textheight + MENU_PAD * 2;
  if (w->type == TWIN_TEXT)
    alloc_grid(w, neww, newh);
  else
    {
      w->cols = neww;
      w->rows = newh;
    }
  term_dirty = 1;
}

void W_ReinitMenu(W_Window window, int neww, int newh)
{
  struct term_window *w = win_of(window);

  if (!w || w->type != TWIN_MENU)
    return;
  free(w->menu);
  w->cols = neww;
  w->rows = newh;
  w->width = neww * W_Textwidth + WIN_EDGE * 2;
  w->height = newh * (W_Textheight + MENU_PAD * 2);
  w->menu = calloc(newh > 0 ? newh : 1, sizeof(struct term_menuitem));
  term_dirty = 1;
}

void W_ResizeMenu(W_Window window, int neww, int newh)
{
  W_ReinitMenu(window, neww, newh);
}

void W_DestroyMenu(W_Window window)
{
  W_DestroyWindow(window);
}

int W_WindowWidth(W_Window window)
{
  struct term_window *w = win_of(window);

  return w ? w->width : 0;
}

int W_WindowHeight(W_Window window)
{
  struct term_window *w = win_of(window);

  return w ? w->height : 0;
}

void W_RenameWindow(W_Window window, char *str)
{
  (void) window;
  (void) str;
}

void W_SetWindowName(W_Window window, char *name)
{
  (void) window;
  (void) name;
}

void W_SetIconWindow(W_Window main, W_Window icon)
{
  (void) main;
  (void) icon;
}

void W_SetSensitive(W_Window w, int v)
{
  (void) w;
  (void) v;
}

void W_ChangeBorder(W_Window window, int color)
{
  struct term_window *w = win_of(window);

  if (w && w->border_color != color)
    {
      w->border_color = color;
      term_dirty = 1;
    }
}

void W_SetBackgroundPixmap(W_Window w, unsigned long bg)
{
  (void) w;
  (void) bg;
}

void W_UnsetBackgroundPixmap(W_Window w)
{
  (void) w;
}

/* X11 stipples a window with a pattern, as the team boxes of teams that
 * cannot be joined are; here the window is drawn dim and shaded. */
void W_TileWindow(W_Window window, W_Icon bit)
{
  struct term_window *w = win_of(window);

  (void) bit;
  if (w && !w->tiled)
    {
      w->tiled = 1;
      term_dirty = 1;
    }
}

void W_UnTileWindow(W_Window window)
{
  struct term_window *w = win_of(window);

  if (w && w->tiled)
    {
      w->tiled = 0;
      term_dirty = 1;
    }
}

void W_GalacticBgd(int which)
{
  (void) which;
}

void W_LocalBgd(int which)
{
  (void) which;
}

void W_SetBackground(W_Window w, int which)
{
  (void) w;
  (void) which;
}

void W_GetPixmaps(W_Window t, W_Window g)
{
  term_GetPixmaps(t, g);
}

/* =========================================================================
 * Pixels
 * ========================================================================= */

static uint32_t rgb_of(int color)
{
  if (color < 0 || color >= TERM_NCOLORS)
    color = 0;
  return term_palette[color];
}

static inline void plot(struct term_window *w, int x, int y, uint32_t c)
{
  if (x >= 0 && y >= 0 && x < w->width && y < w->height)
    w->px[(size_t) y * w->width + x] = c;
}

void term_fill_px(struct term_window *w, int x, int y, int width,
                  int height, uint32_t rgb)
{
  int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
  int x1 = x + width, y1 = y + height;

  if (!w || !w->px)
    return;
  if (x1 > w->width)
    x1 = w->width;
  if (y1 > w->height)
    y1 = w->height;
  for (int yy = y0; yy < y1; yy++)
    for (int xx = x0; xx < x1; xx++)
      w->px[(size_t) yy * w->width + xx] = rgb;
  term_dirty = 1;
}

void term_blend_rgba(struct term_window *w, int x, int y, int width,
                     int height, const uint8_t * rgba, int stride)
{
  if (!w || !w->px)
    return;
  for (int j = 0; j < height; j++)
    {
      int yy = y + j;

      if (yy < 0 || yy >= w->height)
        continue;
      for (int i = 0; i < width; i++)
        {
          int xx = x + i;
          const uint8_t *p = rgba + (size_t) j * stride + (size_t) i * 4;
          uint32_t *d;

          if (xx < 0 || xx >= w->width || p[3] < 16)
            continue;
          d = &w->px[(size_t) yy * w->width + xx];
          if (p[3] >= 240)
            *d = ((uint32_t) p[0] << 16) | ((uint32_t) p[1] << 8) | p[2];
          else
            {
              unsigned a = p[3], na = 255 - a;
              unsigned r = (p[0] * a + ((*d >> 16) & 255) * na) / 255;
              unsigned g = (p[1] * a + ((*d >> 8) & 255) * na) / 255;
              unsigned b = (p[2] * a + (*d & 255) * na) / 255;

              *d = (r << 16) | (g << 8) | b;
            }
        }
    }
  term_dirty = 1;
}

static void line_px(struct term_window *w, int x0, int y0, int x1, int y1,
                    uint32_t c, int dash)
{
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int err = dx + dy, n = 0, guard = 0;

  if (!w->px)
    return;
  for (;;)
    {
      if (!dash || n % dash == 0)
        plot(w, x0, y0, c);
      n++;
      if ((x0 == x1 && y0 == y1) || ++guard > 20000)
        break;
      int e2 = 2 * err;

      if (e2 >= dy)
        {
          err += dy;
          x0 += sx;
        }
      if (e2 <= dx)
        {
          err += dx;
          y0 += sy;
        }
    }
  term_dirty = 1;
}

/* =========================================================================
 * Text grids and items
 * ========================================================================= */

/* Grid row for a pixel y in a graphics window. */
static int grid_row(const struct term_window *w, int y)
{
  int r;

  if (w->height <= 0)
    return 0;
  r = (int) ((long) y * w->rows / w->height);
  if (r < 0)
    r = 0;
  if (r >= w->rows)
    r = w->rows - 1;
  return r;
}

static int grid_col(int x)
{
  return (x + W_Textwidth / 2) / W_Textwidth;
}

static void grid_put(struct term_window *w, int col, int row, const char *s,
                     int len, int color, int clear_bg)
{
  if (!w->cells || row < 0 || row >= w->rows)
    return;
  for (int i = 0; i < len && s[i]; i++)
    {
      int c = col + i;
      unsigned char ch = (unsigned char) s[i];
      struct term_cell *k;

      if (c < 0 || c >= w->cols)
        continue;
      k = &w->cells[row * w->cols + c];
      k->ch = (ch >= 32 && ch < 127) ? ch : ' ';
      k->fg = (uint8_t) color;
      if (clear_bg)
        k->bg = TERM_NOBG;
    }
  term_dirty = 1;
}

/* Cells [c0,c1) x [r0,r1): ch cleared when clear_ch, bg set. */
static void grid_fill(struct term_window *w, int c0, int r0, int c1, int r1,
                      int clear_ch, int bg)
{
  if (!w->cells)
    return;
  if (c0 < 0)
    c0 = 0;
  if (r0 < 0)
    r0 = 0;
  if (c1 > w->cols)
    c1 = w->cols;
  if (r1 > w->rows)
    r1 = w->rows;
  for (int r = r0; r < r1; r++)
    for (int c = c0; c < c1; c++)
      {
        struct term_cell *k = &w->cells[r * w->cols + c];

        if (clear_ch)
          k->ch = 0;
        k->bg = (uint8_t) bg;
      }
  term_dirty = 1;
}

/* A pixel rectangle of a graphics window to grid cells: a cell is taken
 * when the rectangle covers its middle. */
static void px_to_cells(const struct term_window *w, int x, int y, int width,
                        int height, int *c0, int *r0, int *c1, int *r1)
{
  int rh = w->rows > 0 ? w->height / w->rows : W_Textheight;

  if (rh < 1)
    rh = 1;
  *c0 = (x + W_Textwidth / 2) / W_Textwidth;
  *c1 = (x + width + W_Textwidth / 2) / W_Textwidth;
  *r0 = (int) (((long) y * w->rows + w->height / 2) / (w->height ? w->height : 1));
  *r1 = (int) (((long) (y + height) * w->rows + w->height / 2) /
               (w->height ? w->height : 1));
  if (*r1 <= *r0 && height >= rh / 2)
    *r1 = *r0 + 1;
  if (*c1 <= *c0 && width >= W_Textwidth / 2)
    *c1 = *c0 + 1;
}

static void items_clear_rect(struct term_window *w, int x, int y, int width,
                             int height)
{
  int i = 0;

  while (i < w->nitems)
    {
      struct term_item *t = &w->items[i];
      int tx1 = t->x + t->len * W_Textwidth, ty1 = t->y + W_Textheight;

      if (t->x < x + width && tx1 > x && t->y < y + height && ty1 > y)
        {
          w->items[i] = w->items[--w->nitems];
          term_dirty = 1;
        }
      else
        i++;
    }
}

static void item_add(struct term_window *w, int x, int y, const char *s,
                     int len, int color)
{
  struct term_item *t = NULL;
  int i;

  if (len > TERM_ITEM_MAX - 1)
    len = TERM_ITEM_MAX - 1;
  for (i = 0; i < w->nitems; i++)
    if (w->items[i].x == x && w->items[i].y == y)
      {
        t = &w->items[i];
        break;
      }
  if (!t)
    {
      if (w->nitems == w->capitems)
        {
          int cap = w->capitems ? w->capitems * 2 : 32;
          struct term_item *n;

          if (cap > 4096)
            return;
          n = realloc(w->items, (size_t) cap * sizeof(*n));
          if (!n)
            return;
          w->items = n;
          w->capitems = cap;
        }
      t = &w->items[w->nitems++];
    }
  t->x = x;
  t->y = y;
  t->color = color;
  memcpy(t->text, s, (size_t) len);
  t->text[len] = 0;
  t->len = (int) strlen(t->text);
  term_dirty = 1;
}

/* =========================================================================
 * Enlarged sprites
 * ========================================================================= */

/* The tactical window is 500 pixels wide and a terminal shows it in about
 * two hundred, so a 20 pixel ship would be a smudge of a few cells whose
 * heading cannot be read; the galactic map's planets fare the same.
 * Sprites and bitmaps drawn into the two pictures are kept in this list
 * instead of the canvas and drawn at the terminal's resolution, enlarged
 * about their centres (see draw_sprites).  Positions are the game's own:
 * only the pictures grow.  An entry lives until the game clears its
 * rectangle, as its pixels would. */
struct term_spr {
  const struct term_window *win;
  int x, y, width, height;      /* in the window, as the game drew it */
  const uint8_t *rgba;          /* a sprite view, or NULL */
  int stride;
  const struct term_icon *icon; /* a bitmap, or NULL */
  uint32_t rgb;                 /* a bitmap's colour */
};

#define MAX_SPRS 1024
static struct term_spr sprs[MAX_SPRS];
static int nsprs;

static int captures(const struct term_window *w)
{
  static int small = -1;

  if (small < 0)
    small = getenv("NETREK_SMALL_SPRITES") != NULL;
  return !small && w && w->type == TWIN_GRAPH && is_picture(w);
}

static void spr_drop_window(const struct term_window *w)
{
  int i = 0;

  while (i < nsprs)
    if (sprs[i].win == w)
      sprs[i] = sprs[--nsprs];
    else
      i++;
}

static void spr_add(struct term_window *w, const struct term_spr *e)
{
  /* The same picture again in the same place replaces the old one. */
  for (int i = 0; i < nsprs; i++)
    if (sprs[i].win == e->win && sprs[i].x == e->x && sprs[i].y == e->y &&
        sprs[i].width == e->width && sprs[i].height == e->height &&
        sprs[i].rgba == e->rgba && sprs[i].icon == e->icon)
      {
        sprs[i] = *e;
        term_dirty = 1;
        return;
      }
  if (nsprs == MAX_SPRS)
    {
      memmove(sprs, sprs + 1, (MAX_SPRS - 1) * sizeof(*sprs));
      nsprs--;
    }
  (void) w;
  sprs[nsprs++] = *e;
  term_dirty = 1;
}

int term_sprite_capture(struct term_window *w, int x, int y, int width,
                        int height, const uint8_t *rgba, int stride)
{
  struct term_spr e;

  if (!captures(w) || !rgba)
    return 0;
  memset(&e, 0, sizeof(e));
  e.win = w;
  e.x = x;
  e.y = y;
  e.width = width;
  e.height = height;
  e.rgba = rgba;
  e.stride = stride;
  spr_add(w, &e);
  return 1;
}

void term_sprite_forget(const uint8_t *rgba, size_t len)
{
  int i = 0;

  if (!rgba)
    return;
  while (i < nsprs)
    if (sprs[i].rgba >= rgba && sprs[i].rgba < rgba + len)
      sprs[i] = sprs[--nsprs];
    else
      i++;
}

static int icon_capture(struct term_window *w, int x, int y,
                        const struct term_icon *icon, uint32_t rgb)
{
  struct term_spr e;

  if (!captures(w))
    return 0;
  memset(&e, 0, sizeof(e));
  e.win = w;
  e.x = x;
  e.y = y;
  e.width = icon->width;
  e.height = icon->height;
  e.icon = icon;
  e.rgb = rgb;
  spr_add(w, &e);
  return 1;
}

/* Entries whose rectangle a clear touches go, as their pixels would. */
static void spr_clear(const struct term_window *w, int x, int y, int width,
                      int height)
{
  int i = 0;

  while (i < nsprs)
    {
      const struct term_spr *e = &sprs[i];

      if (e->win == w && e->x < x + width && e->x + e->width > x &&
          e->y < y + height && e->y + e->height > y)
        {
          sprs[i] = sprs[--nsprs];
          term_dirty = 1;
        }
      else
        i++;
    }
}

/* How much the pictures grow: a ship (20 pixels) is drawn about
 * SHIP_CELLS cells wide, never smaller than the game drew it and at most
 * three times; planets and other large pictures grow half as much.  On
 * the galactic map, where X11 draws a planet about 3% of the map's
 * width, it is drawn MAP_GROW times larger, about 5%, at any size. */
#define SHIP_CELLS 9.0
#define MAP_GROW 1.6
#define MAX_GROW 3.0

static double grow_for(const struct term_spr *e, double cells_per_px)
{
  double g = SHIP_CELLS / (20.0 * cells_per_px);

  if (is_named(e->win, "map"))
    return MAP_GROW;
  if (g < 1.0)
    g = 1.0;
  if (g > MAX_GROW)
    g = MAX_GROW;
  if (e->width >= 28 || e->height >= 28)
    g = 1.0 + (g - 1.0) / 2.0;
  return g;
}

static int spr_pixel(const struct term_spr *e, int u, int v, uint32_t *rgb)
{
  if (e->icon)
    {
      if (!e->icon->bits[v * e->icon->width + u])
        return 0;
      *rgb = e->rgb;
      return 1;
    }
  else
    {
      const uint8_t *p = e->rgba + (size_t) v * e->stride + (size_t) u * 4;

      if (p[3] < 128)
        return 0;
      *rgb = ((uint32_t) p[0] << 16) | ((uint32_t) p[1] << 8) | p[2];
      return 1;
    }
}

/* =========================================================================
 * Drawing
 * ========================================================================= */

void W_ClearWindow(W_Window window)
{
  struct term_window *w = win_of(window);

  if (!w)
    return;
  switch (w->type)
    {
    case TWIN_GRAPH:
      if (w->px)
        memset(w->px, 0, (size_t) w->width * w->height * sizeof(uint32_t));
      spr_drop_window(w);
      w->nitems = 0;
      grid_fill(w, 0, 0, w->cols, w->rows, 1, TERM_NOBG);
      break;
    case TWIN_TEXT:
      grid_fill(w, 0, 0, w->cols, w->rows, 1, TERM_NOBG);
      break;
    case TWIN_SCROLL:
      w->nlines = 0;
      w->firstline = 0;
      break;
    case TWIN_MENU:
      for (int i = 0; i < w->rows; i++)
        w->menu[i].text[0] = 0;
      break;
    }
  term_dirty = 1;
}

void W_ClearArea(W_Window window, int x, int y, int width, int height)
{
  struct term_window *w = win_of(window);

  if (!w)
    return;
  if (w->type == TWIN_GRAPH)
    {
      int c0, r0, c1, r1;

      term_fill_px(w, x, y, width, height, 0);
      spr_clear(w, x, y, width, height);
      items_clear_rect(w, x, y, width, height);
      px_to_cells(w, x, y, width, height, &c0, &r0, &c1, &r1);
      grid_fill(w, c0, r0, c1, r1, 1, TERM_NOBG);
    }
  else if (w->type == TWIN_TEXT)
    grid_fill(w, x, y, x + width, y + height, 1, TERM_NOBG);
  term_dirty = 1;
}

void W_CacheClearArea(W_Window window, int x, int y, int width, int height)
{
  W_ClearArea(window, x, y, width, height);
}

void W_FlushClearAreaCache(W_Window window)
{
  (void) window;
}

void W_FillArea(W_Window window, int x, int y, int width, int height,
                W_Color color)
{
  struct term_window *w = win_of(window);
  int bg = color == W_Black ? TERM_NOBG : color;

  if (!w)
    return;
  if (w->type == TWIN_GRAPH)
    {
      int c0, r0, c1, r1;

      term_fill_px(w, x, y, width, height, rgb_of(color));
      px_to_cells(w, x, y, width, height, &c0, &r0, &c1, &r1);
      grid_fill(w, c0, r0, c1, r1, 0, bg);
    }
  else if (w->type == TWIN_TEXT)
    grid_fill(w, x, y, x + width, y + height, 0, bg);
}

void W_MakeLine(W_Window window, int x0, int y0, int x1, int y1,
                W_Color color)
{
  struct term_window *w = win_of(window);

  if (w && w->px)
    line_px(w, x0, y0, x1, y1, rgb_of(color), 0);
}

void W_MakeTractLine(W_Window window, int x0, int y0, int x1, int y1,
                     W_Color color)
{
  struct term_window *w = win_of(window);

  if (w && w->px)
    line_px(w, x0, y0, x1, y1, rgb_of(color), 5);
}

void W_MakePhaserLine(W_Window window, int x0, int y0, int x1, int y1,
                      W_Color color)
{
  W_MakeLine(window, x0, y0, x1, y1, color);
}

void W_CacheLine(W_Window window, int x0, int y0, int x1, int y1, int color)
{
  W_MakeLine(window, x0, y0, x1, y1, (W_Color) color);
}

void W_FlushLineCaches(W_Window window)
{
  (void) window;
}

/* (x, y) is the top left of the bounding box, as XDrawArc's. */
void W_WriteCircle(W_Window window, int bx, int by, int diam, W_Color color)
{
  struct term_window *w = win_of(window);
  uint32_t c = rgb_of(color);
  int rad = diam / 2, cx = bx + rad, cy = by + rad;
  int x = rad, y = 0, err = 0;

  if (!w || !w->px || rad < 0)
    return;
  while (x >= y)
    {
      plot(w, cx + x, cy + y, c);
      plot(w, cx + y, cy + x, c);
      plot(w, cx - y, cy + x, c);
      plot(w, cx - x, cy + y, c);
      plot(w, cx - x, cy - y, c);
      plot(w, cx - y, cy - x, c);
      plot(w, cx + y, cy - x, c);
      plot(w, cx + x, cy - y, c);
      y++;
      err += 2 * y + 1;
      if (err > x)
        {
          x--;
          err -= 2 * x;
        }
    }
  term_dirty = 1;
}

void W_WriteTriangle(W_Window window, int x, int y, int s, int t,
                     W_Color color)
{
  struct term_window *w = win_of(window);
  uint32_t c = rgb_of(color);
  int dy = t == 0 ? -s : s;

  if (!w || !w->px)
    return;
  line_px(w, x, y, x + s, y + dy, c, 0);
  line_px(w, x + s, y + dy, x - s, y + dy, c, 0);
  line_px(w, x - s, y + dy, x, y, c, 0);
}

void W_Halo(int x, int y, W_Color color)
{
  (void) x;
  (void) y;
  (void) color;
}

static void scroll_add(struct term_window *w, const char *str, int len,
                       int color)
{
  struct term_line *l;
  int idx;

  if (!w->lines)
    return;
  if (len < 0)
    len = (int) strlen(str);
  if (len > TERM_TEXT_MAX - 1)
    len = TERM_TEXT_MAX - 1;
  if (w->nlines < TERM_SCROLL_KEEP)
    idx = (w->firstline + w->nlines++) % TERM_SCROLL_KEEP;
  else
    {
      idx = w->firstline;
      w->firstline = (w->firstline + 1) % TERM_SCROLL_KEEP;
    }
  l = &w->lines[idx];
  memcpy(l->text, str, (size_t) len);
  l->text[len] = 0;
  l->color = color;
  term_dirty = 1;
}

static void write_text(W_Window window, int x, int y, W_Color color,
                       char *str, int len, int mask)
{
  struct term_window *w = win_of(window);

  if (!w || !str)
    return;
  if (len < 0)
    len = (int) strlen(str);
  switch (w->type)
    {
    case TWIN_GRAPH:
      item_add(w, x, y, str, len, color);
      grid_put(w, grid_col(x), grid_row(w, y + W_Textheight / 2), str, len,
               color, !mask);
      break;
    case TWIN_TEXT:
      grid_put(w, x, y, str, len, color, !mask);
      break;
    case TWIN_SCROLL:
      scroll_add(w, str, len, color);
      break;
    case TWIN_MENU:
      if (y >= 0 && y < w->rows)
        {
          struct term_menuitem *m = &w->menu[y];

          if (len > TERM_TEXT_MAX - 1)
            len = TERM_TEXT_MAX - 1;
          memcpy(m->text, str, (size_t) len);
          m->text[len] = 0;
          m->column = x;
          m->color = color;
          term_dirty = 1;
        }
      break;
    }
}

void W_WriteText(W_Window window, int x, int y, W_Color color, char *str,
                 int len, W_Font font)
{
  (void) font;
  write_text(window, x, y, color, str, len, 0);
}

void W_MaskText(W_Window window, int x, int y, W_Color color, char *str,
                int len, W_Font font)
{
  (void) font;
  write_text(window, x, y, color, str, len, 1);
}

void W_FlushScrollingWindow(W_Window window)
{
  (void) window;
  term_dirty = 1;
}

int W_TTSTextHeight(void)
{
  return W_Textheight;
}

int W_TTSTextWidth(char *s, int l)
{
  if (!s)
    return 0;
  if (l < 0)
    l = (int) strlen(s);
  return l * W_Textwidth;
}

void W_EraseTTSText(W_Window window, int max_width, int y, int width)
{
  (void) width;
  W_ClearArea(window, 0, y, max_width, W_Textheight);
}

void W_WriteTTSText(W_Window window, int max_width, int y, int width,
                    char *str, int len)
{
  W_WriteText(window, (max_width - width) / 2, y, W_White, str, len,
              W_RegularFont);
}

/* =========================================================================
 * Bitmaps
 * ========================================================================= */

W_Icon W_StoreBitmap(int width, int height, char *data, W_Window window)
{
  struct term_icon *icon = calloc(1, sizeof(*icon));
  int row_bytes = (width + 7) / 8;

  if (!icon)
    return NULL;
  icon->width = width;
  icon->height = height;
  icon->target = win_of(window);
  icon->bits = calloc((size_t) (width > 0 ? width : 1) * (height > 0 ? height : 1), 1);
  if (icon->bits && data)
    for (int y = 0; y < height; y++)
      for (int x = 0; x < width; x++)
        icon->bits[y * width + x] =
          (data[y * row_bytes + x / 8] >> (x & 7)) & 1;
  return (W_Icon) icon;
}

/* As X11's GXor: set bits draw the colour, clear bits leave what is. */
static void write_bitmap(int x, int y, W_Icon bit, W_Color color)
{
  struct term_icon *icon = (struct term_icon *) bit;
  struct term_window *w;
  uint32_t c = rgb_of(color);

  if (!icon || !icon->bits || !win_exists(icon->target))
    return;
  w = icon->target;
  if (!w->px)
    return;
  if (icon_capture(w, x, y, icon, c))
    return;
  for (int j = 0; j < icon->height; j++)
    for (int i = 0; i < icon->width; i++)
      if (icon->bits[j * icon->width + i])
        plot(w, x + i, y + j, c);
  term_dirty = 1;
}

void W_WriteBitmap(int x, int y, W_Icon bit, W_Color color)
{
  write_bitmap(x, y, bit, color);
}

void W_OverlayBitmap(int x, int y, W_Icon bit, W_Color color)
{
  write_bitmap(x, y, bit, color);
}

/* =========================================================================
 * Events
 * ========================================================================= */

#define QSIZE 256
static W_Event queue[QSIZE];
static int qhead, qlen;

static void push_event(const W_Event * ev)
{
  if (qlen == QSIZE)
    return;
  queue[(qhead + qlen) % QSIZE] = *ev;
  qlen++;
}

static int pop_event(W_Event * ev)
{
  if (!qlen)
    return 0;
  *ev = queue[qhead];
  qhead = (qhead + 1) % QSIZE;
  qlen--;
  return 1;
}

static void drop_events_for(struct term_window *w)
{
  W_Event keep[QSIZE];
  int n = 0;
  W_Event ev;

  while (pop_event(&ev))
    if (win_of(ev.Window) != w)
      keep[n++] = ev;
  for (int i = 0; i < n; i++)
    push_event(&keep[i]);
}

static void push_expose(struct term_window *w)
{
  W_Event ev;

  memset(&ev, 0, sizeof(ev));
  ev.type = W_EV_EXPOSE;
  ev.Window = (W_Window) w;
  push_event(&ev);
}

/* ---- layout ------------------------------------------------------------ */

enum { REG_PICTURE, REG_TEXT, REG_POPUP };

struct region {
  struct term_window *win;
  int col, row, cols, rows;     /* screen cells, 0-based */
  int kind;
  int inner_col, inner_row;     /* where the window's own cells start */
  int first;                    /* SCROLL: index of the first line shown;
                                   TEXT/GRAPH: first grid row shown */
  int pcol, prow, pcols, prows; /* PICTURE: the picture inside its frame */
};

#define MAX_REGIONS 64
static struct region regions[MAX_REGIONS];
static int nregions;

static int scr_cols = 80, scr_rows = 24;

/* ---- pointer and aim --------------------------------------------------- */

static int have_pointer;        /* the terminal reports one */
static int pointer_pixels;      /* reports are in pixels, not cells */
static int cell_w, cell_h;      /* pixels, when known */
static double ptr_fx = -1, ptr_fy = -1;  /* last pointer, in cells */
static int aim_kbd;             /* the aim marker is in use */
static int aim_dir = -1;        /* 0..255, Netrek's: 0 north, clockwise */
#define AIM_RADIUS 90

static struct term_window *local_win(void)
{
  return find_named("local");
}

static void aim_point(int *x, int *y)
{
  double a;

  if (aim_dir < 0)
    aim_dir = me ? me->p_dir : 0;
  a = aim_dir * 2.0 * M_PI / 256.0;
  *x = TWINSIDE / 2 + (int) lround(sin(a) * AIM_RADIUS);
  *y = TWINSIDE / 2 - (int) lround(cos(a) * AIM_RADIUS);
}

/* The window under a screen position (in cells, fractional), with the
 * position in that window's own coordinates; NULL when none. */
static struct term_window *window_at(double fx, double fy, int *wx, int *wy)
{
  for (int i = nregions - 1; i >= 0; i--)
    {
      struct region *g = &regions[i];
      struct term_window *w = g->win;

      if (fx < g->col || fy < g->row || fx >= g->col + g->cols ||
          fy >= g->row + g->rows || !win_exists(w))
        continue;
      if (g->kind == REG_PICTURE)
        {
          int px = (int) ((fx - g->pcol) * w->width / g->pcols);
          int py = (int) ((fy - g->prow) * w->height / g->prows);

          if (px < 0)
            px = 0;
          if (py < 0)
            py = 0;
          if (px >= w->width)
            px = w->width - 1;
          if (py >= w->height)
            py = w->height - 1;

          /* A mapped child under it (team boxes, the info window). */
          for (int j = nwins - 1; j >= 0; j--)
            {
              struct term_window *c = wins[j];

              if (c->parent != w || !c->mapped || c->type != TWIN_GRAPH)
                continue;
              if (px >= c->x && py >= c->y && px < c->x + c->width &&
                  py < c->y + c->height)
                {
                  *wx = px - c->x;
                  *wy = py - c->y;
                  return c;
                }
            }
          *wx = px;
          *wy = py;
          return w;
        }
      else
        {
          int c = (int) fx - g->inner_col, r = (int) fy - g->inner_row;

          if (c < 0 || r < 0)
            return w;
          /* A mapped child window in the grid. */
          if (w->type == TWIN_GRAPH)
            {
              r += g->first;
              for (int j = nwins - 1; j >= 0; j--)
                {
                  struct term_window *k = wins[j];
                  int kc, kr;

                  if (k->parent != w || !k->mapped)
                    continue;
                  kc = grid_col(k->x);
                  kr = grid_row(w, k->y);
                  if (c >= kc && r >= kr && c < kc + k->cols &&
                      r < kr + k->rows)
                    {
                      struct term_window *t = k;

                      c -= kc;
                      r -= kr;
                      if (t->type == TWIN_MENU)
                        {
                          *wx = c * W_Textwidth;
                          *wy = r;
                        }
                      else
                        {
                          *wx = c * W_Textwidth + W_Textwidth / 2;
                          *wy = t->rows ? (r * t->height + t->height / 2) /
                            t->rows : 0;
                        }
                      return t;
                    }
                }
              *wx = c * W_Textwidth + W_Textwidth / 2;
              *wy = w->rows ? (r * w->height + w->height / 2) / w->rows : 0;
            }
          else if (w->type == TWIN_MENU)
            {
              *wx = c * W_Textwidth;
              *wy = r;
            }
          else
            {
              if (w->type == TWIN_TEXT)
                r += g->first;
              *wx = WIN_EDGE + c * W_Textwidth + W_Textwidth / 2;
              *wy = MENU_PAD + r * W_Textheight + W_Textheight / 2;
            }
          return w;
        }
    }
  return NULL;
}

int findMouseInWin(int *x, int *y, W_Window window)
{
  struct term_window *want = win_of(window), *got;
  int wx = 0, wy = 0;

  if (ptr_fx < 0)
    return 0;
  got = window_at(ptr_fx, ptr_fy, &wx, &wy);
  if (got != want)
    return 0;
  *x = wx;
  *y = wy;
  return 1;
}

/* Where key events point: the aim marker, the window under the pointer,
 * or the middle of the tactical window. */
static void key_target(W_Event * ev)
{
  struct term_window *local = local_win();
  int wx, wy;

  if (aim_kbd && local)
    {
      ev->Window = (W_Window) local;
      aim_point(&ev->x, &ev->y);
      return;
    }
  if (ptr_fx >= 0)
    {
      struct term_window *w = window_at(ptr_fx, ptr_fy, &wx, &wy);

      if (w)
        {
          ev->Window = (W_Window) w;
          ev->x = wx;
          ev->y = wy;
          return;
        }
    }
  ev->Window = (W_Window) local;
  ev->x = ev->y = TWINSIDE / 2;
}

static int in_game(void)
{
  struct term_window *local = local_win();

  return local && local->mapped && me && me->p_status == PALIVE;
}

static void cycle_picture(void);

static void on_key(unsigned code, int down, unsigned mods)
{
  W_Event ev;
  int key = -1;

  if (!down)
    return;
  fprintf(stderr, "termwindow: key %u mods %u\n", code, mods);
  memset(&ev, 0, sizeof(ev));

  switch (code)
    {
    case RETROK_LEFT:
    case RETROK_RIGHT:
      if (in_game())
        {
          if (!aim_kbd)
            {
              aim_dir = me->p_dir;
              aim_kbd = 1;
            }
          aim_dir = (aim_dir + (code == RETROK_LEFT ? -8 : 8) + 256) & 255;
          term_dirty = 1;
        }
      return;
    case RETROK_UP:
      if (in_game() && aim_kbd)
        {
          /* Steer along the marker, as the right button would. */
          key_target(&ev);
          ev.type = W_EV_BUTTON;
          ev.key = W_RBUTTON;
          push_event(&ev);
          return;
        }
      key = W_Key_Up;
      break;
    case RETROK_DOWN:
      key = W_Key_Down;
      break;
    case RETROK_F2:
      cycle_picture();
      return;
    case RETROK_BACKSPACE:
      key = 8;
      break;
    case RETROK_DELETE:
      key = 127;
      break;
    case RETROK_RETURN:
      key = 13;
      break;
    case RETROK_ESCAPE:
      key = 27;
      break;
    case RETROK_TAB:
      key = 9;
      break;
    default:
      if (code > 0 && code < 127)
        {
          key = (int) code;
          if ((mods & RETROKMOD_SHIFT) && key >= 'a' && key <= 'z')
            key -= 'a' - 'A';
          if ((mods & RETROKMOD_CTRL) && key >= '@' && key < 127)
            key &= 0x1f;
        }
      break;
    }
  if (key < 0)
    return;
  ev.type = W_EV_KEY;
  ev.key = (unsigned char) key;
  key_target(&ev);
  push_event(&ev);
}

static int text_input(void)
{
  /* Netrek wants keystrokes, never holds: every press arrives whole. */
  return 1;
}

static void on_mouse(const av_mouse_report * r)
{
  double fx, fy;
  W_Event ev;
  struct term_window *w;
  int wx = 0, wy = 0;

  if (pointer_pixels && cell_w > 0 && cell_h > 0)
    {
      fx = (double) r->x / cell_w;
      fy = (double) r->y / cell_h;
    }
  else
    {
      fx = r->x - 1 + 0.5;
      fy = r->y - 1 + 0.5;
    }
  if (fx < 0 || fy < 0)
    return;
  ptr_fx = fx;
  ptr_fy = fy;
  if (r->motion || r->release)
    {
      /* Moving the pointer over a picture takes aiming back from the
       * marker. */
      if (r->motion && aim_kbd)
        {
          w = window_at(fx, fy, &wx, &wy);
          if (w && picture_of(w))
            {
              aim_kbd = 0;
              term_dirty = 1;
            }
        }
      return;
    }
  if (r->button < 0)
    return;
  w = window_at(fx, fy, &wx, &wy);
  if (!w)
    return;
  fprintf(stderr, "termwindow: button %d in %s at %d,%d\n", r->button,
          w->name, wx, wy);
  if (picture_of(w) && aim_kbd)
    {
      aim_kbd = 0;
      term_dirty = 1;
    }
  memset(&ev, 0, sizeof(ev));
  ev.type = W_EV_BUTTON;
  ev.Window = (W_Window) w;
  ev.x = wx;
  ev.y = wy;
  switch (r->button)
    {
    case 0:
      ev.key = W_LBUTTON;
      break;
    case 1:
      ev.key = W_MBUTTON;
      break;
    case 2:
      ev.key = W_RBUTTON;
      break;
    case 3:
      ev.key = W_WUBUTTON;
      break;
    case 4:
      ev.key = W_WDBUTTON;
      break;
    default:
      return;
    }
  push_event(&ev);
}

static int quit_sent;
static double quit_at;

static void layout_and_compose(int force);

/* Reads the terminal, notices a resize or a quit request, and presents a
 * frame held back by the rate limit. */
static void pump(void)
{
  int cols, rows;

  av_keys_poll();
  if (av_term_size(&cols, &rows))
    term_dirty = 1;
  if (av_term_quit_requested())
    {
      struct term_window *base = find_named("netrek");

      if (!quit_sent && base)
        {
          W_Event ev;

          /* As closing the X window: a quit the server is asked for. */
          memset(&ev, 0, sizeof(ev));
          ev.type = W_EV_CLOSED;
          ev.Window = (W_Window) base;
          push_event(&ev);
          quit_sent = 1;
          quit_at = av_now();
        }
      else if (!base || av_now() - quit_at > 3.0)
        exit(0);
    }
  if (term_dirty)
    W_Flush();
}

int W_Socket(void)
{
  return STDIN_FILENO;
}

int W_EventsQueuedCk(void)
{
  pump();
  return qlen;
}

int W_EventsQueued(void)
{
  return W_EventsQueuedCk();
}

int W_EventsPending(void)
{
  return W_EventsQueuedCk();
}

int W_SpNextEvent(W_Event * ev)
{
  pump();
  return pop_event(ev);
}

void W_NextEvent(W_Event * ev)
{
  while (!W_SpNextEvent(ev))
    {
      struct pollfd p = { STDIN_FILENO, POLLIN, 0 };

      poll(&p, 1, 20);
    }
}

W_Callback W_GetWindowKeyDownHandler(W_Window window)
{
  struct term_window *w = win_of(window);

  return w ? (W_Callback) w->handle_keydown : NULL;
}

W_Callback W_GetWindowKeyUpHandler(W_Window window)
{
  struct term_window *w = win_of(window);

  return w ? (W_Callback) w->handle_keyup : NULL;
}

W_Callback W_GetWindowButtonHandler(W_Window window)
{
  struct term_window *w = win_of(window);

  return w ? (W_Callback) w->handle_button : NULL;
}

W_Callback W_GetWindowExposeHandler(W_Window window)
{
  struct term_window *w = win_of(window);

  return w ? (W_Callback) w->handle_expose : NULL;
}

void W_SetWindowKeyDownHandler(W_Window window, W_Callback c)
{
  struct term_window *w = win_of(window);

  if (w)
    w->handle_keydown = (void (*)(void *)) c;
}

void W_SetWindowKeyUpHandler(W_Window window, W_Callback c)
{
  struct term_window *w = win_of(window);

  if (w)
    w->handle_keyup = (void (*)(void *)) c;
}

void W_SetWindowButtonHandler(W_Window window, W_Callback c)
{
  struct term_window *w = win_of(window);

  if (w)
    w->handle_button = (void (*)(void *)) c;
}

void W_SetWindowExposeHandler(W_Window window, W_Callback c)
{
  struct term_window *w = win_of(window);

  if (w)
    w->handle_expose = (void (*)(void *)) c;
}

/* =========================================================================
 * Layout
 * ========================================================================= */

/* Windows docked below or beside the pictures, in the order they stack. */
static const char *const dock_names[] = {
  "tstat", "warn", "message", "review_all", "review", "review_team",
  "review_your", "review_kill", "review_phaser", "player", NULL
};

static int dock_index(const struct term_window *w)
{
  for (int i = 0; dock_names[i]; i++)
    if (is_named(w, dock_names[i]))
      return i;
  return -1;
}

static int is_top_level(const struct term_window *w)
{
  return !w->parent || is_named(w->parent, "netrek");
}

static int hidden_window(const struct term_window *w)
{
  return is_named(w, "netrek") || is_named(w, "netrek_icon");
}

/* Shown framed over the pictures: top level windows that are neither
 * pictures nor docked, and text windows opened inside a picture (the
 * planet and rank lists are children of the tactical window). */
static int is_popup(const struct term_window *w)
{
  if (!w->mapped || hidden_window(w) || is_picture(w) || dock_index(w) >= 0)
    return 0;
  if (!W_IsMapped((W_Window) w))
    return 0;
  if (is_top_level(w))
    return 1;
  return w->type != TWIN_GRAPH && picture_of(w->parent) != NULL;
}

/* A window's natural size in cells.  A text window is as tall as the
 * rows it uses (the player list has a row a player, not one a slot). */
static void natural(const struct term_window *w, int *cols, int *rows)
{
  *cols = w->cols;
  *rows = w->rows;
  if (w->type == TWIN_TEXT && w->cells)
    {
      int used = 0;

      for (int r = 0; r < w->rows; r++)
        for (int c = 0; c < w->cols; c++)
          if (w->cells[r * w->cols + c].ch > ' ' ||
              w->cells[r * w->cols + c].bg != TERM_NOBG)
            {
              used = r + 1;
              break;
            }
      *rows = used > 0 ? used : 1;
    }
}

static void add_region(struct term_window *w, int col, int row, int cols,
                       int rows, int kind)
{
  struct region *g;

  if (nregions == MAX_REGIONS || cols <= 0 || rows <= 0)
    return;
  g = &regions[nregions++];
  memset(g, 0, sizeof(*g));
  g->win = w;
  g->col = col;
  g->row = row;
  g->cols = cols;
  g->rows = rows;
  g->kind = kind;
  w->seen = 1;
  g->inner_col = col;
  g->inner_row = row;
  if (kind == REG_POPUP)
    {
      g->inner_col = col + 1;
      g->inner_row = row + 1;
    }
  /* A picture is framed, as X11 frames every window. */
  g->pcol = col;
  g->prow = row;
  g->pcols = cols;
  g->prows = rows;
  if (kind == REG_PICTURE && cols > 4 && rows > 4)
    {
      g->pcol = col + 1;
      g->prow = row + 1;
      g->pcols = cols - 2;
      g->prows = rows - 2;
    }
}

struct column {
  int col, row, cols, rows, used;
};

/* Takes up to want rows (at least min) from the top of what is left of a
 * column; 0 when there is not that much room. */
static int stack(struct column *c, struct term_window *w, int want, int min)
{
  int left = c->rows - c->used;

  if (c->cols <= 0 || left < min || left <= 0)
    return 0;
  if (want > left)
    want = left;
  add_region(w, c->col, c->row + c->used, c->cols, want, REG_TEXT);
  c->used += want;
  return 1;
}

#define REVIEW_MIN 2             /* rows the message review keeps */
#define PLAYER_MIN 4             /* fewer and the player list is put away */

static int is_review(const struct term_window *w)
{
  int i = dock_index(w);

  return i > 2 && !is_named(w, "player");
}

/* Fills a column of the dock: reviews and the player list share what the
 * fixed windows leave, the reviews keeping REVIEW_MIN rows each. */
static void fill_column(struct column *col, struct term_window **list, int n,
                        struct term_window **missed, int *nmissed)
{
  int nrev = 0, room, i;
  struct term_window *player = NULL;

  for (i = 0; i < n; i++)
    if (is_review(list[i]))
      nrev++;
    else if (is_named(list[i], "player"))
      player = list[i];
  room = col->rows - col->used;
  if (player)
    {
      int c, r, give;

      natural(player, &c, &r);
      if (r < PLAYER_MIN)
        r = PLAYER_MIN;
      give = room - nrev * REVIEW_MIN;
      if (give > r)
        give = r;
      if (give >= PLAYER_MIN && stack(col, player, give, PLAYER_MIN))
        player = NULL;
      else
        missed[(*nmissed)++] = player;
      room = col->rows - col->used;
    }
  for (i = 0; i < n; i++)
    {
      int c, r, give;

      if (!is_review(list[i]))
        continue;
      natural(list[i], &c, &r);
      give = nrev ? room / nrev : room;
      if (give > r)
        give = r;
      if (!stack(col, list[i], give, 1))
        missed[(*nmissed)++] = list[i];
      room = col->rows - col->used;
      nrev--;
    }
}

static int last_layout_cols, last_layout_rows;

static void layout(void)
{
  struct term_window *local = NULL, *map = NULL;
  struct term_window *dock[16], *lcol[16], *rcol[16], *missed[16];
  int ndock = 0, nl = 0, nr = 0, nmissed = 0, P, npics, i;
  int fixed_rows = 0, nrev = 0;
  struct column left, right, side;
  struct term_window *popups[MAX_WINDOWS];
  int npopups = 0;
  int C = scr_cols, R = scr_rows, two, resized;

  nregions = 0;
  /* When the terminal changes size, windows put away for want of room
   * get another chance; the game redraws them on the expose. */
  resized = C != last_layout_cols || R != last_layout_rows;
  if (resized)
    {
      last_layout_cols = C;
      last_layout_rows = R;
      for (i = 0; i < nwins; i++)
        if (wins[i]->put_away && !wins[i]->mapped)
          {
            wins[i]->mapped = 1;
            wins[i]->put_away = 0;
            push_expose(wins[i]);
          }
    }
  for (i = 0; i < nwins; i++)
    {
      struct term_window *w = wins[i];

      if (!w->mapped || hidden_window(w) || !is_top_level(w))
        continue;
      if (is_named(w, "local"))
        local = w;
      else if (is_named(w, "map"))
        map = w;
    }
  for (int d = 0; dock_names[d]; d++)
    for (i = 0; i < nwins; i++)
      if (wins[i]->mapped && is_top_level(wins[i]) &&
          is_named(wins[i], dock_names[d]) && ndock < 16)
        dock[ndock++] = wins[i];

  npics = (local != NULL) + (map != NULL);
  two = C >= 150 && npics == 2;
  for (i = 0; i < ndock; i++)
    {
      int c, r;

      if (dock_index(dock[i]) <= 2)
        {
          natural(dock[i], &c, &r);
          /* In two columns the dashboard is beside the message lines. */
          if (!two || dock_index(dock[i]) == 0)
            fixed_rows += r;
        }
      else if (is_review(dock[i]))
        nrev++;
    }
  if (nrev)
    fixed_rows += REVIEW_MIN;

  P = 0;
  if (npics)
    {
      P = R - fixed_rows;
      if (npics == 2 && P > (C - 1) / 4)
        P = (C - 1) / 4;
      if (npics == 1 && P > C / 2)
        P = C / 2;
      if (P < 4)
        P = R < 8 ? R : 4;
    }
  if (local)
    add_region(local, 0, 0, 2 * P, P, REG_PICTURE);
  if (map)
    add_region(map, local ? 2 * P + 1 : 0, 0, 2 * P, P, REG_PICTURE);

  /* Beside the pictures, when the terminal is wider than they are: a
   * column for the player list. */
  memset(&side, 0, sizeof(side));
  if (npics)
    {
      int used = npics == 2 ? 4 * P + 1 : 2 * P;

      side.col = used + 1;
      side.cols = C - used - 1;
      side.rows = P;
      if (side.cols < 40)
        side.cols = 0;
    }
  /* Below the pictures, one column, or two from 150 wide: the
   * dashboard and the reviews on the left, the message lines and the
   * player list on the right. */
  memset(&left, 0, sizeof(left));
  memset(&right, 0, sizeof(right));
  left.row = right.row = P;
  left.rows = right.rows = R - P;
  if (two)
    {
      left.cols = C / 2;
      /* The dashboard keeps its whole width (its clock is at the right
       * end) while the messages and player list keep a useful column. */
      for (i = 0; i < ndock; i++)
        if (dock_index(dock[i]) == 0 && dock[i]->cols > left.cols &&
            C - dock[i]->cols - 1 >= 60)
          left.cols = dock[i]->cols;
      right.col = left.cols + 1;
      right.cols = C - left.cols - 1;
    }
  else
    left.cols = C;

  for (i = 0; i < ndock; i++)
    {
      struct term_window *w = dock[i];
      int c, r, idx = dock_index(w);

      natural(w, &c, &r);
      if (idx == 0)
        {
          if (!stack(&left, w, r, r))
            missed[nmissed++] = w;
        }
      else if (idx <= 2)
        {
          if (!stack(two ? &right : &left, w, r, 1))
            missed[nmissed++] = w;
        }
      else if (is_named(w, "player") && side.cols)
        {
          if (r < PLAYER_MIN)
            r = PLAYER_MIN;
          if (!stack(&side, w, r < side.rows ? r : side.rows, PLAYER_MIN))
            missed[nmissed++] = w;
        }
      else if (two && is_named(w, "player"))
        rcol[nr++] = w;
      else
        lcol[nl++] = w;
    }
  fill_column(&left, lcol, nl, missed, &nmissed);
  fill_column(&right, rcol, nr, missed, &nmissed);
  for (i = 0; i < nmissed; i++)
    {
      struct term_window *w = missed[i];

      /* No room.  A window never seen yet is put away, as if its toggle
       * key had been pressed, so that the key brings it back as a popup;
       * one already seen becomes a popup. */
      if (!w->seen || resized)
        {
          w->mapped = 0;
          w->put_away = 1;
          fprintf(stderr, "termwindow: no room for %s, put away\n",
                  w->name);
        }
      else
        popups[npopups++] = w;
    }

/* Everything else mapped is a popup, most recently mapped on top. */
  for (i = 0; i < nwins; i++)
    if (is_popup(wins[i]) && npopups < MAX_WINDOWS)
      popups[npopups++] = wins[i];
  for (i = 1; i < npopups; i++)
    for (int j = i; j > 0 && popups[j - 1]->mapseq > popups[j]->mapseq; j--)
      {
        struct term_window *t = popups[j];

        popups[j] = popups[j - 1];
        popups[j - 1] = t;
      }
  for (i = 0; i < npopups; i++)
    {
      struct term_window *w = popups[i];
      int c, r, pc, pr, x, y;

      natural(w, &c, &r);
      pc = c + 2;
      pr = r + 2;
      if (pc > C)
        pc = C;
      if (pr > R)
        pr = R;
      x = (C - pc) / 2 + i * 2;
      y = ((P ? P : R) - pr) / 2 + i;
      if (x + pc > C)
        x = C - pc;
      if (y + pr > R)
        y = R - pr;
      if (x < 0)
        x = 0;
      if (y < 0)
        y = 0;
      add_region(w, x, y, pc, pr, REG_POPUP);
    }
}

/* =========================================================================
 * Composing a frame
 * ========================================================================= */

static const av_backend *backend;
static av_config cfg;
static int frame_sx = 1, frame_sy = 2;  /* frame pixels a cell */
static uint8_t *frame;
static size_t frame_cap;
static struct term_ocell *ocells;
static size_t ocells_cap;
static uint32_t *compose_buf;
static size_t compose_cap;
static double last_present;
#define FRAME_S (1.0 / 30)

static void ocell_put(int col, int row, uint32_t ch, uint32_t ink_rgb,
                      uint32_t paper)
{
  if (col < 0 || row < 0 || col >= scr_cols || row >= scr_rows)
    return;
  ocells[row * scr_cols + col].ch = ch;
  ocells[row * scr_cols + col].ink = ink_rgb;
  ocells[row * scr_cols + col].paper = paper;
}

/* The picture window with its mapped children, into compose_buf. */
static const uint32_t *compose_picture(struct term_window *w)
{
  size_t n = (size_t) w->width * w->height;

  if (!w->px)
    return NULL;
  if (compose_cap < n)
    {
      free(compose_buf);
      compose_buf = malloc(n * sizeof(uint32_t));
      compose_cap = compose_buf ? n : 0;
      if (!compose_buf)
        return NULL;
    }
  memcpy(compose_buf, w->px, n * sizeof(uint32_t));
  for (int i = 0; i < nwins; i++)
    {
      struct term_window *c = wins[i];

      if (c->parent != w || !c->mapped || !c->px)
        continue;
      for (int y = 0; y < c->height; y++)
        {
          int yy = c->y + y;

          if (yy < 0 || yy >= w->height)
            continue;
          for (int x = 0; x < c->width; x++)
            {
              int xx = c->x + x;
              uint32_t v = c->px[(size_t) y * c->width + x];

              if (xx < 0 || xx >= w->width)
                continue;
              compose_buf[(size_t) yy * w->width + xx] = v;
            }
        }
    }
  return compose_buf;
}

static unsigned lum(uint32_t c)
{
  return ((c >> 16) & 255) * 3 + ((c >> 8) & 255) * 6 + (c & 255);
}

/* Scales a picture into its frame rectangle.  Each frame pixel takes the
 * brightest source pixel it covers: space is black, and a one pixel line
 * or a distant torpedo must survive a tenfold reduction. */
static void scale_into_frame(const uint32_t *src, int sw, int sh,
                             int fx0, int fy0, int fw, int fh, int fstride)
{
  for (int y = 0; y < fh; y++)
    {
      int sy0 = (int) ((long) y * sh / fh), sy1 = (int) ((long) (y + 1) * sh / fh);

      if (sy1 <= sy0)
        sy1 = sy0 + 1;
      for (int x = 0; x < fw; x++)
        {
          int sx0 = (int) ((long) x * sw / fw), sx1 = (int) ((long) (x + 1) * sw / fw);
          uint32_t best = 0;
          unsigned bl = 0;
          uint8_t *d;

          if (sx1 <= sx0)
            sx1 = sx0 + 1;
          for (int yy = sy0; yy < sy1 && yy < sh; yy++)
            {
              const uint32_t *row = src + (size_t) yy * sw;

              for (int xx = sx0; xx < sx1 && xx < sw; xx++)
                {
                  uint32_t v = row[xx];

                  if (v && lum(v) > bl)
                    {
                      bl = lum(v);
                      best = v;
                    }
                }
            }
          d = frame + (size_t) (fy0 + y) * fstride + (size_t) (fx0 + x) * 3;
          d[0] = (uint8_t) (best >> 16);
          d[1] = (uint8_t) (best >> 8);
          d[2] = (uint8_t) best;
        }
    }
}

static void frame_plot(int x, int y, uint32_t c, int fstride)
{
  uint8_t *d;

  if (x < 0 || y < 0 || x >= scr_cols * frame_sx || y >= scr_rows * frame_sy)
    return;
  d = frame + (size_t) y * fstride + (size_t) x * 3;
  d[0] = (uint8_t) (c >> 16);
  d[1] = (uint8_t) (c >> 8);
  d[2] = (uint8_t) c;
}

/* Text written into a picture window and its children, as terminal
 * characters over the picture.  A picture is often smaller in rows than
 * its text has lines (the message of the day is fifty lines of ten
 * pixels), so each piece of text takes the first free row at or below
 * where it belongs, up to a few rows down; children (the team boxes, the
 * info window) are placed first, as they are on top. */
struct ptext {
  const struct term_item *t;
  const struct term_window *win;
  int ax, ay, depth, paper_picture;
  int pax, pay, col, first, last, shift;  /* placement, in picture_text */
};

static struct ptext *ptexts;
static int nptexts, capptexts;
static unsigned char *occupied;
static size_t occupied_cap;

static void collect_ptext(struct term_window *w, int ox, int oy, int depth)
{
  for (int i = 0; i < w->nitems; i++)
    {
      struct ptext *p;

      if (nptexts == capptexts)
        {
          int cap = capptexts ? capptexts * 2 : 128;
          struct ptext *n = realloc(ptexts, (size_t) cap * sizeof(*n));

          if (!n)
            return;
          ptexts = n;
          capptexts = cap;
        }
      p = &ptexts[nptexts++];
      p->t = &w->items[i];
      p->win = w;
      p->ax = ox + w->items[i].x;
      p->ay = oy + w->items[i].y;
      p->depth = depth;
      p->paper_picture = depth == 0;
    }
  for (int j = 0; j < nwins; j++)
    if (wins[j]->parent == w && wins[j]->mapped &&
        wins[j]->type == TWIN_GRAPH)
      collect_ptext(wins[j], ox + wins[j]->x, oy + wins[j]->y, depth + 1);
}

/* Children first, as they are on top; then window by window, line by
 * line. */
static int ptext_cmp(const void *a, const void *b)
{
  const struct ptext *p = a, *q = b;

  if (p->depth != q->depth)
    return q->depth - p->depth;
  if (p->win != q->win)
    return p->win < q->win ? -1 : 1;
  if (p->ay != q->ay)
    return p->ay - q->ay;
  return p->ax - q->ax;
}

/* ---- frames ------------------------------------------------------------ */

/* Box drawing for a picture's frame and its children's borders: each cell
 * keeps which of its four sides a line leaves by, so that borders meet in
 * proper corners and junctions. */
enum { LN_UP = 1, LN_DOWN = 2, LN_LEFT = 4, LN_RIGHT = 8 };

static unsigned char *lnmask;
static uint32_t *lnink;
static size_t ln_cap;
static int ln_cols, ln_rows;

static int ln_begin(int cols, int rows)
{
  size_t n = (size_t) cols * rows;

  if (ln_cap < n)
    {
      free(lnmask);
      free(lnink);
      lnmask = malloc(n);
      lnink = malloc(n * sizeof(uint32_t));
      ln_cap = lnmask && lnink ? n : 0;
      if (!ln_cap)
        return 0;
    }
  memset(lnmask, 0, n);
  ln_cols = cols;
  ln_rows = rows;
  return 1;
}

static void ln_mark(int c, int r, int bits, uint32_t c_ink)
{
  if (c < 0 || r < 0 || c >= ln_cols || r >= ln_rows)
    return;
  lnmask[r * ln_cols + c] |= (unsigned char) bits;
  lnink[r * ln_cols + c] = c_ink;
}

/* A box whose lines run through cells c0..c1 and r0..r1 inclusive. */
static void ln_box(int c0, int r0, int c1, int r1, uint32_t c_ink)
{
  if (c1 <= c0 || r1 <= r0)
    return;
  for (int c = c0; c <= c1; c++)
    {
      int h = (c > c0 ? LN_LEFT : 0) | (c < c1 ? LN_RIGHT : 0);

      ln_mark(c, r0, h, c_ink);
      ln_mark(c, r1, h, c_ink);
    }
  for (int r = r0; r <= r1; r++)
    {
      int v = (r > r0 ? LN_UP : 0) | (r < r1 ? LN_DOWN : 0);

      ln_mark(c0, r, v, c_ink);
      ln_mark(c1, r, v, c_ink);
    }
}

static uint32_t ln_glyph(int m)
{
  static const uint32_t g[16] = {
    0, 0x2502, 0x2502, 0x2502,          /* -, U, D, UD */
    0x2500, 0x2518, 0x2510, 0x2524,     /* L, LU, LD, LUD */
    0x2500, 0x2514, 0x250c, 0x251c,     /* R, RU, RD, RUD */
    0x2500, 0x2534, 0x252c, 0x253c,     /* LR, LRU, LRD, LRUD */
  };
  return g[m & 15];
}

/* The cell column or row of a picture pixel position, inside the frame. */
static int pic_col(const struct region *g, const struct term_window *w, int x)
{
  return (int) (((long) x * g->pcols + w->width / 2) / w->width);
}

static int pic_row(const struct region *g, const struct term_window *w, int y)
{
  return (int) (((long) y * g->prows + w->height / 2) / w->height);
}

/* Interiors of stippled children, in the line mask's cells. */
#define MAX_SHADES 16
#define TILE_INK 0x505050
static struct {
  int c0, r0, c1, r1;
} shades[MAX_SHADES];
static int nshades;

/* The frame round a picture and the borders of its mapped children, in
 * the line mask, whose cells are the whole region (frame included). */
static void picture_lines(const struct region *g, struct term_window *w)
{
  int framed = g->pcols < g->cols;
  uint32_t fink = ink(W_White);
  int fc = g->pcol - g->col, fr = g->prow - g->row;

  nshades = 0;

  /* The alert colour.  X11 shows it on the border of the main window
   * round everything, which is hidden here, so the frames take it;
   * extraAlertBorder colours the tactical window's own border too. */
  {
    struct term_window *base = find_named("netrek");
    int own = w->border_color;

    if (own == W_Green || own == W_Yellow || own == W_Red)
      fink = ink(own);
    else if (base && (base->border_color == W_Green ||
                      base->border_color == W_Yellow ||
                      base->border_color == W_Red))
      fink = ink(base->border_color);
    else if (own >= 0)
      fink = ink(own);
  }
  if (framed)
    ln_box(0, 0, g->cols - 1, g->rows - 1, fink);
  for (int i = 0; i < nwins; i++)
    {
      struct term_window *c = wins[i];
      int c0, r0, c1, r1;

      if (c->parent != w || !c->mapped || c->type != TWIN_GRAPH ||
          c->border <= 0)
        continue;
      /* The border runs in the cells just outside the child, so that a
       * child at the picture's edge shares the frame's line. */
      c0 = fc + pic_col(g, w, c->x) - 1;
      r0 = fr + pic_row(g, w, c->y) - 1;
      c1 = fc + pic_col(g, w, c->x + c->width);
      r1 = fr + pic_row(g, w, c->y + c->height);
      if (c0 < 0)
        c0 = 0;
      if (r0 < 0)
        r0 = 0;
      if (c1 > g->cols - 1)
        c1 = g->cols - 1;
      if (r1 > g->rows - 1)
        r1 = g->rows - 1;
      ln_box(c0, r0, c1, r1, c->tiled ? TILE_INK : ink(c->border_color));
      if (c->tiled && nshades < MAX_SHADES)
        {
          shades[nshades].c0 = c0 + 1;
          shades[nshades].r0 = r0 + 1;
          shades[nshades].c1 = c1;
          shades[nshades].r1 = r1;
          nshades++;
        }
    }
}

static void sprite_anchor(const struct region *g, struct term_window *w,
                          int *ax, int *ay);

/* Whether len cells from column c of picture row r are free, as far as
 * the picture goes: text longer than the picture is wide is cut at its
 * edge. */
static int span_free(const struct region *g, int r, int c, int len)
{
  if (c < 0 || c >= g->pcols || r < 0 || r >= g->prows)
    return 0;
  if (c + len > g->pcols)
    len = g->pcols - c;
  for (int k = 0; k < len; k++)
    if (occupied[r * g->pcols + c + k])
      return 0;
  return 1;
}

/* The same, the whole span inside the picture. */
static int span_fits(const struct region *g, int r, int c, int len)
{
  return c + len <= g->pcols && span_free(g, r, c, len);
}

static void picture_text(const struct region *g, struct term_window *root)
{
  size_t need = (size_t) g->pcols * g->prows;
  const struct term_window *lastwin = NULL;
  int lastay = 0, lastax = 0, lastrow = -1;
  int fc = g->pcol - g->col, fr = g->prow - g->row;

  nptexts = 0;
  collect_ptext(root, 0, 0, 0);
  if (!nptexts)
    return;
  if (occupied_cap < need)
    {
      free(occupied);
      occupied = malloc(need);
      occupied_cap = occupied ? need : 0;
      if (!occupied)
        return;
    }
  memset(occupied, 0, need);
  /* Borders are not written over. */
  for (int r = 0; r < g->prows; r++)
    for (int c = 0; c < g->pcols; c++)
      if (lnmask[(r + fr) * ln_cols + c + fc])
        occupied[r * g->pcols + c] = 1;
  qsort(ptexts, (size_t) nptexts, sizeof(*ptexts), ptext_cmp);

  /* Where each text would go, trimmed of its spaces. */
  for (int i = 0; i < nptexts; i++)
    {
      struct ptext *p = &ptexts[i];
      const struct term_item *t = p->t;

      p->pax = p->ax;
      p->pay = p->ay;
      if (p->depth == 0)
        sprite_anchor(g, root, &p->pax, &p->pay);
      p->col = (int) ((long) p->pax * g->pcols / root->width);
      p->first = 0;
      p->last = t->len - 1;
      p->shift = 0;
      while (p->first <= p->last && t->text[p->first] == ' ')
        p->first++;
      while (p->last >= p->first && t->text[p->last] == ' ')
        p->last--;
    }
  /* Text drawn straight on the picture that would run past its right
   * edge moves left, as far as the edge allows: the picture has fewer
   * columns than the game's font gives it in X11.  Lines with one left
   * edge (the help on the login screen) move together, staying a block. */
  for (int i = 0; i < nptexts; i++)
    {
      struct ptext *p = &ptexts[i];
      int over = 0, room = INT_MAX;

      if (p->depth != 0 || p->first > p->last || p->shift ||
          p->col + p->last < g->pcols)
        continue;
      for (int j = 0; j < nptexts; j++)
        {
          struct ptext *q = &ptexts[j];

          if (q->depth != 0 || q->win != p->win || q->ax != p->ax ||
              q->first > q->last)
            continue;
          if (q->col + q->last - (g->pcols - 1) > over)
            over = q->col + q->last - (g->pcols - 1);
          if (q->col + q->first < room)
            room = q->col + q->first;
        }
      if (over > room)
        over = room;
      for (int j = 0; j < nptexts; j++)
        {
          struct ptext *q = &ptexts[j];

          if (q->depth == 0 && q->win == p->win && q->ax == p->ax)
            q->shift = over > 0 ? over : -1;
        }
    }

  for (int i = 0; i < nptexts; i++)
    {
      const struct ptext *p = &ptexts[i];
      const struct term_item *t = p->t;
      int ay = p->pay + W_Textheight / 2;
      int col = p->col - (p->shift > 0 ? p->shift : 0);
      int row = (int) ((long) ay * g->prows / root->height);
      int first = p->first, last = p->last, r, placed = -1;

      if (ay < 0 || ay >= root->height || col >= g->pcols)
        continue;
      if (first > last)
        continue;
      /* Lines of text that follow each other (the same window, the same
       * left edge, a line or two apart) go on rows that follow each
       * other, as they read in X11; proportional rows would space them
       * unevenly.  Text on the same line keeps one row.  Labels scattered
       * over a picture (planet names) keep their proportional rows. */
      if (p->win == lastwin && lastrow >= 0)
        {
          if (p->ay == lastay)
            row = lastrow;
          else if (p->ax == lastax && p->ay - lastay <= 2 * W_Textheight)
            row = lastrow + 1;
        }
      for (r = row; r < g->prows && r <= row + 3 && placed < 0; r++)
        if (span_free(g, r, col + first, last - first + 1))
          placed = r;
      /* Nowhere free as it stands: slide it along a row, by no more than
       * its own length, to a gap it fits (a heading that would run into
       * a team box, a label off the edge). */
      if (placed < 0 && last - first + 1 <= g->pcols)
        {
          int len = last - first + 1;

          for (r = row; r < g->prows && r <= row + 3 && placed < 0; r++)
            for (int d = 1; d <= len && placed < 0; d++)
              {
                if (span_fits(g, r, col + first - d, len))
                  {
                    col -= d;
                    placed = r;
                  }
                else if (span_fits(g, r, col + first + d, len))
                  {
                    col += d;
                    placed = r;
                  }
              }
        }
      /* No free row near: its own row, cut short at what is in the way
       * (a team name a little wider than its box at a small size). */
      if (placed < 0 && row < g->prows)
        {
          int k = first, k2 = first, col2 = p->col;

          while (k <= last && (col + k < 0 || col + k >= g->pcols ||
                               !occupied[row * g->pcols + col + k]))
            k++;
          /* Moved off the right edge, it may have moved into something;
           * where the game put it may show more. */
          while (col2 != col && k2 <= last &&
                 (col2 + k2 < 0 || col2 + k2 >= g->pcols ||
                  !occupied[row * g->pcols + col2 + k2]))
            k2++;
          if (k2 > k)
            {
              k = k2;
              col = col2;
            }
          if (k == first)
            continue;
          last = k - 1;
          placed = row;
        }
      if (placed < 0)
        continue;
      if (p->ay != lastay || p->win != lastwin)
        {
          lastwin = p->win;
          lastay = p->ay;
          lastax = p->ax;
          lastrow = placed;
        }
      for (int k = first; k <= last; k++)
        {
          int c = col + k;

          if (c < 0 || c >= g->pcols)
            continue;
          occupied[placed * g->pcols + c] = 1;
          if (t->text[k] == ' ' && p->paper_picture)
            continue;
          ocell_put(g->pcol + c, g->prow + placed,
                    (unsigned char) t->text[k], ink(t->color),
                    p->paper_picture ? TERM_PAPER_PICTURE : 0x000000);
        }
    }
}

/* The enlarged sprites of a picture, into the frame.  Each frame pixel
 * takes the brightest opaque source pixel it covers, as scale_into_frame
 * does, so that thin details survive. */
static void draw_sprites(const struct region *g, struct term_window *w,
                         int fx0, int fy0, int fw, int fh, int fstride)
{
  double sx = (double) fw / w->width, sy = (double) fh / w->height;
  double cpp = (double) g->pcols / w->width;

  for (int i = 0; i < nsprs; i++)
    {
      const struct term_spr *e = &sprs[i];
      double gr;

      if (e->win != w)
        continue;
      gr = grow_for(e, cpp);
      double cx = e->x + e->width / 2.0, cy = e->y + e->height / 2.0;
      int dw = (int) lround(e->width * sx * gr);
      int dh = (int) lround(e->height * sy * gr);
      int dx0 = fx0 + (int) lround(cx * sx) - dw / 2;
      int dy0 = fy0 + (int) lround(cy * sy) - dh / 2;

      if (dw < 1)
        dw = 1;
      if (dh < 1)
        dh = 1;
      for (int j = 0; j < dh; j++)
        {
          int y = dy0 + j, v0 = j * e->height / dh;
          int v1 = (j + 1) * e->height / dh;

          if (y < fy0 || y >= fy0 + fh)
            continue;
          if (v1 <= v0)
            v1 = v0 + 1;
          for (int k = 0; k < dw; k++)
            {
              int x = dx0 + k, u0 = k * e->width / dw;
              int u1 = (k + 1) * e->width / dw;
              uint32_t best = 0, c;
              unsigned bl = 0;
              int any = 0;

              if (x < fx0 || x >= fx0 + fw)
                continue;
              if (u1 <= u0)
                u1 = u0 + 1;
              for (int v = v0; v < v1 && v < e->height; v++)
                for (int u = u0; u < u1 && u < e->width; u++)
                  if (spr_pixel(e, u, v, &c))
                    {
                      if (!any || lum(c) > bl)
                        {
                          best = c;
                          bl = lum(c);
                        }
                      any = 1;
                    }
              if (any)
                frame_plot(x, y, best, fstride);
            }
        }
    }
}

/* Text beside an enlarged sprite (a ship's number at its corner, a
 * planet's name under it) moves out with the sprite's edge. */
static void sprite_anchor(const struct region *g, struct term_window *w,
                          int *ax, int *ay)
{
  const struct term_spr *best = NULL;
  double cpp;

  for (int i = 0; i < nsprs; i++)
    {
      const struct term_spr *e = &sprs[i];

      if (e->win == w && *ax >= e->x - 2 && *ax <= e->x + e->width + 2 &&
          *ay >= e->y - 2 && *ay <= e->y + e->height + 2 &&
          (!best || e->width * e->height > best->width * best->height))
        best = e;
    }
  if (!best)
    return;
  cpp = (double) g->pcols / w->width;
  {
    double gr = grow_for(best, cpp);
    double cx = best->x + best->width / 2.0;
    double cy = best->y + best->height / 2.0;

    *ax = (int) lround(cx + (*ax - cx) * gr);
    *ay = (int) lround(cy + (*ay - cy) * gr);
  }
}

static void draw_picture(const struct region *g, int fstride)
{
  struct term_window *w = g->win;
  const uint32_t *src = compose_picture(w);
  int fx0 = g->pcol * frame_sx, fy0 = g->prow * frame_sy;
  int fw = g->pcols * frame_sx, fh = g->prows * frame_sy;

  if (!src || !ln_begin(g->cols, g->rows))
    return;
  scale_into_frame(src, w->width, w->height, fx0, fy0, fw, fh, fstride);
  draw_sprites(g, w, fx0, fy0, fw, fh, fstride);

  /* The keyboard aim marker: dots out from just past the (enlarged)
   * shield, ending in a cross. */
  if (aim_kbd && is_named(w, "local") && in_game())
    {
      double a = aim_dir * 2.0 * M_PI / 256.0;
      struct term_spr ship;
      int r0, r1 = 150, ex = 0, ey = 0;

      memset(&ship, 0, sizeof(ship));
      ship.width = ship.height = 20;
      r0 = (int) (11 * grow_for(&ship, (double) g->pcols / w->width)) + 6;
      for (int rr = r0; rr <= r1; rr += 8)
        {
          int px = TWINSIDE / 2 + (int) lround(sin(a) * rr);
          int py = TWINSIDE / 2 - (int) lround(cos(a) * rr);

          ex = fx0 + px * fw / w->width;
          ey = fy0 + py * fh / w->height;
          frame_plot(ex, ey, 0xb4a050, fstride);
        }
      for (int k = -2; k <= 2; k++)
        {
          frame_plot(ex + k, ey, 0xffe03c, fstride);
          frame_plot(ex, ey + k, 0xffe03c, fstride);
        }
    }
  picture_lines(g, w);
  picture_text(g, w);
  for (int i = 0; i < nshades; i++)
    for (int r = shades[i].r0; r < shades[i].r1; r++)
      for (int c = shades[i].c0; c < shades[i].c1; c++)
        {
          int sc = g->col + c, sr = g->row + r;

          if (sc < 0 || sr < 0 || sc >= scr_cols || sr >= scr_rows ||
              ocells[sr * scr_cols + sc].ch)
            continue;
          ocell_put(sc, sr, 0x2591, 0x303030, 0x000000);
        }
  for (int r = 0; r < g->rows; r++)
    for (int c = 0; c < g->cols; c++)
      {
        int m = lnmask[r * ln_cols + c];

        if (m)
          ocell_put(g->col + c, g->row + r, ln_glyph(m),
                    lnink[r * ln_cols + c], 0x000000);
      }
}

/* ---- pixels of a docked graphics window --------------------------------- */

/* The dashboard draws its gauges as pixels.  A docked graphics window's
 * canvas is shown in its cells: shapes standing on a cell's floor (the
 * gauge wedges) in eighth blocks, anything else in half blocks; where
 * text sits, the colour covering most of the cell becomes the text's
 * background, as the labels sit on the gauges in X11. */
static uint32_t *gp_bg;
static size_t gp_cap;
static int gp_col, gp_row, gp_cols, gp_rows;

/* When at least half of a pixel rectangle is lit, its commonest colour;
 * otherwise 0. */
static uint32_t cover(const struct term_window *w, int x0, int y0, int x1,
                      int y1)
{
  uint32_t col[4] = { 0 };
  int cnt[4] = { 0 }, n = 0, lit = 0, best = -1;

  if (x1 > w->width)
    x1 = w->width;
  if (y1 > w->height)
    y1 = w->height;
  for (int y = y0; y < y1; y++)
    for (int x = x0; x < x1; x++)
      {
        uint32_t v = w->px[(size_t) y * w->width + x];
        int k;

        n++;
        if (!v)
          continue;
        lit++;
        for (k = 0; k < 4 && cnt[k] && col[k] != v; k++)
          ;
        if (k == 4)
          continue;
        col[k] = v;
        cnt[k]++;
      }
  for (int k = 0; k < 4; k++)
    if (cnt[k] && (best < 0 || cnt[k] > cnt[best]))
      best = k;
  if (best < 0 || n == 0 || lit * 2 < n)
    return 0;
  return col[best];
}

static void graph_pixels(struct term_window *w, int c0, int r0, int cols,
                         int rows)
{
  size_t n;

  gp_cols = 0;
  if (w->type != TWIN_GRAPH || !w->px || w->rows <= 0)
    return;
  if (cols > w->cols)
    cols = w->cols;
  if (rows > w->rows)
    rows = w->rows;
  n = (size_t) (cols > 0 ? cols : 1) * (rows > 0 ? rows : 1);
  if (gp_cap < n)
    {
      free(gp_bg);
      gp_bg = malloc(n * sizeof(uint32_t));
      gp_cap = gp_bg ? n : 0;
      if (!gp_bg)
        return;
    }
  gp_col = c0;
  gp_row = r0;
  gp_cols = cols;
  gp_rows = rows;
  for (int r = 0; r < rows; r++)
    {
      int y0 = (int) ((long) r * w->height / w->rows);
      int y1 = (int) ((long) (r + 1) * w->height / w->rows);
      int ym = (y0 + y1) / 2;

      for (int c = 0; c < cols; c++)
        {
          int x0 = c * W_Textwidth, x1 = x0 + W_Textwidth;
          uint32_t top = cover(w, x0, y0, x1, ym);
          uint32_t bot = cover(w, x0, ym, x1, y1);
          int k = 0;

          gp_bg[r * cols + c] = cover(w, x0, y0, x1, y1);
          /* Rows filled from the bottom of the cell up, as the gauges
           * are: shown in eighths, so that a wedge keeps its slope. */
          while (k < y1 - y0 && cover(w, x0, y1 - 1 - k, x1, y1 - k))
            k++;
          if (k > 0 && k < y1 - y0 &&
              !cover(w, x0, y0, x1, y1 - k))
            {
              int e = (k * 8 + (y1 - y0) / 2) / (y1 - y0);
              uint32_t fill = cover(w, x0, y1 - k, x1, y1);

              if (e < 1)
                e = 1;
              if (e >= 8)
                ocell_put(c0 + c, r0 + r, ' ', 0xffffff, fill);
              else
                ocell_put(c0 + c, r0 + r, 0x2580 + e, fill, 0x000000);
            }
          else if (top && top == bot)
            ocell_put(c0 + c, r0 + r, ' ', 0xffffff, top);
          else if (top)
            ocell_put(c0 + c, r0 + r, 0x2580, top, bot);
          else if (bot)
            ocell_put(c0 + c, r0 + r, 0x2584, bot, 0x000000);
        }
    }
}

/* The background under text at a screen cell. */
static uint32_t text_paper(int sc, int sr, uint32_t paper)
{
  int c = sc - gp_col, r = sr - gp_row;

  if (gp_cols <= 0 || c < 0 || r < 0 || c >= gp_cols || r >= gp_rows ||
      !gp_bg[r * gp_cols + c])
    return paper;
  return gp_bg[r * gp_cols + c];
}

/* The cells of a graphics or text window's grid, and of its children. */
static void grid_text(const struct region *g, struct term_window *w,
                      int col0, int row0, int first, uint32_t paper)
{
  int cmax = g->inner_col + g->cols - (g->kind == REG_POPUP ? 2 : 0);
  int rmax = g->inner_row + g->rows - (g->kind == REG_POPUP ? 2 : 0);

  if (!w->cells)
    return;
  for (int r = first; r < w->rows; r++)
    {
      int sr = row0 + r - first;

      if (sr >= rmax)
        break;
      for (int c = 0; c < w->cols; c++)
        {
          const struct term_cell *k = &w->cells[r * w->cols + c];
          int sc = col0 + c;
          uint32_t bgc;

          if (sc >= cmax)
            break;
          bgc = k->bg == TERM_NOBG ? text_paper(sc, sr, paper)
            : term_palette[k->bg];
          if (!k->ch && k->bg == TERM_NOBG)
            continue;
          ocell_put(sc, sr, k->ch ? k->ch : ' ', ink(k->fg), bgc);
        }
    }
  if (w->type != TWIN_GRAPH)
    return;
  for (int j = 0; j < nwins; j++)
    {
      struct term_window *k = wins[j];
      int kc, kr;

      if (k->parent != w || !k->mapped)
        continue;
      kc = col0 + grid_col(k->x);
      kr = row0 + grid_row(w, k->y) - first;
      if (k->type == TWIN_MENU)
        {
          for (int r = 0; r < k->rows && kr + r < rmax; r++)
            for (int c = 0; c < (int) strlen(k->menu[r].text) &&
                 kc + k->menu[r].column + c < cmax; c++)
              ocell_put(kc + k->menu[r].column + c, kr + r,
                        (unsigned char) k->menu[r].text[c],
                        ink(k->menu[r].color), paper);
        }
      else
        grid_text(g, k, kc, kr, 0, paper);
    }
}

/* A popup's title: the window's name as a player would say it. */
static const char *popup_title(const char *name)
{
  static const char *const titles[][2] = {
    {"help", " Keys "}, {"option", " Options "}, {"planet", " Planets "},
    {"rank", " Ranks "}, {"player", " Players "}, {"war", " War "},
    {"info", " Info "}, {"stats", " Status "}, {"netstat", " Network "},
    {"pingStats", " Ping "}, {"lagMeter", " Lag "}, {"UDP", " UDP "},
    {"macrow", " Macros "}, {"DocWin", " Documentation "},
    {"xtrekrcWin", " netrekrc "}, {"sound", " Sound "},
    {"review_all", " Messages to all "}, {"review_team", " Team messages "},
    {"review_your", " Your messages "}, {"review_kill", " Kills "},
    {"review_phaser", " Phasers "}, {"review", " Messages "},
    {"tools", " Tools "}, {"count", " Count "},
  };

  for (size_t i = 0; i < sizeof(titles) / sizeof(titles[0]); i++)
    if (strcmp(name, titles[i][0]) == 0)
      return titles[i][1];
  return name;
}

static void draw_text_region(struct region *g)
{
  struct term_window *w = g->win;
  int c0 = g->inner_col, r0 = g->inner_row;
  int cols = g->cols, rows = g->rows;
  uint32_t paper = 0x000000;

  if (g->kind == REG_POPUP)
    {
      uint32_t frame_ink = 0x7a8aa0;
      int titlelen;

      paper = 0x0c0e14;
      cols -= 2;
      rows -= 2;
      for (int r = 0; r < g->rows; r++)
        for (int c = 0; c < g->cols; c++)
          {
            uint32_t ch = ' ';
            int top = r == 0, bot = r == g->rows - 1;
            int lft = c == 0, rgt = c == g->cols - 1;

            if (top && lft)
              ch = 0x256d;
            else if (top && rgt)
              ch = 0x256e;
            else if (bot && lft)
              ch = 0x2570;
            else if (bot && rgt)
              ch = 0x256f;
            else if (top || bot)
              ch = 0x2500;
            else if (lft || rgt)
              ch = 0x2502;
            ocell_put(g->col + c, g->row + r, ch, frame_ink, paper);
          }
      {
        const char *title = popup_title(w->name);

        titlelen = (int) strlen(title);
        if (titlelen > g->cols - 4)
          titlelen = g->cols - 4;
        for (int k = 0; k < titlelen; k++)
          ocell_put(g->col + 2 + k, g->row, (unsigned char) title[k],
                    0xc8d2e6, paper);
      }
    }
  else
    {
      for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++)
          ocell_put(g->col + c, g->row + r, ' ', 0xffffff, paper);
    }

  switch (w->type)
    {
    case TWIN_SCROLL:
      {
        int show = w->nlines < rows ? w->nlines : rows;
        int start = w->nlines - show;

        g->first = start;
        for (int i = 0; i < show; i++)
          {
            const struct term_line *l =
              &w->lines[(w->firstline + start + i) % TERM_SCROLL_KEEP];

            for (int k = 0; l->text[k] && k < cols; k++)
              ocell_put(c0 + k, r0 + i, (unsigned char) l->text[k],
                        ink(l->color), paper);
          }
      }
      break;
    case TWIN_MENU:
      for (int r = 0; r < w->rows && r < rows; r++)
        {
          const struct term_menuitem *m = &w->menu[r];

          for (int k = 0; m->text[k] && m->column + k < cols; k++)
            ocell_put(c0 + m->column + k, r0 + r, (unsigned char) m->text[k],
                      ink(m->color), paper);
        }
      break;
    default:
      g->first = 0;
      graph_pixels(w, c0, r0, cols, rows);
      grid_text(g, w, c0, r0, 0, paper);
      gp_cols = 0;
      break;
    }
}

/* The session log gets the layout whenever it changes. */
static void log_layout(void)
{
  static char last[2048];
  char now[2048];
  size_t o = 0;

  o += (size_t) snprintf(now + o, sizeof(now) - o, "%dx%d", scr_cols,
                         scr_rows);
  for (int i = 0; i < nregions && o < sizeof(now) - 64; i++)
    o += (size_t) snprintf(now + o, sizeof(now) - o, " %s%s@%d,%d+%dx%d",
                           regions[i].kind == REG_PICTURE ? "pic:" :
                           regions[i].kind == REG_POPUP ? "pop:" : "",
                           regions[i].win->name, regions[i].col,
                           regions[i].row, regions[i].cols, regions[i].rows);
  if (strcmp(now, last) != 0)
    {
      fprintf(stderr, "termwindow: layout %s\n", now);
      memcpy(last, now, sizeof(last));
    }
}

/* The session log also gets the ship's state when it changes and, every
 * SNAPSHOT_S seconds, the text on the screen. */
#define SNAPSHOT_S 30.0

static void log_state(void)
{
  static int last = -1;
  static const char *names[] = { "free", "outfit", "alive", "explode",
    "dead", "observe"
  };
  int st = me ? me->p_status : -1;

  if (st == last)
    return;
  last = st;
  if (st >= 0 && st < (int) (sizeof(names) / sizeof(names[0])))
    fprintf(stderr, "termwindow: state %s\n", names[st]);
  else
    fprintf(stderr, "termwindow: state %d\n", st);
}

static void log_snapshot(void)
{
  static double last;
  double now = av_now();
  char line[4 * 512 + 1];

  if (last != 0 && now - last < SNAPSHOT_S)
    return;
  last = now;
  fprintf(stderr, "termwindow: snapshot %dx%d\n", scr_cols, scr_rows);
  for (int r = 0; r < scr_rows; r++)
    {
      size_t o = 0, end = 0;

      for (int c = 0; c < scr_cols && c < 512; c++)
        {
          uint32_t ch = ocells[(size_t) r * scr_cols + c].ch;

          if (ch == 0)
            ch = ' ';
          if (ch < 0x80)
            line[o++] = (char) ch;
          else if (ch < 0x800)
            {
              line[o++] = (char) (0xc0 | ch >> 6);
              line[o++] = (char) (0x80 | (ch & 0x3f));
            }
          else if (ch < 0x10000)
            {
              line[o++] = (char) (0xe0 | ch >> 12);
              line[o++] = (char) (0x80 | (ch >> 6 & 0x3f));
              line[o++] = (char) (0x80 | (ch & 0x3f));
            }
          else
            {
              line[o++] = (char) (0xf0 | ch >> 18);
              line[o++] = (char) (0x80 | (ch >> 12 & 0x3f));
              line[o++] = (char) (0x80 | (ch >> 6 & 0x3f));
              line[o++] = (char) (0x80 | (ch & 0x3f));
            }
          if (ch != ' ')
            end = o;
        }
      line[end] = 0;
      fprintf(stderr, "| %s\n", line);
    }
}

static void compose(void)
{
  size_t fn, on;
  int fstride;

  fn = (size_t) scr_cols * frame_sx * scr_rows * frame_sy * 3;
  on = (size_t) scr_cols * scr_rows;
  if (frame_cap < fn)
    {
      free(frame);
      frame = malloc(fn);
      frame_cap = frame ? fn : 0;
    }
  if (ocells_cap < on)
    {
      free(ocells);
      ocells = malloc(on * sizeof(*ocells));
      ocells_cap = ocells ? on : 0;
    }
  if (!frame || !ocells)
    return;
  memset(frame, 0, fn);
  memset(ocells, 0, on * sizeof(*ocells));
  fstride = scr_cols * frame_sx * 3;

  layout();
  log_layout();
  for (int i = 0; i < nregions; i++)
    {
      if (regions[i].kind == REG_PICTURE)
        draw_picture(&regions[i], fstride);
      else
        draw_text_region(&regions[i]);
    }
  log_state();
  log_snapshot();
  term_overlay_submit(ocells, scr_cols, scr_rows);
  av_render_submit(frame, scr_cols * frame_sx, scr_rows * frame_sy, fstride);
}

/* =========================================================================
 * Picture modes and the render thread
 * ========================================================================= */

static int render_on;

static void frame_scale_for(const av_backend * be)
{
  if (be == &av_backend_half)
    {
      frame_sx = 1;
      frame_sy = 2;
    }
  else if (av_half_family(be))
    {
      frame_sx = 2;
      frame_sy = 4;
    }
  else
    {
      frame_sx = 4;
      frame_sy = 8;
    }
}

static void fill_cfg(av_config * c)
{
  int pw, ph;

  av_config_init(c);
  c->symbols = AV_SYM_FINE;
  c->color = AV_COLOR_TRUE;
  c->cols = scr_cols;
  c->rows = scr_rows;
  if (av_term_text_pixels(&pw, &ph))
    {
      c->cell_w = pw / (scr_cols > 0 ? scr_cols : 1);
      c->cell_h = ph / (scr_rows > 0 ? scr_rows : 1);
    }
}

static const char *const picture_order[] = {
  "sextant", "braille", "half", "chafa", NULL
};

static void cycle_picture(void)
{
  int i, k;
  const av_backend *be = NULL;

  for (i = 0; picture_order[i]; i++)
    if (backend && strcmp(picture_order[i], backend->name) == 0)
      break;
  for (k = 1; k <= 4 && !be; k++)
    {
      const char *n = picture_order[(i + k) % 4];

      be = av_backend_find(n);
    }
  if (!be || be == backend)
    return;
  backend = be;
  frame_scale_for(be);
  fill_cfg(&cfg);
  av_render_switch(be, &cfg);
  fprintf(stderr, "termwindow: picture %s\n", be->name);
  term_dirty = 1;
}

static void layout_and_compose(int force)
{
  int cols, rows;

  (void) force;
  av_term_size(&cols, &rows);
  if (cols != scr_cols || rows != scr_rows)
    {
      scr_cols = cols;
      scr_rows = rows;
      fill_cfg(&cfg);
      if (render_on)
        av_render_reconfigure(&cfg);
      if (pointer_pixels)
        {
          int pw, ph;

          if (av_term_text_pixels(&pw, &ph))
            {
              cell_w = pw / cols;
              cell_h = ph / rows;
            }
        }
    }
  compose();
}

void W_Flush(void)
{
  double now = av_now();

  if (!render_on || !term_dirty || now - last_present < FRAME_S)
    return;
  term_dirty = 0;
  last_present = now;
  layout_and_compose(0);
}

void W_FlushWindow(W_Window window)
{
  (void) window;
  W_Flush();
}

/* =========================================================================
 * Start and end
 * ========================================================================= */

static int tty_fd = -1;
static FILE *capture;           /* stdout and stderr, when no log was asked */
static int saved_err_fd = -1;

/* After the terminal is restored: the last lines the client printed, so
 * that a reason for leaving (a full server, a lost connection) is seen. */
static void show_tail(void)
{
  char buf[8192];
  long size;
  size_t n, i;
  int lines = 0;

  if (!capture || tty_fd < 0)
    return;
  fflush(stdout);
  fflush(stderr);
  if (fseek(capture, 0, SEEK_END) != 0)
    return;
  size = ftell(capture);
  if (size <= 0)
    return;
  n = size > (long) sizeof(buf) ? sizeof(buf) : (size_t) size;
  if (fseek(capture, size - (long) n, SEEK_SET) != 0)
    return;
  n = fread(buf, 1, n, capture);
  /* The game's last eight lines, leaving out the backend's own log
   * lines, screen snapshots and the defaults file's path. */
  {
    size_t start[8], len[8], end = n;
    int k;

    while (end > 0 && lines < 8)
      {
        size_t b = end;

        if (buf[b - 1] == '\n')
          b--;
        while (b > 0 && buf[b - 1] != '\n')
          b--;
        if (b == 0 && size > (long) n)  /* a partial first line */
          break;
        if (strncmp(buf + b, "termwindow:", 11) != 0 &&
            strncmp(buf + b, "| ", 2) != 0 && strncmp(buf + b, "|\n", 2) &&
            strncmp(buf + b, "reading defaults file", 21) != 0 &&
            end - b > 1)
          {
            start[lines] = b;
            len[lines] = end - b;
            lines++;
          }
        end = b;
      }
    for (k = lines - 1; k >= 0; k--)
      if (write(tty_fd, buf + start[k], len[k]) < 0)
        return;
  }
  (void) i;
}

/* The terminal as it was found. */
static void term_release(void)
{
  if (render_on)
    {
      av_render_stop();
      render_on = 0;
      if (backend)
        backend->shutdown();
    }
  av_term_restore();
}

static void term_end(void)
{
  term_release();
  show_tail();
}

/* A terminal shows one game at a time: the game chosen in the server
 * list replaces the list in this process, and has the terminal from it. */
void term_hand_over(void)
{
  term_release();
}

static const av_keys_sink sink = {
  on_key, text_input, on_mouse, NULL, NULL, NULL, NULL, NULL
};

void W_Initialize(char *display_name)
{
  const char *log = getenv("NETREK_LOG");
  const char *pic;
  int fd, pw, ph;

  (void) display_name;

  /* The terminal keeps its own descriptor; stdout and stderr go to the
   * log, where the game's many prints cannot spoil the screen.  When
   * stdout is already somewhere else, as when a launcher sends it to a
   * log from the start, the terminal is the controlling one. */
  if (isatty(STDOUT_FILENO))
    tty_fd = dup(STDOUT_FILENO);
  else
    tty_fd = open("/dev/tty", O_RDWR | O_NOCTTY);
  if (tty_fd < 0)
    {
      perror("termwindow: dup");
      exit(1);
    }
  fcntl(tty_fd, F_SETFD, FD_CLOEXEC);
  av_term_set_out_fd(tty_fd);
  av_term_set_kitty(0);
  if (av_term_init() != 0)
    exit(1);

  saved_err_fd = dup(STDERR_FILENO);
  if (log && *log)
    fd = open(log, O_WRONLY | O_CREAT | O_APPEND, 0644);
  else
    {
      capture = tmpfile();
      fd = capture ? dup(fileno(capture)) : open("/dev/null", O_WRONLY);
    }
  if (fd >= 0)
    {
      fflush(stdout);
      fflush(stderr);
      dup2(fd, STDOUT_FILENO);
      dup2(fd, STDERR_FILENO);
      close(fd);
      setvbuf(stdout, NULL, _IOLBF, 0);
      setvbuf(stderr, NULL, _IONBF, 0);
    }
  if (log && *log && !capture)
    capture = fopen(log, "r");
  atexit(term_end);

  av_term_size(&scr_cols, &scr_rows);
  if (av_term_text_pixels(&pw, &ph))
    {
      cell_w = pw / scr_cols;
      cell_h = ph / scr_rows;
    }

  /* The pointer: pixel reports when the terminal said how big a cell is,
   * cell reports otherwise.  "termMouse: off" leaves it to the terminal,
   * for selecting text. */
  have_pointer = booleanDefault("termMouse", 1);
  if (have_pointer)
    {
      if (cell_w > 0 && cell_h > 0)
        {
          pointer_pixels = 1;
          av_term_pointer_on(1, 0);
        }
      else
        av_term_pointer_cells();
    }
  else
    aim_kbd = 1;
  av_keys_init(&sink, 0);

  pic = getenv("NETREK_PICTURE");
  if (!pic || !*pic)
    pic = getdefault("termPicture");
  backend = av_backend_find(pic && *pic ? pic : "sextant");
  if (!backend)
    backend = &av_backend_sextant;
  frame_scale_for(backend);
  fill_cfg(&cfg);
  if (backend->init(&cfg) != 0 || av_render_start(backend, &cfg) != 0)
    {
      fprintf(stderr, "termwindow: cannot start the picture\n");
      exit(1);
    }
  render_on = 1;
  fprintf(stderr, "termwindow: %dx%d cells, picture %s, pointer %s\n",
          scr_cols, scr_rows, backend->name,
          !have_pointer ? "off" : pointer_pixels ? "pixels" : "cells");

  W_MyPlanetFont = W_RegularFont;
  W_FriendlyPlanetFont = W_RegularFont;
  W_EnemyPlanetFont = W_RegularFont;
}

void W_Deinitialize(void)
{
  term_end();
}

/* =========================================================================
 * The rest of Wlib
 * ========================================================================= */

void W_Beep(void)
{
}

int W_Mono(void)
{
  return 0;
}

void W_ProbeLatency(W_Window w)
{
  (void) w;
}

void W_FullScreenInitialise(void)
{
}

void W_FullScreenOn(W_Window w)
{
  (void) w;
}

void W_FullScreenOff(W_Window w)
{
  (void) w;
}

int W_FullScreenToggle(W_Window w)
{
  (void) w;
  return FULLSCREEN_NOT_COMPILED;
}

void W_FullScreenBegin(W_Window w)
{
  (void) w;
}

void W_FullScreen(W_Window w)
{
  (void) w;
}

void W_DefineCursor(W_Window w, int width, int height, char *bits,
                    char *mask, int xhot, int yhot)
{
  (void) w;
  (void) width;
  (void) height;
  (void) bits;
  (void) mask;
  (void) xhot;
  (void) yhot;
}

void W_DefineMapcursor(W_Window w)
{
  (void) w;
}

void W_DefineLocalcursor(W_Window w)
{
  (void) w;
}

void W_DefineFedCursor(W_Window w)
{
  (void) w;
}

void W_DefineRomCursor(W_Window w)
{
  (void) w;
}

void W_DefineKliCursor(W_Window w)
{
  (void) w;
}

void W_DefineOriCursor(W_Window w)
{
  (void) w;
}

void W_DefineTrekCursor(W_Window w)
{
  (void) w;
}

void W_DefineWarningCursor(W_Window w)
{
  (void) w;
}

void W_DefineTextCursor(W_Window w)
{
  (void) w;
}

void W_DefineArrowCursor(W_Window w)
{
  (void) w;
}

void W_CameraSnap(W_Window w)
{
  (void) w;
}

int checkMapped(char *name)
{
  char buf[100];

  snprintf(buf, sizeof(buf), "%s.mapped", name);
  return booleanDefault(buf, 0);
}

int checkMappedPref(char *name, int preferred)
{
  char buf[100];

  snprintf(buf, sizeof(buf), "%s.mapped", name);
  return booleanDefault(buf, preferred);
}

void pastebuffer(void)
{
}

#endif /* HAVE_TERM */
