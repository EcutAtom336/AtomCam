#ifndef PHOTO_VIEWER_UI_H
#define PHOTO_VIEWER_UI_H

#ifdef __cplusplus
extern "C" {
#endif

#include <lvgl.h>

typedef void (*photo_viewer_ui_close_cb_t)(bool deleted, void * user_data);

void photo_viewer_ui_create(int32_t width, int32_t height, lv_obj_t * parent);
void photo_viewer_ui_destroy(void);
bool photo_viewer_ui_is_active(void);
bool photo_viewer_ui_dialog_is_active(void);
void photo_viewer_ui_set_close_callback(photo_viewer_ui_close_cb_t cb, void * user_data);
void photo_viewer_ui_show(const char * filepath, int index, int total);
void photo_viewer_ui_hide(void);
void photo_viewer_ui_activate(void);
void photo_viewer_ui_back(void);
void photo_viewer_ui_navigate_left(void);
void photo_viewer_ui_navigate_right(void);

#ifdef __cplusplus
}
#endif

#endif /*PHOTO_VIEWER_UI_H*/
