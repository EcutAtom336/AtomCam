#include "bk_private/bk_init.h"
#include <components/system.h>
#include <driver/pwr_clk.h>
#include <components/shell_task.h>
#include <os/os.h>
#include "shell_drv.h"
#include "../log_ring.h"

#define TAG "AtomCam CP"

extern void rtos_set_user_app_entry(beken_thread_function_t entry);

/* Both local and mailbox-forwarded logs pass through the CP shell with
 * interrupts masked. Copy before UART takes ownership of the buffer. */
static log_ring_t history;
static const shell_dev_drv_t *uart;
static shell_dev_drv_t mirror;

static u16 log_async(shell_dev_t *dev, u8 *data, u16 len, u16 tag)
{
    if (data && len) log_ring_append(&history, data, len);
    return uart->write_async(dev, data, len, tag);
}

static u16 log_sync(shell_dev_t *dev, u8 *data, u16 len)
{
    if (data && len) log_ring_append(&history, data, len);
    return uart->write_sync(dev, data, len);
}

static void log_address(void *arg, mb_chnl_cmd_t *cmd)
{
    (void)arg;
    /* The mailbox returns the command parameters as ACK data. */
    cmd->param1 = (uintptr_t)&history;
    cmd->param2 = sizeof(history);
}

static void start_ap(void *arg)
{
    (void)arg;

    /* Keep H1 UART0 RX available for bk_loader's reboot command. */
    shell_echo_set(0);
    if (mb_chnl_open(LOG_MAILBOX, NULL) != BK_OK ||
        mb_chnl_ctrl(LOG_MAILBOX, MB_CHNL_SET_RX_ISR, log_address) != BK_OK)
        BK_LOGW(TAG, "USB log mailbox unavailable; UART only\r\n");

    BK_LOGI(TAG, "Requesting AP boot\r\n");
    bk_err_t ret = bk_pm_module_vote_boot_cp1_ctrl(PM_BOOT_CP1_MODULE_NAME_APP,
                                                   PM_POWER_MODULE_STATE_ON);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "AP boot vote failed: %d\r\n", (int)ret);
    }
}

int main(void)
{
    uart = shell_uart.dev_drv;
    mirror = *uart;
    mirror.write_async = log_async;
    mirror.write_sync = log_sync;
    shell_uart.dev_drv = &mirror;
    rtos_set_user_app_entry(start_ap);
    bk_init();
    return 0;
}
