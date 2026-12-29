#define _POSIX_C_SOURCE 200809L
#include "app_config.h"
#include "bsp_storage.h"
#include "bsp_video.h"
#include "bsp_video_player.h"
#include <stdio.h>
#include <time.h>

app_config_t app_config = {.media_storage = MEDIA_STORAGE_INTERNAL};
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (0)

static int next_frame(bsp_video_player *player)
{
    bsp_video_player_frame frame;
    for (int i = 0; i < 300; ++i) {
        int rc = bsp_video_player_poll(player, &frame);
        if (rc == BSP_VIDEO_PLAYER_FRAME)
            return frame.width == 160 && frame.height == 120 && frame.stride == 480;
        if (rc != BSP_VIDEO_PLAYER_AGAIN) return 0;
        nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }
    return 0;
}

int main(void)
{
    static uint8_t pixels[320 * 240 * 3];
    bsp_camera_frame_t image = {320, 240, pixels, sizeof(pixels)};
    CHECK(bsp_storage_init() == 0);
    CHECK(bsp_video_start(320, 240) == 0);
    for (int i = 0; i < 30; ++i) {
        memset(pixels, 8 * i, sizeof(pixels));
        CHECK(bsp_video_write(&image) == 0);
        nanosleep(&(struct timespec){.tv_nsec = 40000000}, NULL);
    }
    CHECK(bsp_video_stop() == 0 && !bsp_video_is_recording());
    char path[1][BSP_STORAGE_PHOTO_PATH_SIZE];
    CHECK(bsp_storage_list_photos(path, 1) == 1 && bsp_storage_is_video(path[0]));
    bsp_video_player *player = bsp_video_player_open(path[0], 160, 120, 1);
    CHECK(player && next_frame(player));
    int paused;
    CHECK(!bsp_video_player_get_status(player, NULL, NULL, &paused) && paused);
    CHECK(!bsp_video_player_pause(player, 0) && next_frame(player));
    CHECK(!bsp_video_player_pause(player, 1));
    CHECK(!bsp_video_player_seek(player, -10) && next_frame(player));
    bsp_video_player_close(player);
    return 0;
}
