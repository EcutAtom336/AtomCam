#include "bsp_storage.h"
#include "storage.h"

#include <os/os.h>
#include <stdlib.h>

#define MEDIA_DIRECTORY "/photo"
#define MEDIA_PREFIX_LEN (sizeof(ATOMCAM_STORAGE_INTERNAL MEDIA_DIRECTORY "/") - 1)
#define ROOT_PREFIX_LEN (sizeof(ATOMCAM_STORAGE_INTERNAL "/") - 1)

struct disk_path {
    const char *volume;
    const char *media;
};

static const struct disk_path disks[FF_VOLUMES] = {
    [ATOMCAM_STORAGE_INTERNAL_DRIVE] = {
        ATOMCAM_STORAGE_INTERNAL, ATOMCAM_STORAGE_INTERNAL MEDIA_DIRECTORY,
    },
    [ATOMCAM_STORAGE_EXTERNAL_DRIVE] = {
        ATOMCAM_STORAGE_EXTERNAL, ATOMCAM_STORAGE_EXTERNAL MEDIA_DIRECTORY,
    },
};

/* Separate from the disk lock: request and poll never wait for a disk user. */
static beken_mutex_t capacity_lock;
static enum { NO_REQUEST, PENDING, COMPLETE } capacity_state;
static bsp_storage_capacity_result_t capacity_result;

/* A file name selected on a previous TF card is not a delete target on
 * its replacement. These identities are only accessed under the disk lock. */
static WORD gallery_mount_id[FF_VOLUMES];
static bool gallery_mount_valid[FF_VOLUMES];

int bsp_storage_init(void)
{
    /* Called once after hardware boot, before starting any storage UI. */
    if (!capacity_lock) (void)rtos_init_mutex(&capacity_lock);
    if (!atomcam_storage_acquire()) return -1;
    bool mounted = atomcam_storage_volume(ATOMCAM_STORAGE_INTERNAL_DRIVE, NULL) == ATOMCAM_VOLUME_MOUNTED;
    atomcam_storage_release();
    return mounted ? 0 : -1;
}

static void capacity_disk(unsigned drive, unsigned flags, unsigned total_flag, unsigned free_flag,
                          bsp_storage_capacity_value_t *total,
                          bsp_storage_capacity_value_t *free_space)
{
    if (!(flags & (total_flag | free_flag))) return;
    if (flags & total_flag) total->status = BSP_STORAGE_CAPACITY_ERROR;
    if (flags & free_flag) free_space->status = BSP_STORAGE_CAPACITY_ERROR;
    if (!atomcam_storage_acquire()) return;

    const FATFS *fs;
    atomcam_storage_volume_status_t status = atomcam_storage_volume(drive, &fs);
    if (status == ATOMCAM_VOLUME_MOUNTED && fs->n_fatent > 2 && fs->csize) {
#if FF_MAX_SS == FF_MIN_SS
        const unsigned sector_size = FF_MIN_SS;
#else
        const unsigned sector_size = fs->ssize;
#endif
        /* The product of a DWORD cluster count, WORD sectors per cluster,
         * and a sector size of at most 4096 fits in uint64_t. */
        const uint64_t cluster_bytes = (uint64_t)fs->csize * sector_size;
        const DWORD clusters = fs->n_fatent - 2;
        if (flags & total_flag) {
            /* Total alone doesn't need f_getfree's potentially long scan. */
            *total = (bsp_storage_capacity_value_t){BSP_STORAGE_CAPACITY_OK, clusters * cluster_bytes};
        }
        if (flags & free_flag) {
            DWORD free_clusters;
            FATFS *scanned;
            if (f_getfree(disks[drive].volume, &free_clusters, &scanned) == FR_OK &&
                scanned == fs && free_clusters <= clusters) {
                *free_space = (bsp_storage_capacity_value_t){BSP_STORAGE_CAPACITY_OK, free_clusters * cluster_bytes};
            }
            status = atomcam_storage_volume(drive, NULL);
        }
    }
    if (status != ATOMCAM_VOLUME_MOUNTED) {
        bsp_storage_capacity_status_t failure = status == ATOMCAM_VOLUME_ABSENT
            ? BSP_STORAGE_CAPACITY_UNAVAILABLE : BSP_STORAGE_CAPACITY_ERROR;
        if (flags & total_flag) *total = (bsp_storage_capacity_value_t){failure, 0};
        if (flags & free_flag) *free_space = (bsp_storage_capacity_value_t){failure, 0};
    }
    atomcam_storage_release();
}

static void capacity_worker(beken_thread_arg_t arg)
{
    unsigned flags = (unsigned)(uintptr_t)arg;
    bsp_storage_capacity_result_t result = {0};
    capacity_disk(ATOMCAM_STORAGE_INTERNAL_DRIVE, flags, BSP_STORAGE_INTERNAL_TOTAL,
                  BSP_STORAGE_INTERNAL_FREE, &result.internal_total, &result.internal_free);
    capacity_disk(ATOMCAM_STORAGE_EXTERNAL_DRIVE, flags, BSP_STORAGE_EXTERNAL_TOTAL,
                  BSP_STORAGE_EXTERNAL_FREE, &result.external_total, &result.external_free);
    if (rtos_lock_mutex(&capacity_lock) == BK_OK) {
        capacity_result = result;
        capacity_state = COMPLETE;
        (void)rtos_unlock_mutex(&capacity_lock);
    }
    rtos_delete_thread(NULL);
}

int bsp_storage_capacity_request(unsigned flags)
{
    const unsigned valid = BSP_STORAGE_INTERNAL_TOTAL | BSP_STORAGE_INTERNAL_FREE |
                           BSP_STORAGE_EXTERNAL_TOTAL | BSP_STORAGE_EXTERNAL_FREE;
    if (!flags || (flags & ~valid) || !capacity_lock) return -1;
    if (rtos_trylock_mutex(&capacity_lock) != BK_OK) return -1;
    int ret = -1;
    if (capacity_state != PENDING &&
        rtos_create_thread(NULL, BEKEN_DEFAULT_WORKER_PRIORITY, "atomcam_capacity",
                           capacity_worker, 4096, (void *)(uintptr_t)flags) == BK_OK) {
        capacity_state = PENDING;
        ret = 0;
    }
    (void)rtos_unlock_mutex(&capacity_lock);
    return ret;
}

int bsp_storage_capacity_poll(bsp_storage_capacity_result_t *result)
{
    if (!result || !capacity_lock) return -1;
    if (rtos_trylock_mutex(&capacity_lock) != BK_OK) return 0;
    int ret = -1;
    if (capacity_state == COMPLETE) {
        *result = capacity_result;
        ret = 1;
    } else if (capacity_state == PENDING) {
        ret = 0;
    }
    (void)rtos_unlock_mutex(&capacity_lock);
    return ret;
}

/* FatFs also treats backslash as a separator and trims trailing spaces and
 * dots. Don't accept names that can resolve to a different path. FAT/exFAT
 * do not represent symbolic links. */
static bool valid_component(const char *name, size_t len)
{
    if (!len || name[len - 1] == '.' || name[len - 1] == ' ') return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7F || strchr("/\\:*?\"<>|", c)) return false;
    }
    return true;
}

static bool valid_relative_path(const char *path)
{
    if (!*path) return true;
    for (;;) {
        const char *slash = strchr(path, '/');
        if (!valid_component(path, slash ? (size_t)(slash - path) : strlen(path))) return false;
        if (!slash) return true;
        path = slash + 1;
    }
}

static int browser_entry_cmp(const void *a, const void *b)
{
    const bsp_storage_entry_t *left = a, *right = b;
    if (left->is_directory != right->is_directory) return left->is_directory ? -1 : 1;
    return strcmp(left->name, right->name);
}

int bsp_storage_list_directory(bsp_storage_disk_t disk, const char *relative_path,
                               bsp_storage_entry_t *entries, size_t capacity)
{
    if (!relative_path || (!entries && capacity) ||
        (disk != BSP_STORAGE_DISK_INTERNAL && disk != BSP_STORAGE_DISK_EXTERNAL)) return -1;
    size_t len = strnlen(relative_path, BSP_STORAGE_BROWSER_PATH_SIZE);
    if (len == BSP_STORAGE_BROWSER_PATH_SIZE || !valid_relative_path(relative_path)) return -1;
    if (capacity > BSP_STORAGE_BROWSER_MAX_ENTRIES) capacity = BSP_STORAGE_BROWSER_MAX_ENTRIES;

    unsigned drive = disk == BSP_STORAGE_DISK_INTERNAL ? ATOMCAM_STORAGE_INTERNAL_DRIVE
                                                       : ATOMCAM_STORAGE_EXTERNAL_DRIVE;
    char path[ROOT_PREFIX_LEN + BSP_STORAGE_BROWSER_PATH_SIZE];
    memcpy(path, disks[drive].volume, ROOT_PREFIX_LEN - 1);
    path[ROOT_PREFIX_LEN - 1] = '/';
    memcpy(path + ROOT_PREFIX_LEN, relative_path, len + 1);

    if (!atomcam_storage_acquire()) return -1;
    DIR dir;
    FRESULT status = atomcam_storage_volume(drive, NULL) == ATOMCAM_VOLUME_MOUNTED
        ? f_opendir(&dir, path) : FR_NOT_READY;
    size_t count = 0;
    if (status == FR_OK) {
        for (;;) {
            FILINFO info;
            status = f_readdir(&dir, &info);
            if (status != FR_OK || !info.fname[0]) break;
            if (count == capacity) break;
            len = strnlen(info.fname, BSP_STORAGE_BROWSER_NAME_SIZE);
            if (len == BSP_STORAGE_BROWSER_NAME_SIZE || !valid_component(info.fname, len)) continue;
            memcpy(entries[count].name, info.fname, len + 1);
            entries[count++].is_directory = (info.fattrib & AM_DIR) != 0;
        }
        FRESULT closed = f_closedir(&dir);
        if (status == FR_OK) status = closed;
    }
    atomcam_storage_release();
    if (status != FR_OK) return -1;
    if (count > 1) qsort(entries, count, sizeof(*entries), browser_entry_cmp);
    return (int)count;
}

static bool is_media(const char *name)
{
    const char *ext = strrchr(name, '.');
    return ext && (bsp_storage_is_video(name) || !strcasecmp(ext, ".bmp") ||
                   !strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg") ||
                   !strcasecmp(ext, ".png"));
}

static int photo_cmp_desc(const void *a, const void *b)
{
    const char *left = a, *right = b;
    /* The minimum width is five, not a limit: IMG100000 follows IMG99999. */
    size_t prefix = MEDIA_PREFIX_LEN + 3;
    if (!strncmp(left, right, prefix) && !strncmp(left + MEDIA_PREFIX_LEN, "IMG", 3)) {
        size_t l = strspn(left + prefix, "0123456789");
        size_t r = strspn(right + prefix, "0123456789");
        if (l && r && l != r) return l > r ? -1 : 1;
    }
    return strcmp(right, left);
}

static FRESULT list_photos_on_volume(unsigned drive, char paths[][BSP_STORAGE_PHOTO_PATH_SIZE],
                                     size_t capacity, size_t *count)
{
    const char *media = disks[drive].media;
    DIR dir;
    FRESULT status = f_opendir(&dir, media);
    if (status == FR_NO_PATH) {
        /* FatFs uses FR_NO_PATH for both a missing directory and a regular
         * file with that name. Only the former is an empty gallery. */
        FILINFO info;
        FRESULT stat = f_stat(media, &info);
        if (stat == FR_NO_FILE) return FR_OK;
        return stat == FR_OK ? status : stat;
    }
    if (status != FR_OK) return status;

    while (*count < capacity) {
        FILINFO info;
        status = f_readdir(&dir, &info);
        if (status != FR_OK || !info.fname[0]) break;
        if (info.fattrib & AM_DIR) continue;
        const size_t name_cap = BSP_STORAGE_PHOTO_PATH_SIZE - MEDIA_PREFIX_LEN;
        size_t len = strnlen(info.fname, name_cap);
        if (len == name_cap || !valid_component(info.fname, len) || !is_media(info.fname)) continue;
        memcpy(paths[*count], media, MEDIA_PREFIX_LEN - 1);
        paths[*count][MEDIA_PREFIX_LEN - 1] = '/';
        memcpy(paths[*count] + MEDIA_PREFIX_LEN, info.fname, len + 1);
        ++*count;
    }
    FRESULT closed = f_closedir(&dir);
    return status == FR_OK ? closed : status;
}

int bsp_storage_list_photos(char paths[][BSP_STORAGE_PHOTO_PATH_SIZE], size_t capacity)
{
    if (!capacity) return 0;
    if (!paths || !atomcam_storage_acquire()) return -1;
    if (capacity > BSP_STORAGE_MAX_PHOTOS) capacity = BSP_STORAGE_MAX_PHOTOS;
    size_t count = 0;
    FRESULT status = FR_OK;
    memset(gallery_mount_valid, 0, sizeof(gallery_mount_valid));
    for (unsigned drive = 0; drive < FF_VOLUMES && count < capacity; drive++) {
        const FATFS *fs;
        if (atomcam_storage_volume(drive, &fs) != ATOMCAM_VOLUME_MOUNTED) continue;
        status = list_photos_on_volume(drive, paths, capacity, &count);
        if (status != FR_OK) break;
        gallery_mount_id[drive] = fs->id;
        gallery_mount_valid[drive] = true;
    }
    if (status != FR_OK) memset(gallery_mount_valid, 0, sizeof(gallery_mount_valid));
    atomcam_storage_release();
    if (status != FR_OK) return -1;
    if (count > 1) qsort(paths, count, sizeof(paths[0]), photo_cmp_desc);
    return (int)count;
}

int bsp_storage_delete_photo(const char *path)
{
    if (!path) return -1;
    size_t len = strnlen(path, BSP_STORAGE_PHOTO_PATH_SIZE);
    if (len <= MEDIA_PREFIX_LEN || len == BSP_STORAGE_PHOTO_PATH_SIZE) return -1;
    unsigned drive;
    for (drive = 0; drive < FF_VOLUMES; drive++) {
        if (!strncmp(path, disks[drive].media, MEDIA_PREFIX_LEN - 1) && path[MEDIA_PREFIX_LEN - 1] == '/') break;
    }
    const char *name = path + MEDIA_PREFIX_LEN;
    if (drive == FF_VOLUMES || !valid_component(name, len - MEDIA_PREFIX_LEN) || !is_media(name) ||
        !atomcam_storage_acquire()) return -1;

    FILINFO info;
    const FATFS *fs;
    /* f_unlink would also remove an empty directory. */
    bool deleted = gallery_mount_valid[drive] &&
                   atomcam_storage_volume(drive, &fs) == ATOMCAM_VOLUME_MOUNTED &&
                   gallery_mount_id[drive] == fs->id &&
                   f_stat(path, &info) == FR_OK && !(info.fattrib & AM_DIR) &&
                   f_unlink(path) == FR_OK;
    atomcam_storage_release();
    return deleted ? 0 : -1;
}
