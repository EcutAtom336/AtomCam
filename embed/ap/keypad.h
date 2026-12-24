#ifndef ATOMCAM_KEYPAD_H
#define ATOMCAM_KEYPAD_H

#include <lvgl.h>

/* Call from the AP UI task after lv_init() and display creation. */
lv_indev_t *atomcam_keypad_create(void);

#endif
