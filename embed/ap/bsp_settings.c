#include "bsp_settings.h"
#include "storage.h"

#define CONFIG_FILE ATOMCAM_STORAGE_INTERNAL "/app_config.txt"
#define IO_CHUNK 32768u /* Fits FatFs' UINT even on a 16-bit build. */

int bsp_settings_read(char *buf, size_t cap)
{
    if (!buf || !cap) return -1;
    buf[0] = '\0';
    if (!atomcam_storage_acquire()) return -1;

    int ret = -1;
    FIL file;
    if (atomcam_storage_volume(ATOMCAM_STORAGE_INTERNAL_DRIVE, NULL) == ATOMCAM_VOLUME_MOUNTED &&
        f_open(&file, CONFIG_FILE, FA_READ) == FR_OK) {
        FSIZE_t len = f_size(&file);
        if (len <= cap - 1) {
            size_t pos = 0;
            while (pos < len) {
                size_t left = (size_t)len - pos;
                UINT count = left > IO_CHUNK ? IO_CHUNK : (UINT)left;
                UINT read;
                if (f_read(&file, buf + pos, count, &read) != FR_OK || read != count) break;
                pos += read;
            }
            if (pos == len) {
                buf[pos] = '\0';
                ret = 0;
            }
        }
        if (f_close(&file) != FR_OK) ret = -1;
    }
    atomcam_storage_release();
    if (ret) buf[0] = '\0';
    return ret;
}

int bsp_settings_write(const char *data, size_t len)
{
    if (!data || !atomcam_storage_acquire()) return -1;

    int ret = -1;
    FIL file;
    if (atomcam_storage_volume(ATOMCAM_STORAGE_INTERNAL_DRIVE, NULL) == ATOMCAM_VOLUME_MOUNTED &&
        f_open(&file, CONFIG_FILE, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK) {
        size_t pos = 0;
        while (pos < len) {
            size_t left = len - pos;
            UINT count = left > IO_CHUNK ? IO_CHUNK : (UINT)left;
            UINT written;
            if (f_write(&file, data + pos, count, &written) != FR_OK || written != count) break;
            pos += written;
        }
        /* Close flushes the file and reports failures from the device. */
        if (f_close(&file) == FR_OK && pos == len) ret = 0;
    }
    atomcam_storage_release();
    return ret;
}

int bsp_clock_get_time(int *hour, int *minute)
{
    /* The task tick is not a wall clock. */
    (void)hour;
    (void)minute;
    return -1;
}
