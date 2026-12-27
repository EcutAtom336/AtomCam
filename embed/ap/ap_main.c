#include "bk_private/bk_init.h"
#include <components/system.h>
#include <stdbool.h>
#include <common/bk_include.h>
#include <components/shell_task.h>
#include "ui_port.h"
#include "atomcam_scope.h"
#if defined(ATOMCAM_SPI1_SCOPE) || defined(ATOMCAM_NAND_READ_DIAG)
#include "storage.h"
#include "atomcam_build_id.h"
#endif

#define TAG "AtomCam AP"

int main(void)
{
    bk_init();
    // Do not retransmit noise received on the download UART into AP logs.
    shell_echo_set(0);
    BK_LOGI(TAG, "READY: AtomCam BK7258 AP\r\n");
#ifdef ATOMCAM_SPI1_SCOPE
    BK_LOGI(TAG, "SPI1 scope build: %s\r\n", ATOMCAM_BUILD_ID);
    atomcam_spi1_scope();
#elif defined(ATOMCAM_NAND_READ_DIAG)
    BK_LOGI(TAG, "SD NAND read-only build: %s\r\n", ATOMCAM_BUILD_ID);
    atomcam_nand_read_diag();
#else
    bk_err_t ret = atomcam_ui_start();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "UI task creation failed: %d\r\n", ret);
    }
#endif
    return 0;
}
