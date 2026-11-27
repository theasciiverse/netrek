/* termsprite.c - the PNG pixmaps for the terminal Wlib backend.
 *
 * The game-facing sprite API of x11sprite.c and sdl2sprite.c (S_Ship,
 * S_Torp, S_Plasma, S_mPlanet and friends, W_DrawSprite, W_ReadImage,
 * W_DrawImage), with the images read by libpng into RGBA and drawn into
 * the windows' pixel canvases.  A sprite sheet is a PNG whose height is
 * its width times the number of views, as in the other backends.
 */

#include "config.h"

#ifdef HAVE_TERM

#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "Wlib.h"
#include "defs.h"
#include "struct.h"
#include "data.h"
#include "defaults.h"
#include "termwindow.h"

struct term_sprite {
  uint8_t *rgba;                /* width x (height * nviews) */
  int width, height, nviews, view, cloak;
  struct term_window *target;
};

#define NUM_PL_IMGS 11

#define PL_PIX_UKN    0
#define PL_PIX_ROCK   1
#define PL_PIX_AGRI   2
#define PL_PIX_ARMY   3
#define PL_PIX_REPAIR 4
#define PL_PIX_FUEL   5
#define PL_PIX_IND    6

static const int reremap[5] = {
  NO_IND_PIX, NO_FED_PIX, NO_ROM_PIX, NO_KLI_PIX, NO_ORI_PIX
};

static struct term_sprite mplanetImg[NUM_PL_IMGS];
static struct term_sprite shipImg[NUMTEAM + 1][NUM_TYPES];
static struct term_sprite torpImg[NUMTEAM + 1][2];
static struct term_sprite plasmaImg[NUMTEAM + 1][2];
static struct term_sprite cloakImg;
static struct term_sprite explosionImg[2];

static const char teamnames[NUMTEAM + 1][4] = {
  "Ind", "Fed", "Rom", "Kli", "Ori"
};

static const char mplanetfiles[NUM_PL_IMGS][12] = {
  "UNKN.png", "ROCK.png", "AGRI.png", "army.png",
  "repair.png", "fuel.png", "Ind.png", "Fed.png",
  "Rom.png", "Kli.png", "Ori.png"
};
static const char shipfiles[NUM_TYPES][8] = {
  "SC.png", "DD.png", "CA.png", "BB.png",
  "AS.png", "SB.png", "GA.png", "AT.png"
};
static const char torpfiles[2][14] = { "torp.png", "torp_det.png" };
static const char plasmafiles[2][16] = { "plasma.png", "plasma_det.png" };
static const char cloakfile[10] = "cloak.png";
static const char explosionfiles[2][18] = { "explosion.png",
  "sbexplosion.png"
};

static char pixmapDir[1024];

#define ALL_PIX_MISSING (NO_IND_PIX | NO_FED_PIX | NO_ROM_PIX | NO_KLI_PIX | \
                         NO_ORI_PIX | NO_WEP_PIX | NO_EXP_PIX | NO_CLK_PIX | \
                         NO_MAP_PIX | NO_BG_PIX | NO_PIXMAPS)

static int is_dir(const char *p)
{
  struct stat st;

  return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static void GetPixmapDir(void)
{
  char *pd;

  if (pixmapDir[0] != '\0')
    return;
  pd = getdefault("pixmapDir");
  if (pd)
    snprintf(pixmapDir, sizeof(pixmapDir), "%s", pd);
  else
    snprintf(pixmapDir, sizeof(pixmapDir), "%s",
             "/usr/share/pixmaps/netrek-client-cow");
  if (strcmpi(pixmapDir, "None") == 0 || (pixMissing & NO_PIXMAPS))
    {
      pixMissing = ALL_PIX_MISSING;
      fprintf(stderr, "termsprite: pixmaps turned off\n");
    }
  else if (!is_dir(pixmapDir))
    {
      if (is_dir("pixmaps"))
        strcpy(pixmapDir, "pixmaps");
      else
        {
          pixMissing = ALL_PIX_MISSING;
          fprintf(stderr, "termsprite: pixmaps not found\n");
        }
    }
}

/* Reads a PNG as 8 bit RGBA; NULL on any failure.  Images larger than a
 * pixmap ever is are refused. */
static uint8_t *read_png(const char *path, int *w, int *h)
{
  FILE *f = fopen(path, "rb");
  png_structp png;
  png_infop info;
  uint8_t *data = NULL;
  png_bytep *rows = NULL;
  png_uint_32 pw, ph;
  int depth, ctype;

  if (!f)
    return NULL;
  png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
  info = png ? png_create_info_struct(png) : NULL;
  if (!png || !info)
    {
      png_destroy_read_struct(&png, &info, NULL);
      fclose(f);
      return NULL;
    }
  if (setjmp(png_jmpbuf(png)))
    {
      png_destroy_read_struct(&png, &info, NULL);
      free(data);
      free(rows);
      fclose(f);
      return NULL;
    }
  png_init_io(png, f);
  png_read_info(png, info);
  png_get_IHDR(png, info, &pw, &ph, &depth, &ctype, NULL, NULL, NULL);
  if (pw == 0 || ph == 0 || pw > 4096 || ph > 65536)
    longjmp(png_jmpbuf(png), 1);
  if (depth == 16)
    png_set_strip_16(png);
  if (ctype == PNG_COLOR_TYPE_PALETTE)
    png_set_palette_to_rgb(png);
  if (ctype == PNG_COLOR_TYPE_GRAY && depth < 8)
    png_set_expand_gray_1_2_4_to_8(png);
  if (png_get_valid(png, info, PNG_INFO_tRNS))
    png_set_tRNS_to_alpha(png);
  if (ctype == PNG_COLOR_TYPE_GRAY || ctype == PNG_COLOR_TYPE_GRAY_ALPHA)
    png_set_gray_to_rgb(png);
  if (!(ctype & PNG_COLOR_MASK_ALPHA) && !png_get_valid(png, info,
                                                        PNG_INFO_tRNS))
    png_set_filler(png, 0xff, PNG_FILLER_AFTER);
  png_read_update_info(png, info);
  if (png_get_rowbytes(png, info) != pw * 4)
    longjmp(png_jmpbuf(png), 1);
  data = malloc((size_t) pw * ph * 4);
  rows = malloc(ph * sizeof(png_bytep));
  if (!data || !rows)
    longjmp(png_jmpbuf(png), 1);
  for (png_uint_32 y = 0; y < ph; y++)
    rows[y] = data + (size_t) y * pw * 4;
  png_read_image(png, rows);
  png_read_end(png, NULL);
  png_destroy_read_struct(&png, &info, NULL);
  free(rows);
  fclose(f);
  *w = (int) pw;
  *h = (int) ph;
  return data;
}

static int load_sprite(const char *path, struct term_sprite *s,
                       struct term_window *target)
{
  int w, h, nviews;
  uint8_t *data;

  if (access(path, R_OK) != 0)
    {
      fprintf(stderr, "termsprite: not readable: %s\n", path);
      return 1;
    }
  data = read_png(path, &w, &h);
  if (!data)
    {
      fprintf(stderr, "termsprite: cannot read %s\n", path);
      return 1;
    }
  nviews = w > 0 ? h / w : 1;
  if (nviews < 1 || nviews * w != h)
    nviews = 1;
  if (s->rgba)
    term_sprite_forget(s->rgba, (size_t) s->width * s->height * s->nviews * 4);
  free(s->rgba);
  s->rgba = data;
  s->width = w;
  s->height = h / nviews;
  s->nviews = nviews;
  s->view = 0;
  s->cloak = 0;
  s->target = target;
  return 0;
}

void term_GetPixmaps(W_Window tactical, W_Window galactic)
{
  struct term_window *tac = (struct term_window *) tactical;
  struct term_window *gal = (struct term_window *) galactic;
  char buf[2048];
  int i, j, missing;

  GetPixmapDir();
  if (pixMissing & NO_PIXMAPS)
    return;

  for (i = 0; i <= NUMTEAM; i++)
    {
      missing = 0;
      for (j = 0; j < NUM_TYPES; j++)
        {
          snprintf(buf, sizeof(buf), "%s/%s/%s", pixmapDir, teamnames[i],
                   shipfiles[j]);
          missing += load_sprite(buf, &shipImg[i][j], tac);
        }
      if (missing == NUM_TYPES)
        pixMissing |= reremap[i];
    }

  missing = 0;
  for (i = 0; i <= NUMTEAM; i++)
    for (j = 0; j < 2; j++)
      {
        snprintf(buf, sizeof(buf), "%s/%s/%s", pixmapDir, teamnames[i],
                 torpfiles[j]);
        missing += load_sprite(buf, &torpImg[i][j], tac);
        snprintf(buf, sizeof(buf), "%s/%s/%s", pixmapDir, teamnames[i],
                 plasmafiles[j]);
        missing += load_sprite(buf, &plasmaImg[i][j], tac);
      }
  if (missing == (NUMTEAM + 1) * 4)
    pixMissing |= NO_WEP_PIX;

  missing = 0;
  for (i = 0; i < 2; i++)
    {
      snprintf(buf, sizeof(buf), "%s/Misc/%s", pixmapDir, explosionfiles[i]);
      missing += load_sprite(buf, &explosionImg[i], tac);
    }
  if (missing == 2)
    pixMissing |= NO_EXP_PIX;

  missing = 0;
  for (i = 0; i < NUM_PL_IMGS; i++)
    {
      snprintf(buf, sizeof(buf), "%s/Planets/Map/%s", pixmapDir,
               mplanetfiles[i]);
      if (i == PL_PIX_AGRI)
        {
          if (load_sprite(buf, &mplanetImg[i], gal) != 0)
            {
              snprintf(buf, sizeof(buf), "%s/Planets/%s", pixmapDir,
                       mplanetfiles[i - 1]);
              load_sprite(buf, &mplanetImg[i], gal);
            }
        }
      else
        missing += load_sprite(buf, &mplanetImg[i], gal);
    }
  if (missing)
    pixMissing |= NO_MAP_PIX;

  snprintf(buf, sizeof(buf), "%s/Misc/%s", pixmapDir, cloakfile);
  if (load_sprite(buf, &cloakImg, tac))
    pixMissing |= NO_CLK_PIX;

  pixMissing &= ~NO_HALOS;

  /* A terminal cell shows two colours, and the colour ship pictures
   * (grey hulls with red and blue details) turn to mush in them.  The
   * one bit ship bitmaps in team colours stay sharp, so they are the
   * default here; "shipPix: on" brings the pictures back. */
  if (!getdefault("shipPix") && !getdefault("indPix") &&
      !getdefault("fedPix") && !getdefault("romPix") &&
      !getdefault("kliPix") && !getdefault("oriPix"))
    pixFlags |= NO_IND_PIX | NO_FED_PIX | NO_ROM_PIX | NO_KLI_PIX |
      NO_ORI_PIX;
}

static void draw_view(struct term_sprite *s, int x, int y)
{
  if (!s->rgba || !s->target || s->view < 0 || s->view >= s->nviews)
    return;
  if (term_sprite_capture(s->target, x, y, s->width, s->height,
                          s->rgba + (size_t) s->view * s->height * s->width * 4,
                          s->width * 4))
    return;
  term_blend_rgba(s->target, x, y, s->width, s->height,
                  s->rgba + (size_t) s->view * s->height * s->width * 4,
                  s->width * 4);
}

int W_DrawSprite(void *sprite_v, int x, int y, int winside)
{
  struct term_sprite *s = (struct term_sprite *) sprite_v;
  const int view = SCALE * winside / 2;

  if (!s || !s->rgba || !s->target)
    return 0;
  if (x > view || x < -view || y > view || y < -view)
    return 0;
  draw_view(s, x - s->width / 2, y - s->height / 2);
  return s->width;
}

void W_DrawSpriteAbsolute(void *sprite_v, int x, int y)
{
  struct term_sprite *s = (struct term_sprite *) sprite_v;

  if (s)
    draw_view(s, x, y);
}

void W_ClearSpriteAbsolute(void *sprite_v, int x, int y)
{
  struct term_sprite *s = (struct term_sprite *) sprite_v;

  if (s && s->target)
    W_ClearArea((W_Window) s->target, x, y, s->width, s->height);
}

void *S_Ship(int playerno)
{
  struct term_sprite *s;
  struct player *this;

  if (playerno < 0 || playerno >= MAXPLAYER)
    return NULL;
  this = &players[playerno];
  if (this->p_status != PALIVE && this->p_status != PEXPLODE)
    return NULL;
  if ((this->p_flags & PFOBSERV) && !(this->p_flags & PFPLOCK))
    return NULL;
  if ((this->p_flags & PFOBSERV) && !(this->p_flags & PFCLOAK))
    return NULL;
  if (this->p_ship.s_type < 0 || this->p_ship.s_type >= NUM_TYPES)
    return NULL;

  s = &shipImg[remap[this->p_team]][this->p_ship.s_type];
  if (s->nviews < 1)
    return NULL;
  s->cloak = 0;
  s->view = ((this->p_dir + 128 / s->nviews) / (256 / s->nviews)) % s->nviews;

  if (this->p_status == PEXPLODE)
    {
      int i;

      if (pixFlags & NO_EXP_PIX)
        return NULL;
      if (this->p_ship.s_type == STARBASE)
        {
          i = this->p_explode * 5 / server_ups;
          s = &explosionImg[1];
        }
      else
        {
          i = this->p_explode * 10 / server_ups;
          s = &explosionImg[0];
        }
      if (i >= s->nviews)
        return NULL;
      s->view = i;
      this->p_explode++;
    }
  else if ((this->p_flags & PFCLOAK) || this->p_cloakphase > 0)
    {
      if (this->p_cloakphase == CLOAK_PHASES - 1)
        {
          if (this == me && !(pixFlags & NO_CLK_PIX))
            {
              s = &cloakImg;
              s->view = cloakImg.nviews - 1;
            }
          else
            return NULL;
        }
      else
        s->cloak = this->p_cloakphase;
    }

  if (!s->rgba || (pixFlags & reremap[remap[this->p_team]]))
    return NULL;
  return (void *) s;
}

static int known(struct planet *this)
{
  return (this->pl_info & me->p_team)
#ifdef RECORDGAME
    || playback
#endif
    ;
}

void *S_mPlanet(int planetno)
{
  struct term_sprite *s = NULL;
  struct planet *this = &planets[planetno];

  if ((pixFlags & NO_MAP_PIX) || showgalactic != 1)
    return NULL;
  if (known(this))
    {
      s = &mplanetImg[PL_PIX_IND + remap[this->pl_owner]];
      s->view = 0;
    }
  return (void *) s;
}

static void *planet_flag(int planetno, int want, int img)
{
  struct term_sprite *s = NULL;
  struct planet *this = &planets[planetno];

  if ((pixFlags & NO_MAP_PIX) || showgalactic != 1)
    return NULL;
  if (known(this) && want)
    {
      s = &mplanetImg[img];
      s->view = 0;
    }
  return (void *) s;
}

void *S_mArmy(int planetno)
{
  return planet_flag(planetno, planets[planetno].pl_armies > 0, PL_PIX_ARMY);
}

void *S_mRepair(int planetno)
{
  return planet_flag(planetno, planets[planetno].pl_flags & PLREPAIR,
                     PL_PIX_REPAIR);
}

void *S_mFuel(int planetno)
{
  return planet_flag(planetno, planets[planetno].pl_flags & PLFUEL,
                     PL_PIX_FUEL);
}

void *S_mOwner(int planetno)
{
  struct term_sprite *s = NULL;
  struct planet *this = &planets[planetno];

  if ((pixFlags & NO_MAP_PIX) || showgalactic != 0)
    return NULL;
  if (known(this))
    {
      s = &mplanetImg[PL_PIX_IND + remap[this->pl_owner]];
      s->view = 0;
    }
  return (void *) s;
}

void *S_Torp(int torpno)
{
  struct term_sprite *s;
  struct torp *this = &torps[torpno];
  int numdetframes, frame;

  if (this->t_status == TEXPLODE)
    {
      s = &torpImg[remap[players[this->t_owner].p_team]][1];
      this->t_fuse--;
      numdetframes = NUMDETFRAMES * server_ups / 5;
      frame = this->t_fuse * 5 / server_ups;
      if (this->t_fuse <= 0)
        {
          this->t_status = PTFREE;
          players[this->t_owner].p_ntorp--;
        }
      else if (this->t_fuse >= numdetframes)
        this->t_fuse = numdetframes - 1;
      else
        s->view = frame;
    }
  else
    {
      s = &torpImg[remap[players[this->t_owner].p_team]][0];
      if (s->nviews > 0)
        s->view = (s->view + 1) % s->nviews;
    }
  if (!s->rgba || (pixFlags & NO_WEP_PIX))
    return NULL;
  return (void *) s;
}

void *S_Plasma(int plasmatorpno)
{
  struct term_sprite *s;
  struct plasmatorp *this = &plasmatorps[plasmatorpno];
  int numdetframes, frame;

  if (this->pt_status == PTEXPLODE)
    {
      s = &plasmaImg[remap[players[this->pt_owner].p_team]][1];
      this->pt_fuse--;
      numdetframes = NUMDETFRAMES * server_ups / 5;
      frame = this->pt_fuse * 5 / server_ups;
      if (this->pt_fuse <= 0)
        {
          this->pt_status = PTFREE;
          players[this->pt_owner].p_nplasmatorp--;
        }
      else if (this->pt_fuse >= numdetframes)
        this->pt_fuse = numdetframes - 1;
      else
        s->view = frame;
    }
  else
    {
      s = &plasmaImg[remap[players[this->pt_owner].p_team]][0];
      if (s->nviews > 0)
        s->view = (s->view + 1) % s->nviews;
    }
  if (!s->rgba || (pixFlags & NO_WEP_PIX))
    return NULL;
  return (void *) s;
}

void *W_ReadImage(W_Window window, char *name)
{
  struct term_sprite *s;
  char path[2048];

  GetPixmapDir();
  snprintf(path, sizeof(path), "%s/%s", pixmapDir, name);
  s = calloc(1, sizeof(*s));
  if (!s)
    return NULL;
  if (load_sprite(path, s, (struct term_window *) window))
    {
      free(s);
      return NULL;
    }
  return (void *) s;
}

void W_DrawImage(int x, int y, void *sprite_v)
{
  W_DrawSpriteAbsolute(sprite_v, x, y);
}

void W_DropImage(void *sprite_v)
{
  struct term_sprite *s = (struct term_sprite *) sprite_v;

  if (!s)
    return;
  term_sprite_forget(s->rgba, (size_t) s->width * s->height * s->nviews * 4);
  free(s->rgba);
  free(s);
}

char *W_PixmapDir(void)
{
  GetPixmapDir();
  return pixmapDir;
}

void W_ImageInfo(void *sprite_v, int *width, int *height, int *nviews)
{
  struct term_sprite *s = (struct term_sprite *) sprite_v;

  *width = s ? s->width : 0;
  *height = s ? s->height : 0;
  *nviews = s ? s->nviews : 0;
}

void W_AdvanceImageView(void *sprite_v)
{
  struct term_sprite *s = (struct term_sprite *) sprite_v;

  if (!s || s->nviews < 1)
    return;
  s->view = (s->view + 1) % s->nviews;
}

void W_NextScreenShot(W_Window w, int x, int y)
{
  (void) w;
  (void) x;
  (void) y;
}

void W_DrawScreenShot(W_Window w, int x, int y)
{
  (void) w;
  (void) x;
  (void) y;
}

void *W_SetBackgroundImage(W_Window w, char *name)
{
  return W_ReadImage(w, name);
}

#endif /* HAVE_TERM */
