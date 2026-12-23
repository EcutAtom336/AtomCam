#include "bsp_input.h"
#include "hw_keys.h"

static bsp_key_callback_t key_callback;
static void * key_user_data;

static void forward_key(hw_key_id_t key, bool pressed, void * user_data)
{
    (void)user_data;
    bsp_key_t mapped;
    switch(key) {
        case HW_KEY_ID_UP: mapped = BSP_KEY_UP; break;
        case HW_KEY_ID_DOWN: mapped = BSP_KEY_DOWN; break;
        case HW_KEY_ID_LEFT: mapped = BSP_KEY_LEFT; break;
        case HW_KEY_ID_RIGHT: mapped = BSP_KEY_RIGHT; break;
        case HW_KEY_ID_SHUTTER: mapped = BSP_KEY_SHUTTER; break;
        case HW_KEY_ID_ENTER: mapped = BSP_KEY_ENTER; break;
        default: return;
    }
    if(key_callback) key_callback(mapped, pressed, key_user_data);
}

void bsp_input_set_callback(bsp_key_callback_t callback, void * user_data)
{
    key_callback = callback;
    key_user_data = user_data;
    hw_keys_set_callback(callback ? forward_key : NULL, NULL);
}
