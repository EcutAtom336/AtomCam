#ifndef STATUS_BAR_INCLUDE_GUARD
#define STATUS_BAR_INCLUDE_GUARD

#ifdef __cplusplus
extern "C" {
#endif

#include <lvgl.h>

void status_bar_set_display_only(bool enabled);
void status_bar_create(lv_obj_t * parent, int32_t width);
void status_bar_destroy(void);
void status_bar_set_visible(bool visible);
bool status_bar_is_visible(void);
void status_bar_set_title(const char * title);
void status_bar_update(void);

#define STATUS_BAR_H 24

#ifdef __cplusplus
}
#endif

#endif /*STATUS_BAR_INCLUDE_GUARD*/
