#ifndef ATOMCAM_PHOTO_JOB_H
#define ATOMCAM_PHOTO_JOB_H

#include "bsp_camera.h"

/* UI task: best-effort background ID reservation on camera entry. */
void atomcam_photo_prepare(void);
/* Called only on the UI task. A successful submit transfers frame ownership. */
bool atomcam_photo_submit(bsp_camera_frame_t *frame);
/* Returns 0 while saving, 1 on success, -1 on failure. Consume once per submit. */
int atomcam_photo_poll(void);
/* Non-consuming idle check for automatic sleep. */
bool atomcam_photo_busy(void);
/* For app teardown only; wait until an outstanding save has released its frame. */
void atomcam_photo_drain(void);

/* Device backends. Preferences are captured on the UI task. */
void atomcam_photo_prepare_on(int preference);
int atomcam_photo_save_on(const bsp_camera_frame_t *frame, int preference);

#endif
