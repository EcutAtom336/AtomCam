#ifndef GALLERY_MEDIA_H
#define GALLERY_MEDIA_H

#include <lvgl.h>
#include "bsp_storage.h"

typedef char gallery_media_path_t[BSP_STORAGE_PHOTO_PATH_SIZE];

typedef enum {
    GALLERY_MEDIA_LIST,
    GALLERY_MEDIA_THUMBNAIL,
    GALLERY_MEDIA_PHOTO,
    GALLERY_MEDIA_DELETE,
} gallery_media_op_t;

typedef struct {
    int status; /* list count, 0 for other successes, -1 on error */
    void * data; /* owned path table for LIST, lv_image_dsc_t for images */
} gallery_media_result_t;

/* Embedded only, called from the LVGL task. One storage job at a time;
 * return 1 for accepted, 0 for busy/retry, -1 for startup or argument error. */
int gallery_media_start(gallery_media_op_t op, const char * path, int width, int height);
bool gallery_media_poll(gallery_media_op_t op, gallery_media_result_t * result);
/* Discard the result. In-flight filesystem operations are not interrupted. */
void gallery_media_cancel(gallery_media_op_t op);
void gallery_media_free_paths(gallery_media_path_t * paths);
/* Unset the LVGL image source (or delete the widget) before calling. */
void gallery_media_free_image(lv_image_dsc_t * image);

#endif
