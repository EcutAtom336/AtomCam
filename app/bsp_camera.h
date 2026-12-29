#ifndef BSP_CAMERA_H
#define BSP_CAMERA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Embedded: RGB565 preview or compressed JPEG shutter; simulator: BGR24. No
 * row padding. size is the number of bytes in data. The caller owns data
 * after a successful capture and must release it with bsp_camera_free(),
 * including after stopping or deinitializing the camera. */
typedef struct {
    int width;
    int height;
    uint8_t * data;
    size_t size;
#ifdef ATOMCAM_EMBEDDED
    /* Valid only for the owned LCD preview, never a shutter JPEG. */
    uint32_t preview_request;
    unsigned sobel_x10;
#endif
} bsp_camera_frame_t;

/* Initialize the platform's default camera. Returns 0 or -1;
 * initializing an already initialized camera fails. */
int bsp_camera_init(void);
void bsp_camera_deinit(void);
bool bsp_camera_is_ready(void);
/* Actual negotiated dimensions, or 0 when not initialized. */
int bsp_camera_width(void);
int bsp_camera_height(void);

/* frame must be non-NULL and zero-initialized or previously freed. On success
 * it receives an owned frame; on failure it remains unchanged. Returns 0 or -1.
 * Capture starts streaming as needed. Calls must be serialized by the caller. */
int bsp_camera_capture(bsp_camera_frame_t * frame);
/* Release a captured frame and reset it to zero. NULL is allowed. */
void bsp_camera_free(bsp_camera_frame_t * frame);
/* Stop streaming; a subsequent capture starts it again. */
void bsp_camera_stop(void);

#ifdef ATOMCAM_EMBEDDED
/* Applied at the first strip of a future frame; does not restart capture. */
void atomcam_camera_set_preview(uint32_t request);
/* Normal frames are LCD-sized. Discard queued previews and request one
 * full-resolution JPEG. Preview continues while it is being saved. */
void atomcam_camera_request_fresh_frame(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
