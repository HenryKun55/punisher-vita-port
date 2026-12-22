/* Host-side audio streams mixed by the DirectSound mixer (shim/src/dsound.c):
 * the movie player (bink.c) pushes decoded PCM from its worker thread, the SDL
 * audio callback pulls it, resampled to the output rate, at the stream's gain.
 * One writer and one reader per stream (lock-free ring). */
#ifndef PUN_MOVIE_AUDIO_H
#define PUN_MOVIE_AUDIO_H

#include <stdint.h>

typedef struct AudioStream AudioStream;

/* Interleaved stereo float at `rate` Hz; `seconds` of ring. NULL when there is no
 * audio device. Opens the device if the game has not created DirectSound yet. */
AudioStream *audio_stream_open(int rate, float seconds);
/* Every sound (the game's and the movies') stopped (1) or going on (0). */
void audio_pause(int pause);
/* Copies up to `frames` stereo frames; returns how many fit (never blocks). */
int audio_stream_write(AudioStream *s, const float *stereo, int frames);
/* Frames written and not yet played. */
int audio_stream_queued(AudioStream *s);
/* Frames played so far, at the stream's rate, interpolated between two audio
 * callbacks by the time since the last one (a smooth clock). */
double audio_stream_clock(AudioStream *s);
void audio_stream_set_gain(AudioStream *s, float gain);
/* Paused streams keep their data and their clock. */
void audio_stream_pause(AudioStream *s, int paused);
void audio_stream_close(AudioStream *s);

#endif
