#pragma once

#include "frame_buffer.h"

#define PHOTO_JPEG_MAX_BYTES (1280u * 1024u)
#define PHOTO_JPEG_PADDING 32u

/* Called under the storage lock. Release output with frame_buffer_display_free. */
frame_buffer_t *photo_jpeg_decode(frame_buffer_t *jpeg);
