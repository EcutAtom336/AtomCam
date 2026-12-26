#include "bsp_font.h"
#include "storage.h"
#include <os/os.h>
#include <driver/aon_rtc.h>

/* One read-only font is open at a time. FatFs keeps this pointer until close. */
static DWORD link_map[256];
static bsp_font_io_t io;
bsp_font_io_t bsp_font_io(void) { return io; }
static uint32_t now_us(void) { return (uint32_t)bk_aon_rtc_get_us(); }

static FIL pack;
static unsigned drive;
static bool opened;
static beken_mutex_t mutex;

bool bsp_font_lock(void) { return rtos_lock_mutex(&mutex) == BK_OK; }
void bsp_font_unlock(void) { rtos_unlock_mutex(&mutex); }

static bool prepare_seek(const char *path)
{
    uint32_t start = now_us();
    link_map[0] = sizeof(link_map) / sizeof(link_map[0]);
    pack.cltbl = link_map;
    FRESULT result = f_lseek(&pack, CREATE_LINKMAP);
    io.map_us = now_us() - start;
    if(result == FR_OK) {
        io.clmt_words = link_map[0];
        return true;
    }
    pack.cltbl = NULL;
    if(result == FR_NOT_ENOUGH_CORE) return true; /* More than 127 fragments. */
    /* Disk/chain errors can leave a sticky FIL error. Retry with a fresh handle. */
    f_close(&pack);
    return f_open(&pack, path, FA_READ) == FR_OK;
}

uint32_t bsp_font_open(bsp_font_source_t source, bool fast_seek)
{
    io = (bsp_font_io_t){0};
    const char *path = source == BSP_FONT_TF_TTF ? ATOMCAM_STORAGE_EXTERNAL BSP_TTF_PATH :
                       source == BSP_FONT_TTF ? ATOMCAM_STORAGE_INTERNAL BSP_TTF_PATH : ATOMCAM_STORAGE_INTERNAL BSP_FONT_PATH;
    drive = source == BSP_FONT_TF_TTF ? ATOMCAM_STORAGE_EXTERNAL_DRIVE : ATOMCAM_STORAGE_INTERNAL_DRIVE;
    if(!atomcam_storage_acquire()) return 0;
    uint32_t size = 0;
    if(atomcam_storage_volume(drive, NULL) == ATOMCAM_VOLUME_MOUNTED &&
       f_open(&pack, path, FA_READ) == FR_OK && (!fast_seek || prepare_seek(path))) {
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
    /* A remount may reuse the FATFS address, but not the old file’s mount ID. */
    const FATFS *fs = NULL;
    bool ok = atomcam_storage_volume(drive, &fs) == ATOMCAM_VOLUME_MOUNTED &&
              fs == pack.obj.fs && fs->id == pack.obj.id;
    uint32_t start = now_us();
    ok = ok && f_lseek(&pack, offset) == FR_OK && f_tell(&pack) == offset;
    uint32_t after_seek = now_us();
    io.seek_us += after_seek - start;
    ok = ok && f_read(&pack, buffer, bytes, &count) == FR_OK && count == bytes;
    io.read_us += now_us() - after_seek;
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
