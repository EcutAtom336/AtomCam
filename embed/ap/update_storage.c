#include <components/system.h>
#include <driver/flash.h>
#include <driver/flash_partition.h>
#include <os/os.h>
#include "storage.h"
#include "update.h"

#define TAG "AtomCam OTA"
#define UPDATE_FILE ATOMCAM_STORAGE_INTERNAL "/UPDATE.ACM"
#define OTA_BASE 0x495000u

bool update_present(void)
{
    FILINFO info;
    if (!atomcam_storage_acquire()) return false;
    FRESULT fr = f_stat(UPDATE_FILE, &info);
    atomcam_storage_release();
    if (fr != FR_OK && fr != FR_NO_FILE) BK_LOGW(TAG, "stat FR=%d\r\n", fr);
    return fr == FR_OK && !(info.fattrib & AM_DIR);
}

static bool source_read(void *ctx, uint32_t off, uint8_t *buf, unsigned len)
{
    FIL *file = ctx;
    UINT got;
    if (f_tell(file) != off && f_lseek(file, off) != FR_OK) return false;
    return f_tell(file) == off && f_read(file, buf, len, &got) == FR_OK && got == len;
}

/* Use the AP flash client directly: the partition wrappers discard some
 * driver errors. Only the known 8 MiB layout is supported by this tag. */
static bool erase_sector(uint32_t off)
{
    if (off >= UPDATE_CAPACITY || off % 4096) return false;
    if (off % (128 * 1024) == 0) BK_LOGI(TAG, "staging %u KiB\r\n", off / 1024);
    rtos_delay_milliseconds(1);
    return bk_flash_erase_sector(OTA_BASE + off) == BK_OK;
}

static bool write_flash(uint32_t off, const uint8_t *buf, unsigned len)
{
    return off < UPDATE_CAPACITY && len <= UPDATE_CAPACITY - off &&
           bk_flash_write_bytes(OTA_BASE + off, buf, len) == BK_OK;
}

static bool read_flash(uint32_t off, uint8_t *buf, unsigned len)
{
    return off < UPDATE_CAPACITY && len <= UPDATE_CAPACITY - off &&
           bk_flash_read_bytes(OTA_BASE + off, buf, len) == BK_OK;
}

bool update_install(void)
{
    const bk_logic_partition_t *ota = bk_flash_partition_get_info(BK_PARTITION_OTA);
    if (!ota || ota->partition_start_addr != OTA_BASE || ota->partition_length != UPDATE_CAPACITY ||
        !atomcam_storage_acquire()) {
        BK_LOGE(TAG, "unexpected partition or storage busy\r\n");
        return false;
    }
    FIL file;
    const char *error = "open";
    if (f_open(&file, UPDATE_FILE, FA_READ) == FR_OK) {
        const update_io_t io = { &file, source_read, erase_sector, write_flash, read_flash };
        error = f_size(&file) > UINT32_MAX ? "size" : update_stage(&io, (uint32_t)f_size(&file));
        f_close(&file);
    }
    atomcam_storage_release();
    if (error) BK_LOGE(TAG, "update failed: %s\r\n", error);
    if (!error) BK_LOGI(TAG, "RBL verified; rebooting for installation\r\n");
    return !error;
}
