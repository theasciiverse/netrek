/* termoverlay.c - the text cells laid over the picture.
 *
 * W_Flush() builds a grid of terminal cells: the text windows, the text
 * written into the tactical and galactic windows, menus and popups.  It is
 * handed over here, and the render thread lays the newest copy over the
 * picture cells (av_half.c) or writes it after the picture (chafa).
 *
 * This implements av_overlay.h, Aftershock's interface for the same job.
 */

#include "config.h"

#ifdef HAVE_TERM

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "termwindow.h"
#include "av_overlay.h"
#include "av_term.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct term_ocell *pending, *shown;
static int pending_cols, pending_rows, shown_cols, shown_rows;
static size_t pending_cap, shown_cap;
static int have_pending;

void term_overlay_submit(const struct term_ocell *cells, int cols, int rows)
{
  size_t n = (size_t) cols * rows;

  pthread_mutex_lock(&lock);
  if (pending_cap < n)
    {
      free(pending);
      pending = malloc(n * sizeof(*pending));
      pending_cap = pending ? n : 0;
    }
  if (pending)
    {
      memcpy(pending, cells, n * sizeof(*pending));
      pending_cols = cols;
      pending_rows = rows;
      have_pending = 1;
    }
  pthread_mutex_unlock(&lock);
}

/* Render thread: take the newest grid, if there is one. */
static int take_latest(void)
{
  pthread_mutex_lock(&lock);
  if (have_pending)
    {
      size_t n = (size_t) pending_cols * pending_rows;

      if (shown_cap < n)
        {
          free(shown);
          shown = malloc(n * sizeof(*shown));
          shown_cap = shown ? n : 0;
        }
      if (shown)
        {
          memcpy(shown, pending, n * sizeof(*shown));
          shown_cols = pending_cols;
          shown_rows = pending_rows;
        }
      have_pending = 0;
    }
  pthread_mutex_unlock(&lock);
  return shown != NULL;
}

void av_overlay_capture(void)
{
}

int av_overlay_reserved_rows(void)
{
  return 0;
}

static uint32_t darken(uint32_t a, uint32_t b)
{
  unsigned r = (((a >> 16) & 255) + ((b >> 16) & 255)) / 2;
  unsigned g = (((a >> 8) & 255) + ((b >> 8) & 255)) / 2;
  unsigned bl = ((a & 255) + (b & 255)) / 2;

  return ((r * 30 / 100) << 16) | ((g * 30 / 100) << 8) | (bl * 30 / 100);
}

#define AT(p, c, r) (*(uint32_t *) ((char *) (p) + \
                     ((size_t) (r) * cols + (c)) * stride))

void av_overlay_apply_cells(int cols, int rows, uint32_t * top,
                            uint32_t * bot, uint32_t * ch, size_t stride)
{
  int r, c;

  if (!take_latest())
    return;
  for (r = 0; r < rows && r < shown_rows; r++)
    for (c = 0; c < cols && c < shown_cols; c++)
      {
        const struct term_ocell *o = &shown[r * shown_cols + c];
        uint32_t paper;

        if (!o->ch)
          continue;
        paper = o->paper;
        if (paper == TERM_PAPER_PICTURE)
          paper = darken(AT(top, c, r), AT(bot, c, r));
        AT(top, c, r) = o->ink;
        AT(bot, c, r) = paper;
        AT(ch, c, r) = o->ch;
      }
}

static size_t put_utf8(char *b, uint32_t c)
{
  if (c < 0x80)
    {
      b[0] = (char) c;
      return 1;
    }
  if (c < 0x800)
    {
      b[0] = (char) (0xC0 | (c >> 6));
      b[1] = (char) (0x80 | (c & 0x3F));
      return 2;
    }
  if (c < 0x10000)
    {
      b[0] = (char) (0xE0 | (c >> 12));
      b[1] = (char) (0x80 | ((c >> 6) & 0x3F));
      b[2] = (char) (0x80 | (c & 0x3F));
      return 3;
    }
  b[0] = (char) (0xF0 | (c >> 18));
  b[1] = (char) (0x80 | ((c >> 12) & 0x3F));
  b[2] = (char) (0x80 | ((c >> 6) & 0x3F));
  b[3] = (char) (0x80 | (c & 0x3F));
  return 4;
}

/* For backends that write their own picture: the text cells after it. */
void av_overlay_emit(int cols, int rows, int origin_col, int origin_row)
{
  size_t cap, o = 0;
  char *out;
  int r, c;
  uint32_t fg = 0xfffffffe, bg = 0xfffffffe;

  if (!take_latest())
    return;
  cap = (size_t) shown_cols * shown_rows * 64 + 64;
  out = malloc(cap);
  if (!out)
    return;
  o += (size_t) snprintf(out + o, cap - o, "\033[?2026h");
  for (r = 0; r < rows && r < shown_rows; r++)
    for (c = 0; c < cols && c < shown_cols; c++)
      {
        const struct term_ocell *k = &shown[r * shown_cols + c];
        uint32_t paper;

        if (!k->ch)
          continue;
        paper = k->paper == TERM_PAPER_PICTURE ? 0x101010 : k->paper;
        o += (size_t) snprintf(out + o, cap - o, "\033[%d;%dH",
                               origin_row + r, origin_col + c);
        if (k->ink != fg)
          {
            fg = k->ink;
            o += (size_t) snprintf(out + o, cap - o, "\033[38;2;%u;%u;%um",
                                   (fg >> 16) & 255, (fg >> 8) & 255,
                                   fg & 255);
          }
        if (paper != bg)
          {
            bg = paper;
            o += (size_t) snprintf(out + o, cap - o, "\033[48;2;%u;%u;%um",
                                   (bg >> 16) & 255, (bg >> 8) & 255,
                                   bg & 255);
          }
        o += put_utf8(out + o, k->ch);
      }
  o += (size_t) snprintf(out + o, cap - o, "\033[0m\033[?2026l");
  av_term_write_raw(out, o);
  free(out);
}

#endif /* HAVE_TERM */
