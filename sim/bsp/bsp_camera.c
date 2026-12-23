#include "bsp_camera.h"

#include <stdlib.h>

#include "camera.h"

int bsp_camera_init(void)
{
    const char * device = getenv("BSP_CAMERA_DEVICE");
    if(!device || !*device) device = "/dev/video0";
    return camera_init(device, 0, 0);
}

void bsp_camera_deinit(void)
{
    camera_deinit();
}

bool bsp_camera_is_ready(void)
{
    return camera_is_ready();
}

int bsp_camera_width(void)
{
    return camera_is_ready() ? camera_get_width() : 0;
}

int bsp_camera_height(void)
{
    return camera_is_ready() ? camera_get_height() : 0;
}

int bsp_camera_capture(bsp_camera_frame_t * frame)
{
    camera_frame_t captured = {0};
    if(!frame || frame->data) return -1;
    if(camera_capture_frame(&captured) != 0) {
        camera_free_frame(&captured);
        return -1;
    }
    frame->width = captured.width;
    frame->height = captured.height;
    frame->data = captured.data;
    frame->size = captured.size;
    return 0;
}

void bsp_camera_free(bsp_camera_frame_t * frame)
{
    if(frame) {
        camera_frame_t captured = {frame->width, frame->height, frame->data, frame->size};
        camera_free_frame(&captured);
        *frame = (bsp_camera_frame_t){0};
    }
}

void bsp_camera_stop(void)
{
    camera_stop();
}
