/* termmix.c - a small mixer for the terminal backend's sound.
 *
 * sound.c plays COW's sounds through SDL_mixer.  The terminal client has
 * no SDL, so this gives it the few calls it uses: WAV files are loaded and
 * resampled to the device rate, up to MAX_CHANNELS play at once, and a
 * thread mixes them a few milliseconds ahead into ALSA (av_sound.c).
 * Nothing here can stop the game: without a device, every call succeeds
 * quietly and nothing is heard.
 */

#include "config.h"

#ifdef TERM_SOUND

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "termmix.h"
#include "av_clock.h"
#include "av_sound.h"

#define RATE 44100
#define MAX_CHANNELS 16
#define LEAD_S 0.06             /* how far ahead the mix runs */
#define STEP_S 0.01

static char error[160] = "";

static struct {
  const Mix_Chunk *chunk;
  unsigned long pos;
} chan[MAX_CHANNELS];
static int nchan = 8;
static int volume = 128;        /* 0 to 128, as SDL_mixer's */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t thread;
static int running;

int SDL_Init(unsigned flags)
{
  (void) flags;
  return 0;
}

int SDL_InitSubSystem(unsigned flags)
{
  (void) flags;
  return 0;
}

void SDL_Quit(void)
{
  Mix_CloseAudio();
}

const char *SDL_GetError(void)
{
  return error;
}

const char *Mix_GetError(void)
{
  return error;
}

static void *mixer(void *arg)
{
  int16_t buf[2 * 2048];
  double start = av_now(), written = 0;

  (void) arg;
  while (running)
    {
      double due = (av_now() - start + LEAD_S) * RATE - written;
      long n = (long) due;

      if (n > 2048)
        n = 2048;
      if (n > 0)
        {
          int32_t acc[2 * 2048];

          memset(acc, 0, (size_t) n * 2 * sizeof(int32_t));
          pthread_mutex_lock(&lock);
          for (int c = 0; c < nchan; c++)
            {
              const Mix_Chunk *k = chan[c].chunk;

              if (!k)
                continue;
              for (long i = 0; i < n && chan[c].pos < k->count; i++)
                {
                  acc[2 * i] += k->frames[2 * chan[c].pos];
                  acc[2 * i + 1] += k->frames[2 * chan[c].pos + 1];
                  chan[c].pos++;
                }
              if (chan[c].pos >= k->count)
                chan[c].chunk = NULL;
            }
          for (long i = 0; i < 2 * n; i++)
            {
              long v = (long) acc[i] * volume / 128;

              if (v > 32767)
                v = 32767;
              if (v < -32768)
                v = -32768;
              buf[i] = (int16_t) v;
            }
          pthread_mutex_unlock(&lock);
          av_sound_write(buf, (size_t) n);
          written += n;
        }
      {
        struct timespec ts = { 0, (long) (STEP_S * 1e9) };

        nanosleep(&ts, NULL);
      }
    }
  return NULL;
}

int Mix_OpenAudio(int rate, unsigned format, int channels, int chunksize)
{
  (void) rate;
  (void) format;
  (void) channels;
  (void) chunksize;
  if (running)
    return 0;
  if (av_sound_open(RATE, error, sizeof(error)) < 0)
    {
      fprintf(stderr, "termmix: %s\n", error);
      return -1;
    }
  fprintf(stderr, "termmix: playing on %s\n", av_sound_device());
  running = 1;
  if (pthread_create(&thread, NULL, mixer, NULL) != 0)
    {
      running = 0;
      av_sound_close();
      snprintf(error, sizeof(error), "no mixer thread");
      return -1;
    }
  return 0;
}

void Mix_CloseAudio(void)
{
  if (!running)
    return;
  running = 0;
  pthread_join(thread, NULL);
  av_sound_close();
}

int Mix_AllocateChannels(int n)
{
  pthread_mutex_lock(&lock);
  nchan = n < 1 ? 1 : n > MAX_CHANNELS ? MAX_CHANNELS : n;
  pthread_mutex_unlock(&lock);
  return nchan;
}

int Mix_Volume(int channel, int v)
{
  (void) channel;
  if (v >= 0)
    volume = v > 128 ? 128 : v;
  return volume;
}

static unsigned le16(const unsigned char *p)
{
  return p[0] | (p[1] << 8);
}

static unsigned long le32(const unsigned char *p)
{
  return p[0] | (p[1] << 8) | ((unsigned long) p[2] << 16) |
    ((unsigned long) p[3] << 24);
}

/* PCM WAV, 8 or 16 bit, mono or stereo, any rate; NULL otherwise. */
Mix_Chunk *Mix_LoadWAV(const char *path)
{
  FILE *f = fopen(path, "rb");
  unsigned char *d = NULL;
  long size;
  unsigned long pos = 12, data_len = 0, rate = 0, in_frames, out;
  const unsigned char *data = NULL;
  unsigned fmt = 0, ch = 0, bits = 0;
  Mix_Chunk *k = NULL;

  if (!f)
    {
      snprintf(error, sizeof(error), "%s: cannot open", path);
      return NULL;
    }
  if (fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) > 44 &&
      size < 16L * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0 &&
      (d = malloc((size_t) size)) && fread(d, 1, (size_t) size, f) ==
      (size_t) size && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WAVE", 4))
    {
      while (pos + 8 <= (unsigned long) size)
        {
          unsigned long len = le32(d + pos + 4);

          if (len > (unsigned long) size - pos - 8)
            break;
          if (!memcmp(d + pos, "fmt ", 4) && len >= 16)
            {
              fmt = le16(d + pos + 8);
              ch = le16(d + pos + 10);
              rate = le32(d + pos + 12);
              bits = le16(d + pos + 22);
            }
          else if (!memcmp(d + pos, "data", 4))
            {
              data = d + pos + 8;
              data_len = len;
            }
          pos += 8 + len + (len & 1);
        }
    }
  fclose(f);
  if (!data || fmt != 1 || (ch != 1 && ch != 2) || (bits != 8 && bits != 16)
      || rate < 4000 || rate > 192000)
    {
      snprintf(error, sizeof(error), "%s: not a PCM WAV file", path);
      free(d);
      return NULL;
    }
  in_frames = data_len / (ch * bits / 8);
  out = (unsigned long) ((double) in_frames * RATE / rate);
  k = calloc(1, sizeof(*k));
  if (k && out > 0)
    k->frames = malloc(out * 2 * sizeof(int16_t));
  if (!k || !k->frames)
    {
      free(k);
      free(d);
      snprintf(error, sizeof(error), "out of memory");
      return NULL;
    }
  for (unsigned long i = 0; i < out; i++)
    {
      double t = (double) i * rate / RATE;
      unsigned long a = (unsigned long) t, b = a + 1 < in_frames ? a + 1 : a;
      double w = t - a;

      for (unsigned c = 0; c < 2; c++)
        {
          unsigned src = ch == 2 ? c : 0;
          double va, vb;

          if (bits == 16)
            {
              va = (int16_t) le16(data + (a * ch + src) * 2);
              vb = (int16_t) le16(data + (b * ch + src) * 2);
            }
          else
            {
              va = ((int) data[a * ch + src] - 128) * 256;
              vb = ((int) data[b * ch + src] - 128) * 256;
            }
          k->frames[2 * i + c] = (int16_t) (va + (vb - va) * w);
        }
    }
  k->count = out;
  free(d);
  return k;
}

void Mix_FreeChunk(Mix_Chunk *k)
{
  if (!k)
    return;
  pthread_mutex_lock(&lock);
  for (int c = 0; c < MAX_CHANNELS; c++)
    if (chan[c].chunk == k)
      chan[c].chunk = NULL;
  pthread_mutex_unlock(&lock);
  free(k->frames);
  free(k);
}

/* A free channel, or the one nearest its end. */
int Mix_PlayChannel(int channel, Mix_Chunk *k, int loops)
{
  int best = 0;

  (void) channel;
  (void) loops;
  if (!k || !running)
    return 0;
  pthread_mutex_lock(&lock);
  for (int c = 0; c < nchan; c++)
    {
      if (!chan[c].chunk)
        {
          best = c;
          break;
        }
      if (chan[c].chunk->count - chan[c].pos <
          chan[best].chunk->count - chan[best].pos)
        best = c;
    }
  chan[best].chunk = k;
  chan[best].pos = 0;
  pthread_mutex_unlock(&lock);
  return best;
}

#endif /* TERM_SOUND */
