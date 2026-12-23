#ifndef SETTINGS_UI_H
#define SETTINGS_UI_H

#ifdef __cplusplus
extern "C" {
#endif

#include <lvgl.h>

void settings_ui_create(int32_t width, int32_t height);
void settings_ui_destroy(void);
void settings_ui_show(void);
void settings_ui_hide(void);
bool settings_ui_is_visible(void);
void settings_ui_navigate_up(void);
void settings_ui_navigate_down(void);
void settings_ui_navigate_left(void);
void settings_ui_navigate_right(void);
void settings_ui_activate(void);

#ifdef __cplusplus
}
#endif

#endif /*SETTINGS_UI_H*/
