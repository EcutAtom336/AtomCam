#include "keypad.h"

#include <components/system.h>
#include <driver/gpio.h>
#include "gpio_driver.h"
#include "main_ui.h"

#define TAG "AtomCam keys"
#define KEY_POLL_MS 10
#define KEY_DEBOUNCE_MS 25

static const struct {
    gpio_id_t pin;
    uint32_t key;
} keys[] = {
    {GPIO_28, LV_KEY_ENTER},            /* F1 */
    {GPIO_50, LV_KEY_LEFT},             /* F2 */
    {GPIO_49, LV_KEY_UP},               /* F3 */
    {GPIO_9,  LV_KEY_DOWN},             /* F4 */
    {GPIO_48, LV_KEY_RIGHT},            /* F5 */
    {GPIO_51, ATOMCAM_LV_KEY_SHUTTER},  /* BTN */
};

#define KEY_COUNT (sizeof(keys) / sizeof(keys[0]))

static struct {
    uint32_t changed_at;
    bool sampled;
    bool pressed;
    bool ignore_until_release;
} debounce[KEY_COUNT];
static unsigned active_key = KEY_COUNT;

static void keypad_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    LV_UNUSED(indev);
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

    /* LVGL's keypad represents one key at a time. Report the current key's
     * release before reporting a different key, even if both overlap. */
    data->state = LV_INDEV_STATE_RELEASED;
    if (active_key < KEY_COUNT && !debounce[active_key].pressed) {
        data->key = keys[active_key].key;
        active_key = KEY_COUNT;
        return;
    }
    if (active_key == KEY_COUNT) {
        for (unsigned i = 0; i < KEY_COUNT; ++i) {
            if (debounce[i].pressed && !debounce[i].ignore_until_release) {
                active_key = i;
                break;
            }
        }
    }
    if (active_key < KEY_COUNT) {
        data->key = keys[active_key].key;
        data->state = LV_INDEV_STATE_PRESSED;
    }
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
