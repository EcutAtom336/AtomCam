/**
 * @file hw_keys.h
 *
 * Hardware keys abstraction layer
 *
 * Provides portable key definitions that map to physical buttons
 * Can be used across different platforms (SDL simulator, actual hardware)
 *
 * Copyright (c) 2025
 */

#ifndef HW_KEYS_H
#define HW_KEYS_H

#ifdef __cplusplus
extern "C" {
#endif

/*********************
 *      INCLUDES
 *********************/
#include <lvgl.h>

/*********************
 *      DEFINES
 *********************/

#define HW_KEY_SHUTTER  0x20

/**********************
 *      TYPEDEFS
 **********************/

typedef enum {
    HW_KEY_ID_UP,
    HW_KEY_ID_DOWN,
    HW_KEY_ID_LEFT,
    HW_KEY_ID_RIGHT,
    HW_KEY_ID_SHUTTER,
    HW_KEY_ID_ENTER,
    HW_KEY_ID_COUNT
} hw_key_id_t;

typedef void (*hw_key_cb_t)(hw_key_id_t key, bool pressed, void * user_data);

/**********************
 * GLOBAL PROTOTYPES
 **********************/

/**
 * Initialize hardware keys
 * @return 0 on success, -1 on error
 */
int hw_keys_init(void);

/**
 * Deinitialize hardware keys
 */
void hw_keys_deinit(void);

/**
 * Register a callback for key events
 * @param cb the callback function
 * @param user_data user data passed to callback
 */
void hw_keys_set_callback(hw_key_cb_t cb, void * user_data);

/**
 * Simulate a key press (used by input backends)
 * @param key the hardware key ID
 * @param pressed true if pressed, false if released
 */
void hw_keys_send_event(hw_key_id_t key, bool pressed);

/**
 * Convert hardware key ID to LVGL key code
 * @param key the hardware key ID
 * @return LVGL key code
 */
uint32_t hw_key_to_lv_key(hw_key_id_t key);

#ifdef __cplusplus
}
#endif

#endif /*HW_KEYS_H*/
