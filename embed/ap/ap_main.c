#include "bk_private/bk_init.h"
#include <components/system.h>
#include <stdbool.h>
#include <common/bk_include.h>
#include <components/shell_task.h>
#include "ui_port.h"

#define TAG "AtomCam AP"

int main(void)
{
    bk_init();
    // Do not retransmit noise received on the download UART into AP logs.
    shell_echo_set(0);
    BK_LOGI(TAG, "READY: AtomCam BK7258 AP\r\n");
    bk_err_t ret = atomcam_ui_start();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "UI task creation failed: %d\r\n", ret);
    }
    return 0;
}
