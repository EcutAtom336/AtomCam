/**
 * @file hw_keys.c
 *
 * Hardware keys implementation
 */

/*********************
 *      INCLUDES
 *********************/
#include "hw_keys.h"

/*********************
 *      DEFINES
 *********************/

/**********************
 *      TYPEDEFS
 **********************/
typedef struct {
    hw_key_cb_t callback;
    void * user_data;
    bool initialized;
} hw_keys_t;

/**********************
 *  STATIC PROTOTYPES
 **********************/

/**********************
 *  STATIC VARIABLES
 **********************/
static hw_keys_t hw_keys;

/**********************
 *      MACROS
 **********************/

/**********************
 *   GLOBAL FUNCTIONS
 **********************/

int hw_keys_init(void)
{
    if(hw_keys.initialized) {
        return 0;
    }

    hw_keys.callback = NULL;
    hw_keys.user_data = NULL;
    hw_keys.initialized = true;

    return 0;
}

void hw_keys_deinit(void)
{
    hw_keys.initialized = false;
}

void hw_keys_set_callback(hw_key_cb_t cb, void * user_data)
{
    hw_keys.callback = cb;
    hw_keys.user_data = user_data;
}

void hw_keys_send_event(hw_key_id_t key, bool pressed)
{
    if(hw_keys.callback) {
        hw_keys.callback(key, pressed, hw_keys.user_data);
    }
}

uint32_t hw_key_to_lv_key(hw_key_id_t key)
{
    switch(key) {
        case HW_KEY_ID_UP:
            return LV_KEY_UP;
        case HW_KEY_ID_DOWN:
            return LV_KEY_DOWN;
        case HW_KEY_ID_LEFT:
            return LV_KEY_LEFT;
        case HW_KEY_ID_RIGHT:
            return LV_KEY_RIGHT;
        case HW_KEY_ID_SHUTTER:
            return HW_KEY_SHUTTER;
        case HW_KEY_ID_ENTER:
            return LV_KEY_ENTER;
        default:
            return 0;
    }
}

/**********************
 *   STATIC FUNCTIONS
 **********************/
