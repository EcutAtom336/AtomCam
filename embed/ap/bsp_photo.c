#include "bsp_photo.h"
#include "app_config.h"
#include "photo_job.h"
#include "photo_id.h"
#include "storage.h"

#include <components/log.h>
#include "photo_jpeg.h"
#include <os/os.h>
#include <stdio.h>

#define TAG "AtomCam photo"
#define PHOTO_CHUNK_BYTES (16u * 1024u)
#define PHOTO_PROGRESS_MS 2000u
#define PHOTO_TF_BUDGET_MS 20000u
/* Allow for SPI1 clock fallback and card programming latency. */
#define PHOTO_NAND_BUDGET_MS 60000u
#define PATH_BYTES 32u /* 1:/photo/IMG4294967294.JPG plus NUL */

static bsp_photo_cb_t photo_callback;
static void *photo_user;
static bool initialized;

static FRESULT write_all(FIL *file, const void *data, UINT bytes)
{
    UINT written = 0;
    FRESULT ret = f_write(file, data, bytes, &written);
    if (ret == FR_OK && written != bytes) return FR_DENIED; /* e.g. disk full */
    return ret;
}

typedef struct { uint32_t started, budget; } save_clock_t;

static bool save_timed_out(save_clock_t clock)
{
    return rtos_get_time() - clock.started >= clock.budget;
}

static void report_write_progress(uint32_t done, uint32_t size, save_clock_t clock, uint32_t *last)
{
    uint32_t now = rtos_get_time();
    if (now - *last >= PHOTO_PROGRESS_MS) {
        BK_LOGI(TAG, "Photo data %lu/%lu bytes, elapsed %lu ms\r\n",
                (unsigned long)done, (unsigned long)size, (unsigned long)(now - clock.started));
        *last = now;
    }
}

static FRESULT write_jpeg(FIL *file, const uint8_t *data, uint32_t size, save_clock_t clock)
{
    uint32_t last = rtos_get_time();
    for (uint32_t offset = 0; offset < size;) {
        if (save_timed_out(clock)) return FR_TIMEOUT;
        UINT chunk = size - offset;
        if (chunk > PHOTO_CHUNK_BYTES) chunk = PHOTO_CHUNK_BYTES;
        FRESULT ret = write_all(file, data + offset, chunk);
        if (ret != FR_OK) return ret;
        offset += chunk;
        report_write_progress(offset, size, clock, &last);
    }
    return FR_OK;
}

/* Storage lock is held for the whole transaction (including cleanup). This
 * serializes naming and media metadata against other callers and TF remount. */
static FRESULT create_staging_file(unsigned drive, FIL *file, char *path, char *tmp,
                                   save_clock_t clock)
{
    char dir[PATH_BYTES];
    (void)snprintf(dir, sizeof(dir), "%u:/photo", drive);
    FRESULT ret = f_mkdir(dir);
    if (ret == FR_EXIST) {
        FILINFO info;
        ret = f_stat(dir, &info);
        if (ret == FR_OK && !(info.fattrib & AM_DIR)) ret = FR_NO_PATH;
    }
    if (ret != FR_OK) return ret;

    const FATFS *fs;
    if (atomcam_storage_volume(drive, &fs) != ATOMCAM_VOLUME_MOUNTED ||
        atomcam_storage_volume(ATOMCAM_STORAGE_INTERNAL_DRIVE, NULL) != ATOMCAM_VOLUME_MOUNTED)
        return FR_NOT_READY;
    for (;;) {
        if (save_timed_out(clock)) return FR_TIMEOUT;
        unsigned id;
        ret = photo_reserve_id(drive, fs->id, dir, &id);
        if (ret != FR_OK) return ret;
        (void)snprintf(path, PATH_BYTES, "%u:/photo/IMG%05u.JPG", drive, id);
        ret = f_stat(path, NULL);
        if (ret == FR_OK) continue;
        if (ret != FR_NO_FILE) return ret;
        (void)snprintf(tmp, PATH_BYTES, "%u:/photo/IMG%05u.TMP", drive, id);
        ret = f_open(file, tmp, FA_CREATE_NEW | FA_WRITE);
        if (ret != FR_EXIST) return ret;
        /* A previous removal/power loss may have left a temporary file.
         * Do not overwrite it, nor any existing final photo. */
    }
}

int bsp_photo_init(void)
{
    /* No mount, format, or write is attempted here. A card may arrive later. */
    initialized = true;
    return 0;
}

void bsp_photo_deinit(void)
{
    initialized = false;
    photo_callback = NULL;
    photo_user = NULL;
}

void bsp_photo_set_callback(bsp_photo_cb_t cb, void *user_data)
{
    photo_callback = cb;
    photo_user = user_data;
}

/* Resolve again at capture: a card may have changed since camera entry. */
static unsigned photo_drive(int preference)
{
    if (preference != MEDIA_STORAGE_INTERNAL &&
        atomcam_storage_volume(ATOMCAM_STORAGE_EXTERNAL_DRIVE, NULL) == ATOMCAM_VOLUME_MOUNTED)
        return ATOMCAM_STORAGE_EXTERNAL_DRIVE;
    return ATOMCAM_STORAGE_INTERNAL_DRIVE;
}

void atomcam_photo_prepare_on(int preference)
{
    if (!initialized || !atomcam_storage_try_acquire()) return;
    uint32_t started = rtos_get_time();
    unsigned drive = photo_drive(preference);
    const FATFS *fs;
    FRESULT ret = FR_NOT_READY;
    if (atomcam_storage_volume(drive, &fs) == ATOMCAM_VOLUME_MOUNTED &&
        atomcam_storage_volume(ATOMCAM_STORAGE_INTERNAL_DRIVE, NULL) == ATOMCAM_VOLUME_MOUNTED) {
        char dir[PATH_BYTES];
        (void)snprintf(dir, sizeof(dir), "%u:/photo", drive);
        atomcam_storage_limit_io(started, drive == ATOMCAM_STORAGE_INTERNAL_DRIVE
                                          ? PHOTO_NAND_BUDGET_MS : PHOTO_TF_BUDGET_MS);
        ret = photo_prepare_ids(drive, fs->id, dir);
    }
    atomcam_storage_release();
    BK_LOGI(TAG, "Photo ID prepare %u: FatFs=%d (%u ms)\r\n", drive, (int)ret,
            (unsigned)(rtos_get_time() - started));
}

static int save_photo(const bsp_camera_frame_t *frame, int preference, bsp_camera_frame_t *owned)
{
    if (!initialized || !frame || !frame->data || frame->width <= 0 || frame->height <= 0) return -1;

    const uint32_t started = rtos_get_time();
    if (!atomcam_storage_try_acquire()) {
        BK_LOGW(TAG, "Photo save skipped: storage busy\r\n");
        return -1;
    }
    frame_buffer_t *jpeg = photo_jpeg_encode(frame);
    /* The encoder no longer reads the single UXGA DMA slot. */
    if (owned) bsp_camera_free(owned);
    if (!jpeg) {
        atomcam_storage_release();
        BK_LOGW(TAG, "Hardware JPEG encoding failed\r\n");
        return -1;
    }
    uint32_t bytes = jpeg->length;
    BK_LOGI(TAG, "JPEG encoded: %u bytes in %u ms\r\n", (unsigned)bytes,
            (unsigned)(rtos_get_time() - started));
    unsigned drive = photo_drive(preference);
    const save_clock_t clock = {started, drive == ATOMCAM_STORAGE_INTERNAL_DRIVE
                                          ? PHOTO_NAND_BUDGET_MS : PHOTO_TF_BUDGET_MS};
    atomcam_storage_limit_io(clock.started, clock.budget);
    atomcam_nand_stats_reset();
    /* Pick once: absent/unmounted TF can fall back to internal, but a
     * save error on the selected volume is not a request to write elsewhere. */
    char path[PATH_BYTES], tmp[PATH_BYTES];
    const char *stage = "mount";
    uint32_t create_ms = 0, write_ms = 0, sync_close_ms = 0, publish_ms = 0;
    FRESULT ret = FR_NOT_READY;
    if (atomcam_storage_volume(drive, NULL) == ATOMCAM_VOLUME_MOUNTED) {
        FIL file;
        stage = "create";
        uint32_t phase_started = rtos_get_time();
        ret = create_staging_file(drive, &file, path, tmp, clock);
        create_ms = rtos_get_time() - phase_started;
        if (ret == FR_OK) {
            stage = "write";
            phase_started = rtos_get_time();
            ret = write_jpeg(&file, jpeg->frame, bytes, clock);
            write_ms = rtos_get_time() - phase_started;
            phase_started = rtos_get_time();
            if (ret == FR_OK) {
                stage = "sync";
                ret = save_timed_out(clock) ? FR_TIMEOUT : f_sync(&file);
            }
            const FRESULT closed = f_close(&file);
            sync_close_ms = rtos_get_time() - phase_started;
            if (ret == FR_OK && closed != FR_OK) {
                stage = "close";
                ret = closed;
            }

            /* Publish only a fully written/synced file; f_rename does not
             * replace an existing name and FatFs syncs the renamed directory. */
            if (atomcam_storage_volume(drive, NULL) == ATOMCAM_VOLUME_MOUNTED) {
                if (ret == FR_OK) {
                    stage = "publish";
                    if (save_timed_out(clock)) ret = FR_TIMEOUT;
                    else {
                        /* Do not inject a deadline failure halfway through a
                         * directory rename. Let the sector driver finish it. */
                        atomcam_storage_limit_io(0, 0);
                        phase_started = rtos_get_time();
                        ret = f_rename(tmp, path);
                        publish_ms = rtos_get_time() - phase_started;
                    }
                }
                if (ret != FR_OK && !save_timed_out(clock) &&
                    atomcam_storage_volume(drive, NULL) == ATOMCAM_VOLUME_MOUNTED) {
                    atomcam_storage_limit_io(0, 0);
                    (void)f_unlink(tmp);
                }
            } else if (ret == FR_OK) {
                ret = FR_NOT_READY;
            }
            if (ret == FR_OK && atomcam_storage_volume(drive, NULL) != ATOMCAM_VOLUME_MOUNTED) {
                ret = FR_NOT_READY;
            }
        }
    }
    frame_buffer_encode_free(jpeg);
    const atomcam_nand_stats_t stats = atomcam_nand_stats();
    atomcam_storage_release();

    unsigned elapsed = (unsigned)(rtos_get_time() - started);
    BK_LOGI(TAG, "Photo I/O %u: create=%lu write=%lu sync+close=%lu publish=%lu ms\r\n",
            drive, (unsigned long)create_ms, (unsigned long)write_ms,
            (unsigned long)sync_close_ms, (unsigned long)publish_ms);
    unsigned blocks = stats.single_blocks + stats.multi_blocks;
    if (stats.cmd24 || stats.cmd25) {
        unsigned avg = stats.cmd25 ? (unsigned)(100u * stats.multi_blocks / stats.cmd25) : 0;
        BK_LOGI(TAG, "NAND incl. ID: CMD24=%u CMD25=%u ACMD23=%u multi=%u/%u (%u%%) avg=%u.%02u\r\n",
                (unsigned)stats.cmd24, (unsigned)stats.cmd25, (unsigned)stats.acmd23,
                (unsigned)stats.multi_blocks, blocks,
                blocks ? (unsigned)(100u * stats.multi_blocks / blocks) : 0, avg / 100, avg % 100);
        BK_LOGI(TAG, "NAND busy us: data=%u stop=%u max=%u bins[<100/500/1k/5k/20k/rest]=%u/%u/%u/%u/%u/%u\r\n",
                (unsigned)stats.data_busy_us, (unsigned)stats.stop_busy_us, (unsigned)stats.max_busy_us,
                stats.waits[0], stats.waits[1], stats.waits[2], stats.waits[3], stats.waits[4], stats.waits[5]);
    }
    if (ret != FR_OK) {
        BK_LOGW(TAG, "Photo save %u: %s at %s (FatFs=%d, %u ms)\r\n",
                drive, elapsed >= clock.budget ? "timeout" : "failed", stage, (int)ret, elapsed);
        return -1;
    }
    unsigned kib_s = elapsed ? (unsigned)((uint64_t)bytes * 1000 / elapsed / 1024) : 0;
    BK_LOGI(TAG, "Photo saved: %s (%u ms, %u KiB/s)\r\n", path, elapsed, kib_s);
    if (photo_callback) {
        const bsp_photo_event_t event = {.filename = path, .success = true};
        photo_callback(&event, photo_user);
    }
    return 0;
}

int atomcam_photo_save_on(bsp_camera_frame_t *frame, int preference)
{
    return save_photo(frame, preference, frame);
}

int bsp_photo_save(const bsp_camera_frame_t *frame)
{
    return save_photo(frame, app_config.media_storage, NULL);
}
