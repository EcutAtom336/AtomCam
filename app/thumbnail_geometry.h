#ifndef THUMBNAIL_GEOMETRY_H
#define THUMBNAIL_GEOMETRY_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int x, y, width, height;
} thumbnail_crop_t;

/* Center-crop the source to the target aspect ratio before scaling to fill. */
static inline bool thumbnail_center_crop(int source_w, int source_h, int target_w, int target_h,
                                         thumbnail_crop_t * crop)
{
    if(!crop || source_w <= 0 || source_h <= 0 || target_w <= 0 || target_h <= 0) return false;
    crop->width = source_w;
    crop->height = source_h;
    if((int64_t)source_w * target_h > (int64_t)source_h * target_w) {
        crop->width = (int)((int64_t)source_h * target_w / target_h);
        if(crop->width < 1) crop->width = 1;
    }
    else {
        crop->height = (int)((int64_t)source_w * target_h / target_w);
        if(crop->height < 1) crop->height = 1;
    }
    crop->x = (source_w - crop->width) / 2;
    crop->y = (source_h - crop->height) / 2;
    return true;
}
#endif
