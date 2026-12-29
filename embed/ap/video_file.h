#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <modules/mp4lib.h>

/* One movie at a time. The worker owning the handle also closes it. */
#define VIDEO_SAMPLE_MS 64u /* 1024 samples at 16 kHz */
mp4_t *video_file_create(int preference, unsigned width, unsigned height);
mp4_t *video_file_open(const char *path);
bool video_file_close(mp4_t *mp4, bool publish);
