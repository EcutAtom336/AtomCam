#ifndef ATOMCAM_KEYPAD_H
#define ATOMCAM_KEYPAD_H

#include <lvgl.h>

/* Distinct from LV_KEY_ENTER for the diagnostics LVGL group. */
#define ATOMCAM_LV_KEY_SHUTTER 0x100u

/* Call from the AP UI task after lv_init() and display creation. */
lv_indev_t *atomcam_keypad_create(void);

/* True on press, hold and release. A wake-only press and its matching
 * release are never dispatched to the application. */
bool atomcam_keypad_poll(bool wake_only);

#endif
