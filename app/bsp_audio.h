#ifndef BSP_AUDIO_H
#define BSP_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>

#define BSP_AUDIO_PATH_SIZE 256
#define BSP_AUDIO_MAX_TRACKS 256

static inline bool bsp_audio_supported(const char *name)
{
    const char *ext = strrchr(name, '.');
    return ext && (!strcasecmp(ext, ".mp3") || !strcasecmp(ext, ".ogg") ||
                   !strcasecmp(ext, ".wav") || !strcasecmp(ext, ".flac"));
}

/* Returns the number copied (sorted bytewise), or -1 on error.
 * A missing music/ directory is empty. At most MAX_TRACKS fitting regular
 * files are considered and at most capacity paths are returned. */
int bsp_audio_list(char paths[][BSP_AUDIO_PATH_SIZE], size_t capacity);
/* Volume is 0..100. A successful start does not guarantee decoding succeeds. */
int bsp_audio_play(const char *path, int volume);
void bsp_audio_stop(void);
/* Pause and volume require a live player. Return 0 on success, -1 on error. */
int bsp_audio_pause(bool paused);
int bsp_audio_set_volume(int volume);
/* Request a relative seek in seconds. Requires a live player and decoder
 * support. Returns 0 when accepted, -1 on error. */
int bsp_audio_seek(int seconds);
/* True for a live player (including paused), with position and duration in
 * seconds. Duration is 0 when unknown. Both outputs are required and unchanged
 * on failure. Call this singleton from one UI thread. */
bool bsp_audio_get_progress(double *position, double *duration);
/* True also while paused. Poll periodically to reap naturally exited children. */
bool bsp_audio_is_playing(void);

#endif
