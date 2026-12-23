#include "bk_private/bk_init.h"
#include <driver/gpio.h>
#include <os/os.h>
#include <stdio.h>

extern void rtos_set_user_app_entry(beken_thread_function_t entry);

#if CONFIG_SYS_CPU0
static void atomcam_app_main(void *arg)
{
    (void)arg;
    const gpio_config_t config = {
        .io_mode = GPIO_OUTPUT_ENABLE,
        .pull_mode = GPIO_PULL_DISABLE,
        .func_mode = GPIO_SECOND_FUNC_DISABLE,
    };
    bk_err_t ret;

    printf("AtomCam BK7258 starting\r\n");
    ret = bk_gpio_driver_init();
    if (ret == BK_OK) {
        ret = bk_gpio_set_config(GPIO_6, &config);
    }
    if (ret != BK_OK) {
        printf("Backlight GPIO init failed: %d\r\n", (int)ret);
        return;
    }

    for (;;) {
        ret = bk_gpio_set_output_high(GPIO_6);
        if (ret != BK_OK) break;
        rtos_delay_milliseconds(1000);
        ret = bk_gpio_set_output_low(GPIO_6);
        if (ret != BK_OK) break;
        rtos_delay_milliseconds(1000);
    }
    printf("Backlight GPIO output failed: %d\r\n", (int)ret);
}
#endif

int main(void)
{
#if CONFIG_SYS_CPU0
    rtos_set_user_app_entry(atomcam_app_main);
#endif
    bk_init();
    return 0;
}
