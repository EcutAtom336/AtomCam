#pragma once

#include <lvgl.h>

LV_FONT_DECLARE(atomcam_font_12)
LV_FONT_DECLARE(atomcam_font_14)
LV_FONT_DECLARE(atomcam_font_16)
LV_FONT_DECLARE(atomcam_font_18)
LV_FONT_DECLARE(atomcam_font_20)

#define APP_FONT_CAPTION (&atomcam_font_12)
#define APP_FONT_SMALL   (&atomcam_font_14)
#define APP_FONT_BODY    (&atomcam_font_16)
#define APP_FONT_TITLE   (&atomcam_font_18)
#define APP_FONT_HEADING (&atomcam_font_20)
#define APP_FONT_ICON    (&lv_font_montserrat_24)

/* Set the inherited font before creating any labels on a new screen. */
static inline lv_obj_t *app_screen_create(void)
{
    lv_obj_t *screen = lv_obj_create(NULL);
    if(screen) lv_obj_set_style_text_font(screen, APP_FONT_BODY, 0);
    return screen;
}
