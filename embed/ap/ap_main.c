#include "bk_private/bk_init.h"
#include <components/system.h>
#include <os/os.h>
#include <common/bk_include.h>

#define TAG "AtomCam AP"

extern bk_err_t atomcam_lcd_init(void);

int main(void)
{
    bk_init();
    BK_LOGI(TAG, "READY: AtomCam BK7258 AP\r\n");
    bk_err_t ret = atomcam_lcd_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "LCD init failed: %d\r\n", ret);
    }
    return 0;
}
