#include "bk_private/bk_init.h"
#include <components/system.h>
#include <os/os.h>
#include <modules/pm.h>
#include <driver/pwr_clk.h>
#include <driver/gpio.h>
#include "gpio_driver.h"  /* gpio_dev_unmap: SDK BK7258 internal API */
#include <stdio.h>

/* BK7258 QFN88 pin 32, confirmed by hardware inspection. */
#define ATOMCAM_BACKLIGHT_GPIO GPIO_6

extern void rtos_set_user_app_entry(beken_thread_function_t entry);

void user_app_main(void *arg)
{
    (void)arg;
    const gpio_config_t config = {
        .io_mode = GPIO_OUTPUT_ENABLE,
        .pull_mode = GPIO_PULL_DISABLE,
        .func_mode = GPIO_SECOND_FUNC_DISABLE,
    };
    bk_err_t ret;

    bk_pm_module_vote_boot_cp1_ctrl(PM_BOOT_CP1_MODULE_NAME_APP, PM_POWER_MODULE_STATE_ON);
    ret = bk_gpio_driver_init();
    if (ret == BK_OK) {
        /* AP does not initialize this pad. Clear a mux left by earlier boot. */
        ret = gpio_dev_unmap(ATOMCAM_BACKLIGHT_GPIO);
    }
    if (ret == BK_OK) {
        ret = bk_gpio_set_config(ATOMCAM_BACKLIGHT_GPIO, &config);
    }
    if (ret != BK_OK) {
        printf("Backlight GPIO init failed: %d\r\n", (int)ret);
        return;
    }

    printf("AtomCam backlight GPIO6 initialized\r\n");
    for (;;) {
        ret = bk_gpio_set_output_high(ATOMCAM_BACKLIGHT_GPIO);
        if (ret != BK_OK) break;
        rtos_delay_milliseconds(1000);
        ret = bk_gpio_set_output_low(ATOMCAM_BACKLIGHT_GPIO);
        if (ret != BK_OK) break;
        rtos_delay_milliseconds(1000);
    }
    printf("Backlight GPIO output failed: %d\r\n", (int)ret);
}

int main(void)
{
    rtos_set_user_app_entry(user_app_main);
    bk_init();
    return 0;
}
