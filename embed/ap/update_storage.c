#include <components/system.h>
#include <driver/flash.h>
#include <driver/flash_partition.h>
#include <os/os.h>
#include "storage.h"
#include "update.h"
#include "atomcam_build_id.h"
#include <stdio.h>
#include <string.h>

#define TAG "AtomCam OTA"
#define ROOT ATOMCAM_STORAGE_INTERNAL "/"
#define OTA_BASE 0x495000u

update_status_t update_find(char target[UPDATE_ID_SIZE])
{
    if (!atomcam_storage_acquire()) return UPDATE_ERROR;
    DIR dir;
    FILINFO info;
    unsigned count = 0;
    FRESULT fr = f_opendir(&dir, ROOT);
    if (fr == FR_OK) {
        while ((fr = f_readdir(&dir, &info)) == FR_OK && info.fname[0]) {
            if (!(info.fattrib & (AM_DIR | AM_HID | AM_SYS)) && update_filename(info.fname, target)) {
                if (++count > 1) break;
            }
        }
        if (f_closedir(&dir) != FR_OK) fr = FR_DISK_ERR;
    }
    atomcam_storage_release();
    if (fr != FR_OK || count > 1) {
        BK_LOGE(TAG, "scan FR=%d; expected at most one UPDATE_<build>.ACM, found %u\r\n", fr, count);
        return UPDATE_ERROR;
    }
    if (!count) return UPDATE_NONE;
    BK_LOGI(TAG, "current %s, candidate %s\r\n", ATOMCAM_BUILD_ID, target);
    return strcmp(target, ATOMCAM_BUILD_ID) ? UPDATE_READY : UPDATE_SAME;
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

bool update_install(const char *target, update_progress_t progress, void *progress_ctx)
{
    char path[sizeof(ROOT UPDATE_PREFIX UPDATE_SUFFIX) + UPDATE_ID_SIZE];
    snprintf(path, sizeof(path), ROOT UPDATE_PREFIX "%s" UPDATE_SUFFIX, target);
    const bk_logic_partition_t *ota = bk_flash_partition_get_info(BK_PARTITION_OTA);
    if (!ota || ota->partition_start_addr != OTA_BASE || ota->partition_length != UPDATE_CAPACITY ||
        !atomcam_storage_acquire()) {
        BK_LOGE(TAG, "unexpected partition or storage busy\r\n");
        return false;
    }
    FIL file;
    const char *error = "open";
    if (f_open(&file, path, FA_READ) == FR_OK) {
        const update_io_t io = { &file, source_read, erase_sector, write_flash, read_flash,
                                 progress, progress_ctx };
        error = f_size(&file) > UINT32_MAX ? "size" : update_stage(&io, (uint32_t)f_size(&file), target);
        f_close(&file);
        if (!error) {
            /* Keep the source for recovery, but don't stage it on later USB exits. */
            char staged[sizeof(path) + sizeof(".staged")];
            snprintf(staged, sizeof(staged), "%s.staged", path);
            if (f_rename(path, staged) != FR_OK) BK_LOGW(TAG, "remove %s manually\r\n", path);
        }
    }
    atomcam_storage_release();
    if (error) BK_LOGE(TAG, "update failed: %s\r\n", error);
    if (!error) BK_LOGI(TAG, "RBL verified; rebooting for installation\r\n");
    return !error;
}
