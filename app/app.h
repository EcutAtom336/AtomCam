#ifndef APP_H
#define APP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* LVGL and the platform display/input must be initialized first. */
void app_init(int32_t width, int32_t height);
/* Same Home screen, without invoking any non-display BSP services. */
void app_init_lcd_only(int32_t width, int32_t height);
void app_deinit(void);

#ifdef __cplusplus
}
#endif
#endif
