#include "bsp_photo.h"

#include "photo_saver.h"
#include "simulator_disk.h"
#include <limits.h>

static bsp_photo_cb_t photo_callback;
static void * photo_user_data;

static void photo_callback_bridge(photo_save_event_t * event, void * user_data)
{
    (void)user_data;
    if(photo_callback) {
        bsp_photo_event_t bsp_event = {
            .filename = event->filename,
            .success = event->success
        };
        photo_callback(&bsp_event, photo_user_data);
    }
}

int bsp_photo_init(void)
{
    return photo_saver_init(SIM_INTERNAL_DISK "/photo/");
}

void bsp_photo_deinit(void)
{
    photo_saver_deinit();
    photo_callback = NULL;
    photo_user_data = NULL;
}

void bsp_photo_set_callback(bsp_photo_cb_t cb, void * user_data)
{
    photo_callback = cb;
    photo_user_data = user_data;
    photo_saver_set_callback(cb ? photo_callback_bridge : NULL, NULL);
}

int bsp_photo_save(const bsp_camera_frame_t * frame)
{
    if(!frame || !frame->data || frame->width <= 0 || frame->height <= 0) return -1;
    size_t width = (size_t)frame->width;
    size_t height = (size_t)frame->height;
    if(width > INT_MAX / 3 || width > SIZE_MAX / 3 || height > SIZE_MAX / (width * 3) ||
       frame->size < width * 3 * height) return -1;

    camera_frame_t linux_frame = {
        .width = frame->width,
        .height = frame->height,
        .data = frame->data,
        .size = frame->size
    };
    return photo_save_frame(&linux_frame);
}
