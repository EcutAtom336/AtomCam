#ifndef BSP_PHOTO_H
#define BSP_PHOTO_H

#include <stdbool.h>
#include "bsp_camera.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char * filename;
    bool success;
} bsp_photo_event_t;

typedef void (*bsp_photo_cb_t)(const bsp_photo_event_t * event, void * user_data);

/* Initialize the platform's photo storage. Returns 0 or -1. */
int bsp_photo_init(void);
void bsp_photo_deinit(void);

/* The event and filename are valid only for the duration of the callback.
 * Successful saves invoke it synchronously; failures are reported by the
 * return value and do not necessarily invoke a callback. Pass NULL to unregister.
 * Calls must be serialized by the caller. */
void bsp_photo_set_callback(bsp_photo_cb_t cb, void * user_data);

/* Save a native camera frame with an automatically generated filename.
 * The frame and its data must remain valid until this call returns.
 * Returns 0 on success or -1 on error. */
int bsp_photo_save(const bsp_camera_frame_t * frame);

#ifdef __cplusplus
}
#endif
#endif /* BSP_PHOTO_H */
