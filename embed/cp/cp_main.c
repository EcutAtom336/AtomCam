#include "bk_private/bk_init.h"
#include <components/system.h>
#include <driver/pwr_clk.h>
#include <components/shell_task.h>
#include <os/os.h>

#define TAG "AtomCam CP"

extern void rtos_set_user_app_entry(beken_thread_function_t entry);

static void start_ap(void *arg)
{
    (void)arg;

    /* Keep H1 UART0 RX available for bk_loader's reboot command. */
    shell_echo_set(0);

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
