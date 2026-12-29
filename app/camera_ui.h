#ifndef CAMERA_UI_H
#define CAMERA_UI_H

#ifdef __cplusplus
extern "C" {
#endif

#include <lvgl.h>
#include "camera_focus.h"

typedef struct {
    const char * icon_on;
    const char * icon_off;
    const char * label;
    int is_switch;                    /* 1 = toggle on/off, 0 = sequence value */
    int value;                        /* current value (0/1 for switch, or sequence index) */
    const int * values;               /* for non-switch: sequence of values */
    int value_count;                  /* length of sequence */
} camera_func_desc_t;

typedef void (*camera_ui_btn_cb_t)(void * user_data);

/* Callbacks from camera UI to application */
typedef void (*camera_func_toggle_cb_t)(int func_idx, int on, void * user_data);
typedef void (*camera_func_value_cb_t)(int func_idx, int value, void * user_data);

void camera_ui_create(int32_t width, int32_t height);
void camera_ui_destroy(void);
void camera_ui_show(void);
lv_obj_t * camera_ui_get_viewfinder(void);
void camera_ui_show_status(const char * sym, lv_color_t color);
void camera_ui_set_focus(focus_view_t view);
void camera_ui_focus_sample(unsigned sobel_x10);
/* Video mode shows the elapsed time; recording controls the blinking dot. */
void camera_ui_set_video_mode(bool video);
void camera_ui_set_recording(bool recording, uint32_t elapsed_ms);

/* Navigation: left/right switch camera functions, up/down adjust current function */
void camera_ui_navigate_up(void);
void camera_ui_navigate_down(void);
void camera_ui_navigate_left(void);
void camera_ui_navigate_right(void);
void camera_ui_activate_focused(void);
void camera_ui_clear_focus(void);

void camera_ui_set_button_callback(camera_ui_btn_cb_t cb, void * user_data);

void camera_ui_set_func_toggle_callback(camera_func_toggle_cb_t cb, void * user_data);
void camera_ui_set_func_value_callback(camera_func_value_cb_t cb, void * user_data);

const camera_func_desc_t * camera_ui_get_funcs(int * count);

#ifdef __cplusplus
}
#endif

#endif /*CAMERA_UI_H*/
