#ifndef MAIN_UI_H
#define MAIN_UI_H

#ifdef __cplusplus
extern "C" {
#endif

#include <lvgl.h>

typedef enum {
    MAIN_UI_FEATURE_CAMERA,
    MAIN_UI_FEATURE_GALLERY,
    MAIN_UI_FEATURE_SETTINGS,
    MAIN_UI_FEATURE_PLAYER,
    MAIN_UI_FEATURE_FILES,
} main_ui_feature_t;

typedef void (*main_ui_cb_t)(main_ui_feature_t feature, void * user_data);

/* Custom LVGL key; distinct from Enter and Escape. */
#define ATOMCAM_LV_KEY_SHUTTER 0x100u

void main_ui_create(int32_t width, int32_t height, bool lcd_only);
void main_ui_destroy(void);
void main_ui_show(void);
void main_ui_hide(void);
bool main_ui_is_visible(void);
void main_ui_set_callback(main_ui_cb_t cb, void * user_data);
bool main_ui_bind_keypad(lv_indev_t * keypad);
void main_ui_navigate_up(void);
void main_ui_navigate_down(void);
void main_ui_navigate_left(void);
void main_ui_navigate_right(void);
void main_ui_activate(void);
void main_ui_update_status_bar(void);

#ifdef __cplusplus
}
#endif

#endif
