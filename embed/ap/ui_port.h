#ifndef ATOMCAM_UI_PORT_H
#define ATOMCAM_UI_PORT_H

#include <common/bk_err.h>
#include <lvgl.h>

bk_err_t atomcam_ui_start(void);

/* Allocate a PSRAM RGB565 preview buffer; release with lv_draw_buf_destroy. */
lv_draw_buf_t *atomcam_ui_create_preview(uint32_t width, uint32_t height);

#endif
