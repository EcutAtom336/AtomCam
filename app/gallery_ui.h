#ifndef GALLERY_UI_H
#define GALLERY_UI_H

#ifdef __cplusplus
extern "C" {
#endif

#include <lvgl.h>

void gallery_ui_create(int32_t width, int32_t height);
void gallery_ui_destroy(void);
void gallery_ui_show(void);
void gallery_ui_hide(void);
bool gallery_ui_is_visible(void);
int gallery_ui_get_photo_count(void);
const char * gallery_ui_get_photo_path(int index);
void gallery_ui_navigate_up(void);
void gallery_ui_navigate_down(void);
void gallery_ui_navigate_left(void);
void gallery_ui_navigate_right(void);
void gallery_ui_activate(void);
void gallery_ui_refresh(void);
void gallery_ui_back(void);

#ifdef __cplusplus
}
#endif

#endif /*GALLERY_UI_H*/
