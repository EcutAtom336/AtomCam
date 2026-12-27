#include "keypad.h"

#include <components/system.h>
#include <driver/gpio.h>
#include "gpio_driver.h"
#include "bsp_input.h"

#define TAG "AtomCam keys"
#define KEY_POLL_MS 10
#define KEY_DEBOUNCE_MS 25

static const struct {
    gpio_id_t pin;
    uint32_t lv_key;
    bsp_key_t app_key;
} keys[] = {
    {GPIO_28, LV_KEY_ENTER, BSP_KEY_ENTER},             /* F1 */
    {GPIO_50, LV_KEY_LEFT, BSP_KEY_LEFT},               /* F2 */
    {GPIO_49, LV_KEY_UP, BSP_KEY_UP},                   /* F3 */
    {GPIO_9,  LV_KEY_DOWN, BSP_KEY_DOWN},               /* F4 */
    {GPIO_48, LV_KEY_RIGHT, BSP_KEY_RIGHT},             /* F5 */
    {GPIO_51, ATOMCAM_LV_KEY_SHUTTER, BSP_KEY_SHUTTER},  /* BTN */
};

#define KEY_COUNT (sizeof(keys) / sizeof(keys[0]))

static struct {
    uint32_t changed_at;
    bool sampled;
    bool pressed;
    bool ignore_until_release;
} debounce[KEY_COUNT];
static unsigned active_key = KEY_COUNT;

static unsigned reported_key = KEY_COUNT;
static bsp_key_callback_t app_callback;
static void *app_callback_arg;

static unsigned sample_keys(void)
{
    uint32_t now = lv_tick_get();
    for (unsigned i = 0; i < KEY_COUNT; ++i) {
        bool pressed = !bk_gpio_get_input(keys[i].pin);
        if (pressed != debounce[i].sampled) {
            debounce[i].sampled = pressed;
            debounce[i].changed_at = now;
        } else if (now - debounce[i].changed_at >= KEY_DEBOUNCE_MS) {
            debounce[i].pressed = pressed;
            if (!pressed) debounce[i].ignore_until_release = false;
        }
    }

    /* Report the current key's release before reporting a different key. */
    if (active_key < KEY_COUNT && !debounce[active_key].pressed) {
        active_key = KEY_COUNT;
        return KEY_COUNT;
    }
    if (active_key == KEY_COUNT) {
        for (unsigned i = 0; i < KEY_COUNT; ++i) {
            if (debounce[i].pressed && !debounce[i].ignore_until_release) {
                active_key = i;
                break;
            }
        }
    }
    return active_key;
}

static void keypad_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    LV_UNUSED(indev);
    unsigned previous = active_key;
    unsigned key = sample_keys();
    data->state = key < KEY_COUNT ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    if (key < KEY_COUNT) data->key = keys[key].lv_key;
    else if (previous < KEY_COUNT) data->key = keys[previous].lv_key;
}

void bsp_input_set_callback(bsp_key_callback_t callback, void *user_data)
{
    app_callback = callback;
    app_callback_arg = user_data;
    active_key = reported_key = KEY_COUNT;
    /* The confirmation press (or any other held key) belongs to diagnostics. */
    for (unsigned i = 0; i < KEY_COUNT; ++i) {
        debounce[i].ignore_until_release = debounce[i].sampled || debounce[i].pressed ||
                                           !bk_gpio_get_input(keys[i].pin);
    }
}

bool atomcam_keypad_poll(bool wake_only)
{
    /* During diagnostics LVGL already sampled the keys in keypad_read(). */
    if (!app_callback) return active_key < KEY_COUNT;
    unsigned key = sample_keys();
    if (key == reported_key) return key < KEY_COUNT;
    static bool wake_key;
    unsigned previous = reported_key;
    reported_key = key;
    if (key < KEY_COUNT) {
        wake_key = wake_only;
        if (!wake_key) app_callback(keys[key].app_key, true, app_callback_arg);
    } else if (!wake_key && previous < KEY_COUNT) {
        app_callback(keys[previous].app_key, false, app_callback_arg);
    }
    return true;
}

lv_indev_t *atomcam_keypad_create(void)
{
    for (unsigned i = 0; i < KEY_COUNT; ++i) {
        gpio_id_t pin = keys[i].pin;
        /* The board has external 10 kΩ pull-ups to VCC_2V8. */
        bk_err_t ret = gpio_dev_unmap(pin);
        if (ret == BK_OK) ret = bk_gpio_disable_pull(pin);
        if (ret == BK_OK) ret = bk_gpio_enable_input(pin);
        if (ret != BK_OK) {
            BK_LOGW(TAG, "GPIO%u keypad setup failed: %d\r\n", (unsigned)pin, ret);
            return NULL;
        }
    }

    /* A key held during the boot checks must be released before it can act. */
    uint32_t now = lv_tick_get();
    for (unsigned i = 0; i < KEY_COUNT; ++i) {
        bool pressed = !bk_gpio_get_input(keys[i].pin);
        debounce[i].sampled = pressed;
        debounce[i].pressed = pressed;
        debounce[i].ignore_until_release = pressed;
        debounce[i].changed_at = now;
    }

    lv_indev_t *indev = lv_indev_create();
    if (!indev) return NULL;
    lv_indev_set_type(indev, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(indev, keypad_read);
    lv_timer_set_period(lv_indev_get_read_timer(indev), KEY_POLL_MS);
    return indev;
}
