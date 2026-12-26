#include "bsp_font.h"
#include "storage.h"
#include <os/os.h>

static FIL pack;
static bool opened;
static beken_mutex_t mutex;

bool bsp_font_lock(void) { return rtos_lock_mutex(&mutex) == BK_OK; }
void bsp_font_unlock(void) { rtos_unlock_mutex(&mutex); }

uint32_t bsp_font_open(void)
{
    if(!atomcam_storage_acquire()) return 0;
    uint32_t size = 0;
    if(atomcam_storage_volume(ATOMCAM_STORAGE_INTERNAL_DRIVE, NULL) == ATOMCAM_VOLUME_MOUNTED &&
       f_open(&pack, ATOMCAM_STORAGE_INTERNAL BSP_FONT_PATH, FA_READ) == FR_OK) {
        if(f_size(&pack) > 0 && f_size(&pack) <= UINT32_MAX && rtos_init_mutex(&mutex) == BK_OK) {
            size = f_size(&pack);
            opened = true;
        } else f_close(&pack);
    }
    atomcam_storage_release();
    return size;
}

bool bsp_font_read(uint32_t offset, void *buffer, uint32_t bytes)
{
    /* A glyph miss must not wait behind a photo save or a storage operation. */
    if(!opened || !atomcam_storage_try_acquire()) return false;
    atomcam_storage_limit_io(rtos_get_time(), 50);
    UINT count = 0;
    bool ok = atomcam_storage_volume(ATOMCAM_STORAGE_INTERNAL_DRIVE, NULL) == ATOMCAM_VOLUME_MOUNTED &&
              f_lseek(&pack, offset) == FR_OK && f_tell(&pack) == offset &&
              f_read(&pack, buffer, bytes, &count) == FR_OK && count == bytes;
    atomcam_storage_release();
    return ok;
}

void bsp_font_close(void)
{
    if(!opened || !atomcam_storage_acquire()) return;
    f_close(&pack);
    opened = false;
    rtos_deinit_mutex(&mutex);
    atomcam_storage_release();
}
