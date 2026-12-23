#ifndef BSP_AUDIO_H
#define BSP_AUDIO_H

#include <stdbool.h>
#include <stddef.h>

#define BSP_AUDIO_PATH_SIZE 256
#define BSP_AUDIO_MAX_TRACKS 256

/* Returns the number copied (sorted bytewise), or -1 with errno set.
 * A missing ./music directory is empty. At most MAX_TRACKS fitting regular
 * files are considered; capacity may further truncate the sorted result. */
int bsp_audio_list(char paths[][BSP_AUDIO_PATH_SIZE], size_t capacity);
/* Volume is 0..100. A successful start only confirms ffplay was launched,
 * not that it could decode or play the file. */
int bsp_audio_play(const char *path, int volume);
void bsp_audio_stop(void);
/* Pause and volume require a live player. Return 0 on success, -1 on error. */
int bsp_audio_pause(bool paused);
int bsp_audio_set_volume(int volume);
/* Relative seek in seconds; clamps to zero and, when known, duration. Restarting
 * the player preserves pause and volume. Requires a live player; on restart
 * failure playback stops. Returns 0 or -1 with errno set. */
int bsp_audio_seek(int seconds);
/* True for a live player (including paused), with estimated monotonic position
 * and duration in seconds. Duration is 0 while unknown or probing failed.
 * Both outputs are required and unchanged on failure (EINVAL or ESRCH). The
 * singleton must be called from one thread; poll to reap completed children.
 * Stop, track replacement and normal process exit cancel/reap the probe. */
bool bsp_audio_get_progress(double *position, double *duration);
/* True also while paused. Poll periodically to reap naturally exited children. */
bool bsp_audio_is_playing(void);

#endif
