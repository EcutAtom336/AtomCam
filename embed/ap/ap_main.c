#include "bk_private/bk_init.h"
#include <components/system.h>
#include <common/bk_include.h>
#include "gc2145_sensor.h"
#include "ui_port.h"

#define TAG "AtomCam AP"

int main(void)
{
    bk_init();
    BK_LOGI(TAG, "READY: AtomCam BK7258 AP\r\n");
    bk_err_t ret = atomcam_ui_start();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "UI task creation failed: %d\r\n", ret);
    }
    /* Optional hardware: the camera driver logs failures; UI still runs. */
    (void)atomcam_gc2145_boot();
    return 0;
}
