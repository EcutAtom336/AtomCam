#ifndef ATOMCAM_KEYPAD_H
#define ATOMCAM_KEYPAD_H

#include <lvgl.h>

/* Distinct from LV_KEY_ENTER for the diagnostics LVGL group. */
#define ATOMCAM_LV_KEY_SHUTTER 0x100u

/* Call from the AP UI task after lv_init() and display creation. */
lv_indev_t *atomcam_keypad_create(void);

/* After boot, dispatch debounced BSP transitions on the UI task. */
void atomcam_keypad_poll(void);

#endif
