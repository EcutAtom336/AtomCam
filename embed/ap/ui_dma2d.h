#pragma once
#include "src/misc/lv_types.h"

void atomcam_ui_dma2d_init(void *pixels, uint16_t width, uint16_t height);

/* Called by LVGL after clipping, in place of its row-by-row lv_memcpy.
 * LV_RESULT_INVALID runs that original loop for this same draw task. */
#define LV_DRAW_SW_RGB565_BLEND_NORMAL_TO_RGB565 atomcam_ui_dma2d_blit
lv_result_t atomcam_ui_dma2d_blit(const lv_draw_sw_blend_image_dsc_t *dsc);
