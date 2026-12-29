#include "photo_id.h"

#include <stddef.h>
#include <strings.h>

/* Both sequences live on 0:, including the one shared by all external cards.
 * Alternate sectors so a torn update need not destroy the previous reservation.
 * Each slot stores the exclusive reservation limit; UINT32_MAX means exhausted.
 * A reboot or remount abandons the unused tail, never reissuing an ID. */
#define ID_BATCH 8u
static const char *const counters[FF_VOLUMES] = {"0:/INTSEQ.DAT", "0:/EXTSEQ.DAT"};
static struct {
    bool valid;
    WORD mount;
    uint32_t next, limit;
} cache[FF_VOLUMES];

typedef struct { uint32_t magic, next, inverse; } slot_t;
#define SLOT_MAGIC 0x31444950u /* PID1, little endian on BK7258 */

static uint32_t after_name(const char *name)
{
    if (strncasecmp(name, "IMG", 3)) return 0;
    const char *p = name + 3;
    uint32_t n = 0;
    while (*p >= '0' && *p <= '9') {
        unsigned digit = *p++ - '0';
        if (n > (UINT32_MAX - digit) / 10u) return 0;
        n = n * 10u + digit;
    }
    if (p - name < 8 || (strcasecmp(p, ".BMP") && strcasecmp(p, ".JPG") &&
                         strcasecmp(p, ".JPEG") && strcasecmp(p, ".MP4") && strcasecmp(p, ".TMP"))) return 0;
    return n == UINT32_MAX ? n : n + 1;
}

static FRESULT scan_directory(unsigned drive, WORD mount, const char *path)
{
    DIR dir;
    FRESULT ret = f_opendir(&dir, path);
    uint32_t next = 0;
    if (ret == FR_NO_PATH) {
        /* Camera entry must not create a photo directory on an unused TF. */
        FRESULT status = f_stat(path, NULL);
        if (status != FR_NO_FILE) return status == FR_OK ? FR_NO_PATH : status;
    } else {
        if (ret != FR_OK) return ret;
        FILINFO entry;
        while ((ret = f_readdir(&dir, &entry)) == FR_OK && entry.fname[0]) {
            uint32_t candidate = after_name(entry.fname);
            if (candidate > next) next = candidate;
        }
        FRESULT closed = f_closedir(&dir);
        if (ret != FR_OK) return ret;
        if (closed != FR_OK) return closed;
    }
    cache[drive].next = next;
    cache[drive].limit = 0;
    cache[drive].mount = mount;
    cache[drive].valid = true;
    return FR_OK;
}

static FRESULT reserve(FIL *file, unsigned drive, unsigned *id, uint32_t *limit)
{
    uint32_t next = cache[drive].next;
    int latest = -1;
    uint32_t persisted = 0;
    for (int i = 0; i < 2; ++i) {
        slot_t slot;
        UINT bytes;
        if (f_size(file) < i * FF_MIN_SS + sizeof(slot)) break;
        FRESULT ret = f_lseek(file, i * FF_MIN_SS);
        if (ret != FR_OK) return ret;
        ret = f_read(file, &slot, sizeof(slot), &bytes);
        if (ret != FR_OK) return ret;
        if (bytes != sizeof(slot)) return FR_DISK_ERR;
        if (slot.magic == SLOT_MAGIC && slot.next == ~slot.inverse && slot.next > persisted) {
            latest = i;
            persisted = slot.next;
        }
    }
    if (latest < 0 && f_size(file)) return FR_INT_ERR;
    if (next < persisted) next = persisted;
    if (next == UINT32_MAX) return FR_DENIED;

    *limit = UINT32_MAX - next < ID_BATCH ? UINT32_MAX : next + ID_BATCH;
    const slot_t slot = {SLOT_MAGIC, *limit, ~*limit};
    FSIZE_t offset = latest == 0 ? FF_MIN_SS : 0;
    FRESULT ret = f_lseek(file, offset);
    if (ret != FR_OK) return ret;
    if (f_tell(file) != offset) return FR_DENIED;
    UINT bytes;
    ret = f_write(file, &slot, sizeof(slot), &bytes);
    if (ret != FR_OK) return ret;
    if (bytes != sizeof(slot)) return FR_DENIED;
    ret = f_sync(file);
    if (ret == FR_OK) *id = next;
    return ret;
}

FRESULT photo_prepare_ids(unsigned drive, WORD mount_id, const char *dir)
{
    if (drive >= FF_VOLUMES) return FR_INVALID_DRIVE;
    if (!cache[drive].valid || cache[drive].mount != mount_id) {
        FRESULT ret = scan_directory(drive, mount_id, dir);
        if (ret != FR_OK) return ret;
    }
    /* An already-synced range belongs to this target mount. A TF capture
     * needs the onboard volume only when reserving another range. */
    if (cache[drive].next < cache[drive].limit) return FR_OK;
    if (atomcam_storage_volume(ATOMCAM_STORAGE_INTERNAL_DRIVE, NULL) != ATOMCAM_VOLUME_MOUNTED)
        return FR_NOT_READY;
    FIL file;
    FRESULT ret = f_open(&file, counters[drive], FA_READ | FA_WRITE | FA_OPEN_ALWAYS);
    if (ret != FR_OK) return ret;
    uint32_t limit = 0;
    unsigned first = 0;
    ret = reserve(&file, drive, &first, &limit);
    FRESULT closed = f_close(&file);
    if (ret != FR_OK) return ret;
    if (closed != FR_OK) return closed;
    cache[drive].next = first;
    cache[drive].limit = limit;
    return FR_OK;
}

FRESULT photo_reserve_id(unsigned drive, WORD mount_id, const char *dir, unsigned *id)
{
    FRESULT ret = photo_prepare_ids(drive, mount_id, dir);
    if (ret == FR_OK) *id = cache[drive].next++;
    return ret;
}
