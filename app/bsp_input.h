#ifndef BSP_INPUT_H
#define BSP_INPUT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BSP_KEY_UP, BSP_KEY_DOWN, BSP_KEY_LEFT, BSP_KEY_RIGHT,
    BSP_KEY_SHUTTER, BSP_KEY_ENTER
} bsp_key_t;

typedef void (*bsp_key_callback_t)(bsp_key_t key, bool pressed, void * user_data);

/* Report both press and release in the LVGL event-loop context. Platform
 * implementations should debounce physical keys and deliver each transition. */
void bsp_input_set_callback(bsp_key_callback_t callback, void * user_data);

#ifdef __cplusplus
}
#endif
#endif
