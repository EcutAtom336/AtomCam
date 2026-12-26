#pragma once

#include "bsp_camera.h"
#include "frame_buffer.h"

#define PHOTO_JPEG_MAX_BYTES (1280u * 1024u)
#define PHOTO_JPEG_PADDING 32u

/* Called under the storage lock. Release encoded and decoded frames with
 * frame_buffer_encode_free and frame_buffer_display_free respectively. */
frame_buffer_t *photo_jpeg_encode(const bsp_camera_frame_t *frame);
frame_buffer_t *photo_jpeg_decode(frame_buffer_t *jpeg);

/* CPU0 camera worker only. YUV_BUF must be quiescent during run. */
bool photo_encoder_open(void);
void photo_encoder_close(void);
frame_buffer_t *photo_encoder_prepare(const uint8_t *src);
bool photo_encoder_run(const uint8_t *src, frame_buffer_t *out);
