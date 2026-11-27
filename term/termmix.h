/* termmix.h - the part of SDL_mixer that sound.c uses, for the terminal
 * backend: a small mixer playing through ALSA (term/av_sound.c), which is
 * loaded when sound starts, so the client still runs, silently, where
 * there is no ALSA.
 */

#ifndef _h_termmix
#define _h_termmix

#include <stdint.h>

typedef struct Mix_Chunk {
  int16_t *frames;              /* interleaved stereo at the device rate */
  unsigned long count;          /* frames */
} Mix_Chunk;

#define SDL_INIT_AUDIO 0x10
#define AUDIO_U8 0x0008
#define MIX_DEFAULT_FORMAT 0x8010

int SDL_Init(unsigned flags);
int SDL_InitSubSystem(unsigned flags);
void SDL_Quit(void);
const char *SDL_GetError(void);

int Mix_OpenAudio(int rate, unsigned format, int channels, int chunksize);
void Mix_CloseAudio(void);
int Mix_AllocateChannels(int n);
int Mix_Volume(int channel, int volume);
Mix_Chunk *Mix_LoadWAV(const char *path);
void Mix_FreeChunk(Mix_Chunk *chunk);
int Mix_PlayChannel(int channel, Mix_Chunk *chunk, int loops);
const char *Mix_GetError(void);

#endif /* _h_termmix */
