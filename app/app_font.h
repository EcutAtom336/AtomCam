#pragma once

#include <lvgl.h>

LV_FONT_DECLARE(atomcam_font_12)
LV_FONT_DECLARE(atomcam_font_14)
LV_FONT_DECLARE(atomcam_font_16)
LV_FONT_DECLARE(atomcam_font_18)
LV_FONT_DECLARE(atomcam_font_20)

typedef enum { FONT_CAPTION, FONT_SMALL, FONT_BODY, FONT_TITLE, FONT_HEADING } app_font_role_t;
bool app_font_init(void);
void app_font_deinit(void);
const lv_font_t *app_font_get(app_font_role_t role);

#define APP_FONT_CAPTION app_font_get(FONT_CAPTION)
#define APP_FONT_SMALL   app_font_get(FONT_SMALL)
#define APP_FONT_BODY    app_font_get(FONT_BODY)
#define APP_FONT_TITLE   app_font_get(FONT_TITLE)
#define APP_FONT_HEADING app_font_get(FONT_HEADING)
#define APP_FONT_ICON    (&lv_font_montserrat_24)

/* Set the inherited font before creating any labels on a new screen. */
static inline lv_obj_t *app_screen_create(void)
{
    lv_obj_t *screen = lv_obj_create(NULL);
    if(screen) lv_obj_set_style_text_font(screen, APP_FONT_BODY, 0);
    return screen;
}
