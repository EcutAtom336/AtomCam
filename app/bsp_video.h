#ifndef BSP_VIDEO_H
#define BSP_VIDEO_H

#include "bsp_camera.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Calls must be serialized. 0 means success, -1 means failure (errno is set).
 * A worker samples the latest packed BGR24 frame at 30 fps, repeating it as
 * needed; before the first frame it supplies black. write copies the frame and
 * replaces any older one. start only confirms process execution: ALSA/encoder
 * initialization is asynchronous. Poll is_recording and always call stop to
 * reap the child, including after an asynchronous failure. is_recording true
 * means the process is alive, not that input devices are confirmed ready.
 * stop waits up to about two seconds for finalization, then kills the encoder
 * and returns -1, deleting unsuccessful output. Calls may block briefly. */
int bsp_video_start(int width, int height);
int bsp_video_write(const bsp_camera_frame_t *frame);
int bsp_video_stop(void);
bool bsp_video_is_recording(void);

#ifdef __cplusplus
}
#endif
#endif
