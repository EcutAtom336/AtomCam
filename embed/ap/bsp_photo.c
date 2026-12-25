#include "bsp_photo.h"
#include "app_config.h"
#include "photo_job.h"
#include "storage.h"

#include <components/log.h>
#include <limits.h>
#include <os/os.h>
#include <stdio.h>

#define TAG "AtomCam photo"
/* A sector-aligned pixel offset permits direct multi-sector FatFs writes. */
#define BMP_PIXEL_OFFSET 512u
#define PHOTO_CHUNK_BYTES 4096u
#define PHOTO_PROGRESS_MS 2000u
#define PHOTO_TF_BUDGET_MS 20000u
/* The board's bit-banged SPI and single-sector programming are slower than SDIO. */
#define PHOTO_NAND_BUDGET_MS 60000u
#define PHOTO_IDS 100000u
#define PATH_BYTES 24u

static bsp_photo_cb_t photo_callback;
static void *photo_user;
static bool initialized;
static unsigned next_id[FF_VOLUMES];

static void put_le16(uint8_t *dst, uint16_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
}

static void put_le32(uint8_t *dst, uint32_t value)
{
    put_le16(dst, (uint16_t)value);
    put_le16(dst + 2, (uint16_t)(value >> 16));
}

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

static FRESULT write_bmp(FIL *file, const bsp_camera_frame_t *frame, UINT row, UINT stride,
                         save_clock_t clock)
{
    const uint32_t image_size = stride * (uint32_t)frame->height;
    uint8_t header[BMP_PIXEL_OFFSET] = {'B', 'M'};
    put_le32(header + 2, BMP_PIXEL_OFFSET + image_size);
    put_le32(header + 10, BMP_PIXEL_OFFSET);
    put_le32(header + 14, 40); /* BITMAPINFOHEADER, uncompressed BGR24 */
    put_le32(header + 18, (uint32_t)frame->width);
    put_le32(header + 22, 0u - (uint32_t)frame->height); /* top-down, in capture order */
    put_le16(header + 26, 1); /* planes */
    put_le16(header + 28, 24);
    put_le32(header + 34, image_size);

    FRESULT ret = write_all(file, header, sizeof(header));
    uint32_t last = rtos_get_time();
    if (stride == row) {
        for (uint32_t offset = 0; ret == FR_OK && offset < image_size;) {
            if (save_timed_out(clock)) return FR_TIMEOUT;
            uint32_t left = image_size - offset;
            UINT chunk = left < PHOTO_CHUNK_BYTES ? left : PHOTO_CHUNK_BYTES;
            ret = write_all(file, frame->data + offset, chunk);
            offset += chunk;
            if (ret == FR_OK) report_write_progress(offset, image_size, clock, &last);
        }
    } else {
        static const uint8_t padding[3];
        for (int y = 0; ret == FR_OK && y < frame->height; ++y) {
            if (save_timed_out(clock)) return FR_TIMEOUT;
            ret = write_all(file, frame->data + (size_t)y * row, row);
            if (ret == FR_OK) ret = write_all(file, padding, stride - row);
            if (ret == FR_OK) report_write_progress((uint32_t)(y + 1) * stride, image_size, clock, &last);
        }
    }
    return ret;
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

    for (unsigned i = 0; i < PHOTO_IDS; ++i) {
        if (save_timed_out(clock)) return FR_TIMEOUT;
        unsigned id = next_id[drive];
        next_id[drive] = (id + 1u) % PHOTO_IDS;
        (void)snprintf(path, PATH_BYTES, "%u:/photo/IMG%05u.BMP", drive, id);
        ret = f_stat(path, NULL);
        if (ret == FR_OK) continue;
        if (ret != FR_NO_FILE) return ret;
        (void)snprintf(tmp, PATH_BYTES, "%u:/photo/IMG%05u.TMP", drive, id);
        ret = f_open(file, tmp, FA_CREATE_NEW | FA_WRITE);
        if (ret != FR_EXIST) return ret;
        /* A previous removal/power loss may have left a temporary file.
         * Do not overwrite it, nor any existing final photo. */
    }
    return FR_EXIST;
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

int atomcam_photo_save_on(const bsp_camera_frame_t *frame, int preference)
{
    if (!initialized || !frame || !frame->data || frame->width <= 0 || frame->height <= 0) return -1;

    const uint64_t row = (uint64_t)frame->width * 3u;
    const uint64_t stride = (row + 3u) & ~(uint64_t)3u;
    if (stride > UINT_MAX || stride * frame->height > UINT32_MAX - BMP_PIXEL_OFFSET ||
        row * frame->height > frame->size) return -1;

    const uint32_t started = rtos_get_time();
    if (!atomcam_storage_try_acquire()) {
        BK_LOGW(TAG, "Photo save skipped: storage busy\r\n");
        return -1;
    }
    unsigned drive = ATOMCAM_STORAGE_INTERNAL_DRIVE;
    if (preference != MEDIA_STORAGE_INTERNAL &&
        atomcam_storage_volume(ATOMCAM_STORAGE_EXTERNAL_DRIVE, NULL) == ATOMCAM_VOLUME_MOUNTED) {
        drive = ATOMCAM_STORAGE_EXTERNAL_DRIVE;
    }
    const save_clock_t clock = {started, drive == ATOMCAM_STORAGE_INTERNAL_DRIVE
                                          ? PHOTO_NAND_BUDGET_MS : PHOTO_TF_BUDGET_MS};
    atomcam_storage_limit_io(clock.started, clock.budget);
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
            ret = write_bmp(&file, frame, (UINT)row, (UINT)stride, clock);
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
    atomcam_storage_release();

    unsigned elapsed = (unsigned)(rtos_get_time() - started);
    BK_LOGI(TAG, "Photo I/O %u: create=%lu write=%lu sync+close=%lu publish=%lu ms\r\n",
            drive, (unsigned long)create_ms, (unsigned long)write_ms,
            (unsigned long)sync_close_ms, (unsigned long)publish_ms);
    if (ret != FR_OK) {
        BK_LOGW(TAG, "Photo save %u: %s at %s (FatFs=%d, %u ms)\r\n",
                drive, elapsed >= clock.budget ? "timeout" : "failed", stage, (int)ret, elapsed);
        return -1;
    }
    BK_LOGI(TAG, "Photo saved: %s (%u ms)\r\n", path, elapsed);
    if (photo_callback) {
        const bsp_photo_event_t event = {.filename = path, .success = true};
        photo_callback(&event, photo_user);
    }
    return 0;
}

int bsp_photo_save(const bsp_camera_frame_t *frame)
{
    return atomcam_photo_save_on(frame, app_config.media_storage);
}
