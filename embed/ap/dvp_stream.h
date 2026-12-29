#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <os/os.h>
#include "app_config.h"
#include "camera_focus.h"

#define DVP_VIEW_W FOCUS_WIDTH
#define DVP_VIEW_H FOCUS_HEIGHT

typedef struct {
    const uint8_t *jpeg;
    uint32_t size, sequence;
    uint32_t preview_request;
    const uint32_t *samples; /* NULL if the strip sequence was incomplete. */
} dvp_frame_t;

/* Under recording pressure sample only one preview in three. JPEG capture
 * and the shutter continue at sensor rate. Safe from the recording task. */
void dvp_stream_limit_preview(bool limit);

/* CPU0 camera worker only, except the atomic sequence snapshot. A successful
 * acquire pins both buffers until release; neither pointer may escape. */
bool dvp_stream_open(beken_semaphore_t *wake, jpeg_quality_t quality);
void dvp_stream_close(void);
void dvp_stream_log(void);
int dvp_stream_acquire(dvp_frame_t *frame);
void dvp_stream_release(void);
uint32_t dvp_stream_sequence(void);
