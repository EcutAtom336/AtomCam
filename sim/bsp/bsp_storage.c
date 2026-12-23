#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "bsp_storage.h"
#include "simulator_disk.h"
#include "app_config.h"

#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <stdio.h>
#include <pthread.h>
#include <stdint.h>
#include <sys/statvfs.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* Process-lifetime state: the detached worker never references UI memory. */
static pthread_mutex_t capacity_lock = PTHREAD_MUTEX_INITIALIZER;
static int capacity_state; /* 0: no request, 1: pending, 2: complete */
static bsp_storage_capacity_result_t capacity_result;

static void capacity_disk(const char *path, int external, unsigned flags,
                          unsigned total_flag, unsigned free_flag,
                          bsp_storage_capacity_value_t *total,
                          bsp_storage_capacity_value_t *free_space)
{
    struct stat st;
    struct statvfs fs;
    bsp_storage_capacity_status_t status = BSP_STORAGE_CAPACITY_ERROR;
    if(!(flags & (total_flag | free_flag))) return;
    if(stat(path, &st) != 0) {
        if(external && (errno == ENOENT || errno == ENOTDIR))
            status = BSP_STORAGE_CAPACITY_UNAVAILABLE;
    } else if(!S_ISDIR(st.st_mode)) {
        if(external) status = BSP_STORAGE_CAPACITY_UNAVAILABLE;
    } else if(statvfs(path, &fs) == 0) {
        uint64_t unit = fs.f_frsize ? fs.f_frsize : fs.f_bsize;
        if(flags & total_flag) {
            total->status = unit && fs.f_blocks > UINT64_MAX / unit
                ? BSP_STORAGE_CAPACITY_ERROR : BSP_STORAGE_CAPACITY_OK;
            if(total->status == BSP_STORAGE_CAPACITY_OK) total->bytes = fs.f_blocks * unit;
        }
        if(flags & free_flag) {
            free_space->status = unit && fs.f_bavail > UINT64_MAX / unit
                ? BSP_STORAGE_CAPACITY_ERROR : BSP_STORAGE_CAPACITY_OK;
            if(free_space->status == BSP_STORAGE_CAPACITY_OK) free_space->bytes = fs.f_bavail * unit;
        }
        return;
    } else if(external && (errno == ENOENT || errno == ENOTDIR)) {
        status = BSP_STORAGE_CAPACITY_UNAVAILABLE;
    }
    if(flags & total_flag) total->status = status;
    if(flags & free_flag) free_space->status = status;
}

static void *capacity_worker(void *arg)
{
    unsigned flags = (unsigned)(uintptr_t)arg;
    bsp_storage_capacity_result_t result = {0};
    capacity_disk(SIM_INTERNAL_DISK, 0, flags, BSP_STORAGE_INTERNAL_TOTAL,
                  BSP_STORAGE_INTERNAL_FREE, &result.internal_total, &result.internal_free);
    capacity_disk(SIM_EXTERNAL_DISK, 1, flags, BSP_STORAGE_EXTERNAL_TOTAL,
                  BSP_STORAGE_EXTERNAL_FREE, &result.external_total, &result.external_free);
    pthread_mutex_lock(&capacity_lock);
    capacity_result = result;
    capacity_state = 2;
    pthread_mutex_unlock(&capacity_lock);
    return NULL;
}

int bsp_storage_capacity_request(unsigned flags)
{
    const unsigned valid = BSP_STORAGE_INTERNAL_TOTAL | BSP_STORAGE_INTERNAL_FREE |
                           BSP_STORAGE_EXTERNAL_TOTAL | BSP_STORAGE_EXTERNAL_FREE;
    pthread_attr_t attr;
    pthread_t thread;
    int error;
    if(!flags || (flags & ~valid)) return -1;
    if(pthread_mutex_trylock(&capacity_lock) != 0) return -1;
    if(capacity_state == 1) { pthread_mutex_unlock(&capacity_lock); return -1; }
    error = pthread_attr_init(&attr);
    if(error) { pthread_mutex_unlock(&capacity_lock); return -1; }
    error = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if(!error) error = pthread_create(&thread, &attr, capacity_worker, (void *)(uintptr_t)flags);
    pthread_attr_destroy(&attr);
    if(!error) capacity_state = 1;
    pthread_mutex_unlock(&capacity_lock);
    return error ? -1 : 0;
}

int bsp_storage_capacity_poll(bsp_storage_capacity_result_t *result)
{
    int state;
    if(!result) return -1;
    if(pthread_mutex_trylock(&capacity_lock) != 0) return 0;
    state = capacity_state;
    if(state == 2) *result = capacity_result;
    pthread_mutex_unlock(&capacity_lock);
    return state == 2 ? 1 : state == 1 ? 0 : -1;
}

static int ensure_directory(const char *path)
{
    struct stat st;
    if(mkdir(path, 0755) == 0) return 0;
    if(errno != EEXIST || stat(path, &st) < 0) return -1;
    if(!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }
    return 0;
}

int bsp_storage_init(void)
{
    static int initialized;
    if(initialized) return 0;
    if(ensure_directory(SIM_INTERNAL_DISK) < 0 ||
       access(SIM_INTERNAL_DISK, R_OK | W_OK | X_OK) < 0) return -1;
    /* External media is optional. Do not retry creation after startup. */
    (void)ensure_directory(SIM_EXTERNAL_DISK);
    initialized = 1;
    return 0;
}

int simulator_external_available(void)
{
    struct stat st;
    return stat(SIM_EXTERNAL_DISK, &st) == 0 && S_ISDIR(st.st_mode);
}

const char *simulator_media_disk(void)
{
    return app_config.media_storage != MEDIA_STORAGE_INTERNAL && simulator_external_available()
        ? SIM_EXTERNAL_DISK : SIM_INTERNAL_DISK;
}

int simulator_prepare_photo_dir(const char *disk)
{
    char path[64];
    snprintf(path, sizeof(path), "%s/photo", disk);
    return ensure_directory(path);
}

static int photo_cmp_desc(const void *a, const void *b)
{
    return strcmp((const char *)b, (const char *)a);
}

static int list_disk(const char *root, char paths[][BSP_STORAGE_PHOTO_PATH_SIZE],
                     size_t capacity, size_t *count)
{
    char dirpath[64];
    DIR *dir;
    int failed = 0;
    snprintf(dirpath, sizeof(dirpath), "%s/photo", root);
    dir = opendir(dirpath);
    if(!dir) return errno == ENOENT ? 0 : -1;
    while(*count < capacity) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if(!entry) { if(errno) failed = 1; break; }
        const char *ext = strrchr(entry->d_name, '.');
        if(ext && (!strcasecmp(ext, ".bmp") || !strcasecmp(ext, ".jpg") ||
                   !strcasecmp(ext, ".jpeg") || !strcasecmp(ext, ".png") ||
                   !strcasecmp(ext, ".mp4") || !strcasecmp(ext, ".mpeg") ||
                   !strcasecmp(ext, ".mpg"))) {
            int len = snprintf(paths[*count], BSP_STORAGE_PHOTO_PATH_SIZE,
                               "%s/%s", dirpath, entry->d_name);
            if(len >= 0 && len < BSP_STORAGE_PHOTO_PATH_SIZE) ++*count;
        }
    }
    if(closedir(dir) != 0) failed = 1;
    return failed ? -1 : 0;
}

int bsp_storage_list_photos(char paths[][BSP_STORAGE_PHOTO_PATH_SIZE], size_t capacity)
{
    size_t count = 0;
    if(!paths && capacity != 0) return -1;
    if(capacity > BSP_STORAGE_MAX_PHOTOS) capacity = BSP_STORAGE_MAX_PHOTOS;
    if(list_disk(SIM_INTERNAL_DISK, paths, capacity, &count) < 0) return -1;
    if(simulator_external_available() &&
       list_disk(SIM_EXTERNAL_DISK, paths, capacity, &count) < 0) return -1;
    if(count > 1) qsort(paths, count, sizeof(paths[0]), photo_cmp_desc);
    return (int)count;
}

static int browser_entry_cmp(const void *a, const void *b)
{
    const bsp_storage_entry_t *left = a, *right = b;
    if(left->is_directory != right->is_directory) return left->is_directory ? -1 : 1;
    return strcmp(left->name, right->name);
}

int bsp_storage_list_directory(bsp_storage_disk_t disk, const char *relative_path,
                               bsp_storage_entry_t *entries, size_t capacity)
{
    const char *root;
    char path[BSP_STORAGE_BROWSER_PATH_SIZE];
    int fd, failed = 0;
    size_t count = 0;
    DIR *dir;
    if(!relative_path || (!entries && capacity) ||
       (disk != BSP_STORAGE_DISK_INTERNAL && disk != BSP_STORAGE_DISK_EXTERNAL) ||
       strlen(relative_path) >= sizeof(path)) return -1;
    root = disk == BSP_STORAGE_DISK_INTERNAL ? SIM_INTERNAL_DISK : SIM_EXTERNAL_DISK;
    strcpy(path, relative_path);
    fd = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if(fd < 0) return -1;
    if(*path) {
        char *part = path;
        for(;;) {
            char *slash = strchr(part, '/');
            int next;
            if(slash) *slash = '\0';
            if(!*part || !strcmp(part, ".") || !strcmp(part, "..")) {
                close(fd);
                return -1;
            }
            next = openat(fd, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            close(fd);
            if(next < 0) return -1;
            fd = next;
            if(!slash) break;
            part = slash + 1;
        }
    }
    dir = fdopendir(fd);
    if(!dir) { close(fd); return -1; }
    for(;;) {
        struct stat st;
        struct dirent *entry;
        errno = 0;
        entry = readdir(dir);
        if(!entry) { if(errno) failed = 1; break; }
        if(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if(fstatat(dirfd(dir), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0) {
            failed = 1; break;
        }
        /* Never expose links or special files as traversable entries. */
        if(!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) continue;
        if(count == capacity || count == BSP_STORAGE_BROWSER_MAX_ENTRIES) continue;
        if(strlen(entry->d_name) >= BSP_STORAGE_BROWSER_NAME_SIZE) continue;
        strcpy(entries[count].name, entry->d_name);
        entries[count++].is_directory = S_ISDIR(st.st_mode);
    }
    if(closedir(dir) != 0) failed = 1;
    if(failed) return -1;
    if(count > 1) qsort(entries, count, sizeof(*entries), browser_entry_cmp);
    return (int)count;
}

int bsp_storage_delete_photo(const char *path)
{
    static const char *prefixes[] = { SIM_INTERNAL_DISK "/photo/", SIM_EXTERNAL_DISK "/photo/" };
    if(!path) return -1;
    for(size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); ++i) {
        size_t len = strlen(prefixes[i]);
        if(strncmp(path, prefixes[i], len) == 0) {
            const char *name = path + len;
            if(*name && strcmp(name, ".") != 0 && strcmp(name, "..") != 0 && !strchr(name, '/'))
                return unlink(path);
            break;
        }
    }
    errno = EINVAL;
    return -1;
}
