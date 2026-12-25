#include "bk_private/bk_init.h"
#include <components/system.h>
#include <driver/pwr_clk.h>
#include <driver/uart.h>
#include <os/os.h>

#define TAG "AtomCam CP"

extern void rtos_set_user_app_entry(beken_thread_function_t entry);

static void start_ap(void *arg)
{
    (void)arg;

    /* H1 P10/P11 belongs to the CP console, not the AP shell. Keep TX
     * for logs, but do not let RX noise feed the command parser. This runs
     * after ROM download and CP initialization, without remapping P10. */
    bk_err_t rx = bk_uart_set_enable_rx(CONFIG_UART_PRINT_PORT, false);
    if (rx == BK_OK) {
        BK_LOGI(TAG, "CP UART%d RX disabled; TX logs only\r\n", CONFIG_UART_PRINT_PORT);
    } else {
        BK_LOGW(TAG, "CP UART%d RX disable failed: %d\r\n", CONFIG_UART_PRINT_PORT, (int)rx);
    }

    BK_LOGI(TAG, "Requesting AP boot\r\n");
    bk_err_t ret = bk_pm_module_vote_boot_cp1_ctrl(PM_BOOT_CP1_MODULE_NAME_APP,
                                                   PM_POWER_MODULE_STATE_ON);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "AP boot vote failed: %d\r\n", (int)ret);
    }
}

int main(void)
{
    rtos_set_user_app_entry(start_ap);
    bk_init();
    return 0;
}
