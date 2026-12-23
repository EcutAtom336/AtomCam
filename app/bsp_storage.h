#ifndef BSP_STORAGE_H
#define BSP_STORAGE_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

/* Classify by extension, independently of the decoder. */
static inline bool bsp_storage_is_video(const char * path)
{
    const char * ext = path ? strrchr(path, '.') : NULL;
    return ext && (!strcasecmp(ext, ".mp4") || !strcasecmp(ext, ".mpeg") ||
                   !strcasecmp(ext, ".mpg"));
}

/* Path capacity includes the terminating NUL; paths that do not fit are skipped. */
#define BSP_STORAGE_PHOTO_PATH_SIZE 256
#define BSP_STORAGE_MAX_PHOTOS 256

/* Call once at startup before settings or media access. The simulator creates
 * both disk roots once; a real BSP validates its required internal mount.
 * Returns 0 on success, -1 if required internal storage is unavailable. */
int bsp_storage_init(void);

/* Capacity queries are independent of media enumeration. Request any nonempty
 * combination of these flags: request both totals on settings entry, and a
 * disk's free space only when its selected row is activated. No query is implicit. */
#define BSP_STORAGE_INTERNAL_TOTAL (1u << 0)
#define BSP_STORAGE_INTERNAL_FREE  (1u << 1)
#define BSP_STORAGE_EXTERNAL_TOTAL (1u << 2)
#define BSP_STORAGE_EXTERNAL_FREE  (1u << 3)

typedef enum {
    BSP_STORAGE_CAPACITY_NOT_REQUESTED = 0,
    BSP_STORAGE_CAPACITY_OK,
    BSP_STORAGE_CAPACITY_UNAVAILABLE, /* external disk absent */
    BSP_STORAGE_CAPACITY_ERROR
} bsp_storage_capacity_status_t;

typedef struct {
    bsp_storage_capacity_status_t status;
    uint64_t bytes; /* valid only when status is OK; otherwise zero */
} bsp_storage_capacity_value_t;

typedef struct {
    bsp_storage_capacity_value_t internal_total, internal_free;
    bsp_storage_capacity_value_t external_total, external_free;
} bsp_storage_capacity_result_t;

/* Starts one asynchronous snapshot; returns 0 on acceptance, -1 on invalid
 * flags, a busy query, or worker creation failure. At most one query is active.
 * Call again after completion to refresh, including after media changes. No
 * caller-owned memory is retained. Neither request nor poll waits for disk IO.
 * A new accepted request replaces the previous result. */
int bsp_storage_capacity_request(unsigned flags);

/* Returns 1 and copies the completed result, 0 while pending (also on transient
 * lock contention), or -1 for NULL output / no accepted request. Unrequested
 * fields are NOT_REQUESTED with zero bytes. Poll never starts work. Results
 * remain available until the next accepted request. */
int bsp_storage_capacity_poll(bsp_storage_capacity_result_t *result);

/* Enumerate media from available disks into up to capacity entries
 * (at most BSP_STORAGE_MAX_PHOTOS).
 * Matching .bmp, .jpg, .jpeg, .png, .mp4, .mpeg and .mpg extensions are
 * case-insensitive. The
 * first entries encountered that fit are sorted by full path, descending,
 * using strcmp. Returns the count, or -1 on directory/read/close error.
 * A NULL paths pointer is permitted only when capacity is zero.
 */
int bsp_storage_list_photos(char paths[][BSP_STORAGE_PHOTO_PATH_SIZE], size_t capacity);

/* Browser paths are relative to a selected disk, with an empty string for
 * its root. Components must not be empty, dot, dot-dot or symbolic links.
 * Enumeration is synchronous; entries are sorted by name, directories first.
 * At most capacity entries are returned (additional entries are omitted).
 * On any error returns -1 and the output must be discarded. */
#define BSP_STORAGE_BROWSER_PATH_SIZE 1024
#define BSP_STORAGE_BROWSER_NAME_SIZE 256
#define BSP_STORAGE_BROWSER_MAX_ENTRIES 256

typedef enum {
    BSP_STORAGE_DISK_INTERNAL = 0,
    BSP_STORAGE_DISK_EXTERNAL = 1
} bsp_storage_disk_t;

typedef struct {
    char name[BSP_STORAGE_BROWSER_NAME_SIZE];
    bool is_directory;
} bsp_storage_entry_t;

int bsp_storage_list_directory(bsp_storage_disk_t disk, const char *relative_path,
                               bsp_storage_entry_t *entries, size_t capacity);

/* Delete the given path. Returns 0 on success, -1 on failure. */
int bsp_storage_delete_photo(const char * path);

#endif
