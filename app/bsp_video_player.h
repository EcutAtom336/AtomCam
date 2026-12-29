#ifndef BSP_VIDEO_PLAYER_H
#define BSP_VIDEO_PLAYER_H

#include <stddef.h>
#include <stdint.h>

typedef struct bsp_video_player bsp_video_player;
typedef struct {
    /* BK7258 pins the LCD slot until poll returns a new frame or close.
     * Linux RGB24 is valid until the next poll, seek or close. */
#ifdef ATOMCAM_EMBEDDED
    const uint16_t *rgb565;
#else
    const uint8_t *rgb24;
#endif
    int width, height;
    size_t stride;
} bsp_video_player_frame;

enum { BSP_VIDEO_PLAYER_ERROR = -1, BSP_VIDEO_PLAYER_AGAIN = 0, BSP_VIDEO_PLAYER_FRAME = 1, BSP_VIDEO_PLAYER_EOF = 2 };

/* Opens paused and asynchronously; poll provides the first frame and reports
 * decoding errors. width and height select the output size. If audio != 0,
 * resume enables the board speaker (or headless ffplay on Linux). */
bsp_video_player *bsp_video_player_open(const char *path, int width, int height, int audio);
/* Never waits for a frame. Call regularly; Linux uses separate A/V clocks. */
int bsp_video_player_poll(bsp_video_player *player, bsp_video_player_frame *frame);
/* Pause/resume audio and video. Returns 0 on success. */
int bsp_video_player_pause(bsp_video_player *player, int paused);
/* Relative to elapsed playback time, clamped to zero. Position is approximate;
 * seeking beyond the end is permitted. */
int bsp_video_player_seek(bsp_video_player *player, double seconds);
/* Duration is negative when ffprobe cannot determine it. Position is an
 * approximate monotonic playback clock, clamped to the known duration. */
int bsp_video_player_get_status(bsp_video_player *player, double *duration, double *position, int *paused);
void bsp_video_player_close(bsp_video_player *player);
#endif
