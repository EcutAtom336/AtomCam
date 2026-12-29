#include "video_file.h"
#include "app_config.h"
#include "photo_id.h"
#include "storage.h"
#include <components/system.h>
#include <os/os.h>
#include <os/mem.h>
#include <bk_file_utils.h>
#include <bk_filesystem.h>
#include <stdio.h>
#include <string.h>

/* mp4lib uses the SDK VFS, while AtomCam owns its FatFs mounts and hotplug
 * lock. Expose only the two already-open handles, never a second mount of
 * the card. Keep ownership until MP4_close has finished rewriting the header. */
#define ROOT "/atomcam"
#define CLIP ROOT "/clip"
#define CACHE_BYTES 16384u
static struct {
    FIL movie, index;
    char final[32], tmp[32], idx[36];
    unsigned drive, clock_hz;
    unsigned bytes, wait_ms, write_ms, dma, blocks, busy_us;
    WORD mount;
    bool writing, failed, created, indexed;
    void *cache;
    beken_thread_t *owner;
} io;

static int mount_clip(struct bk_filesystem *fs, unsigned long flags, const void *data)
{
    return 0;
}

static int clip_open(struct bk_file *file, const char *path, int flags)
{
    if (!io.owner || io.owner != rtos_get_current_thread()) return -1;
    if (!strcmp(path, "/clip")) file->f_data = &io.movie;
    else if (!strcmp(path, "/clip.idx") && io.indexed) file->f_data = &io.index;
    else return -1;
    return 0;
}

static int clip_close(struct bk_file *file) { return 0; }
static int clip_unlink(struct bk_filesystem *fs, const char *path)
{
    /* Only video_file_close removes staging files, after checking mount ID. */
    return strcmp(path, "/clip.idx") ? -1 : 0;
}

static ssize_t clip_read(struct bk_file *file, void *data, size_t bytes)
{
    UINT got = 0;
    if (io.failed || !atomcam_storage_acquire()) return -1;
    FRESULT rc = f_read(file->f_data, data, bytes, &got);
    atomcam_storage_release();
    if (rc != FR_OK) io.failed = true;
    return io.failed ? -1 : (ssize_t)got;
}

static ssize_t clip_write(struct bk_file *file, const void *data, size_t bytes)
{
    UINT written = 0;
    if (!io.writing || io.failed) return -1;
    uint32_t start = rtos_get_time();
    if (!atomcam_storage_acquire()) { io.failed = true; return -1; }
    uint32_t locked = rtos_get_time();
    io.wait_ms += locked - start;
    /* Photo saves can reset the NAND counters between calls. Sample deltas
     * inside this write's lock, never reset the shared counters here. */
    atomcam_nand_stats_t before = atomcam_nand_stats();
    FRESULT rc = atomcam_storage_write_data(file->f_data, data, bytes, &written);
    atomcam_nand_stats_t after = atomcam_nand_stats();
    atomcam_storage_release();
    io.write_ms += rtos_get_time() - locked;
    io.bytes += written;
    io.dma += after.dma_write_blocks - before.dma_write_blocks;
    io.blocks += after.multi_blocks - before.multi_blocks + after.single_blocks - before.single_blocks;
    io.busy_us += after.data_busy_us - before.data_busy_us + after.stop_busy_us - before.stop_busy_us;
    /* The SDK's VFS wrapper does not reliably propagate short writes. */
    if (rc != FR_OK || written != bytes) io.failed = true;
    return io.failed ? -1 : (ssize_t)written;
}

void video_file_log_io(void)
{
    unsigned speed = io.write_ms ? (unsigned)((uint64_t)io.bytes * 1000 / 1024 / io.write_ms) : 0;
    BK_LOGI("AtomCam video", "REC IO %u: %u KiB/s write=%u lock=%u ms NAND DMA=%u/%u busy=%u ms\r\n",
            io.drive, speed, io.write_ms, io.wait_ms, io.dma, io.blocks, io.busy_us / 1000);
    io.bytes = io.write_ms = io.wait_ms = io.dma = io.blocks = io.busy_us = 0;
}

static off_t clip_seek(struct bk_file *file, off_t offset, int whence)
{
    FIL *fp = file->f_data;
    int64_t pos = offset;
    if (whence == SEEK_CUR) pos += f_tell(fp);
    else if (whence == SEEK_END) pos += f_size(fp);
    else if (whence != SEEK_SET) return -1;
    if (io.failed || pos < 0 || pos > INT32_MAX || (!io.writing && pos > f_size(fp))) return -1;
    if (pos == f_tell(fp)) return pos;
    if (!atomcam_storage_acquire()) return -1;
    FRESULT rc = f_lseek(fp, pos);
    atomcam_storage_release();
    if (rc != FR_OK || f_tell(fp) != pos) io.failed = true;
    return io.failed ? -1 : (off_t)pos;
}

static bool setup(void)
{
    static struct bk_filesystem_ops fs = {.mount = mount_clip};
    static struct bk_file_ops ops = {
        .open = clip_open, .close = clip_close, .read = clip_read, .write = clip_write,
        .lseek = clip_seek, .unlink = clip_unlink,
    };
    static bool registered, mounted;
    if (io.owner) return false;
    if (!registered) registered = !bk_vfs_init() && !bk_register_filesystem("clip", &fs, &ops);
    if (!registered) return false;
    if (!mounted) mounted = !bk_vfs_mount("none", ROOT, "clip", 0, NULL);
    if (!mounted) return false;
    memset(&io, 0, sizeof(io));
    io.owner = rtos_get_current_thread();
    if (!io.owner) return false;
    io.cache = psram_malloc(CACHE_BYTES);
    if (!io.cache) io.owner = NULL;
    return io.cache != NULL;
}

static bool create_files(int preference)
{
    const FATFS *fs;
    unsigned drive = preference != MEDIA_STORAGE_INTERNAL &&
        atomcam_storage_volume(ATOMCAM_STORAGE_EXTERNAL_DRIVE, NULL) == ATOMCAM_VOLUME_MOUNTED
        ? ATOMCAM_STORAGE_EXTERNAL_DRIVE : ATOMCAM_STORAGE_INTERNAL_DRIVE;
    if (atomcam_storage_volume(drive, &fs) != ATOMCAM_VOLUME_MOUNTED) return false;
    io.drive = drive;
    io.clock_hz = atomcam_storage_clock_hz(drive);
    io.mount = fs->id;
    char dir[16];
    snprintf(dir, sizeof(dir), "%u:/photo", drive);
    FRESULT rc = f_mkdir(dir);
    if (rc != FR_OK && rc != FR_EXIST) return false;
    for (;;) {
        unsigned id;
        if (photo_reserve_id(drive, io.mount, dir, &id) != FR_OK) return false;
        snprintf(io.final, sizeof(io.final), "%u:/photo/IMG%05u.MP4", drive, id);
        snprintf(io.tmp, sizeof(io.tmp), "%u:/photo/IMG%05u.TMP", drive, id);
        snprintf(io.idx, sizeof(io.idx), "%s.idx", io.tmp);
        rc = f_stat(io.final, NULL);
        if (rc == FR_OK) continue;
        if (rc != FR_NO_FILE) return false;
        rc = f_open(&io.movie, io.tmp, FA_WRITE | FA_CREATE_NEW);
        if (rc == FR_EXIST) continue;
        if (rc != FR_OK) return false;
        io.created = true;
        io.indexed = f_open(&io.index, io.idx, FA_READ | FA_WRITE | FA_CREATE_NEW) == FR_OK;
        return io.indexed;
    }
}

mp4_t *video_file_create(int preference, unsigned width, unsigned height)
{
    if (!setup()) return NULL;
    io.writing = true;
    mp4_t *mp4 = NULL;
    if (atomcam_storage_acquire()) {
        bool ready = create_files(preference);
        atomcam_storage_release();
        if (ready) MP4_open_output_file_with_index_cache(&mp4, CLIP, io.cache, CACHE_BYTES, MP4_MEM_PSRAM);
    }
    if (mp4 && !io.failed) {
        MP4_set_video(mp4, width, height, 1000.0 / VIDEO_SAMPLE_MS, MP4_CODEC_MJPEG);
        if (!MP4_set_audio(mp4, 1, 16000, 16, MP4_CODEC_AAC)) {
            BK_LOGI("AtomCam video", "REC start %s clock=%u Hz slot=%u ms\r\n",
                    io.final, io.clock_hz, VIDEO_SAMPLE_MS);
            return mp4;
        }
    }
    video_file_close(mp4, false);
    return NULL;
}

mp4_t *video_file_open(const char *path)
{
    if (!setup()) return NULL;
    mp4_t *mp4 = NULL;
    if (atomcam_storage_acquire()) {
        io.created = f_open(&io.movie, path, FA_READ) == FR_OK;
        bool ready = io.created && f_size(&io.movie) <= INT32_MAX;
        if (ready) {
            /* Audio/video sample reads can jump backwards on every frame. */
            io.movie.cltbl = io.cache;
            io.movie.cltbl[0] = CACHE_BYTES / sizeof(DWORD);
            if (f_lseek(&io.movie, CREATE_LINKMAP) != FR_OK) io.movie.cltbl = NULL;
        }
        atomcam_storage_release();
        if (ready) mp4 = MP4_open_input_file(CLIP, 1, MP4_MEM_PSRAM);
    }
    if (!mp4) video_file_close(NULL, false);
    return mp4;
}

bool video_file_close(mp4_t *mp4, bool publish)
{
    int rc = mp4 ? (io.writing ? MP4_close(mp4) : MP4_close_input_file(mp4)) : -1;
    bool ok = !rc && !io.failed;
    if (atomcam_storage_acquire()) {
        if (io.indexed && f_close(&io.index) != FR_OK) ok = false;
        if (io.created && f_close(&io.movie) != FR_OK) ok = false;
        if (io.writing && io.created) {
            const FATFS *fs;
            if (atomcam_storage_volume(io.drive, &fs) != ATOMCAM_VOLUME_MOUNTED || fs->id != io.mount) {
                ok = false;
            } else {
                if (io.indexed) (void)f_unlink(io.idx);
                ok = publish && ok && f_rename(io.tmp, io.final) == FR_OK;
                if (!ok) (void)f_unlink(io.tmp);
            }
        }
        atomcam_storage_release();
    } else ok = false;
    if (io.writing) BK_LOGI("AtomCam video", "%s: %s (MP4=%d)\r\n", io.final, ok ? "saved" : "failed", rc);
    psram_free(io.cache);
    io.owner = NULL;
    return ok;
}
