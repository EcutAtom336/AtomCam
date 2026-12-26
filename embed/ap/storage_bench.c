#include "storage_bench.h"
#include "storage.h"
#include <components/system.h>
#include <driver/aon_rtc.h>
#include <os/mem.h>
#include <os/os.h>
#include <stdlib.h>
#include <string.h>

#define TAG "IOBench"
#define MIB (1024u * 1024u)
#define FILE_BYTES (4u * MIB)
#define MAX_BLOCK (256u * 1024u)

static int status;
static bool cancel;

int storage_bench_status(void) { return __atomic_load_n(&status, __ATOMIC_ACQUIRE); }
void storage_bench_cancel(void) { __atomic_store_n(&cancel, true, __ATOMIC_RELEASE); }
static bool cancelled(void) { return __atomic_load_n(&cancel, __ATOMIC_ACQUIRE); }
static uint32_t now_us(void) { return (uint32_t)bk_aon_rtc_get_us(); }

static int compare_us(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static unsigned rate(uint32_t us)
{
    return us ? (unsigned)((FILE_BYTES / 1024u) * 1000000ULL / us) : 0;
}

/* Caller owns the storage lock. Never truncate or remove a pre-existing file. */
static int run_pass(unsigned drive, unsigned pass, uint8_t *data, uint32_t *latency)
{
    static const unsigned sizes[] = {4, 16, 32, 64, 128, 256, 128, 128};
    _Static_assert(sizeof(sizes) / sizeof(sizes[0]) == BENCH_PASSES, "pass count");
    const unsigned block = sizes[pass] * 1024u, count = FILE_BYTES / block;
    const bool periodic = pass == 6, expand = pass == 7;
    const char *path = drive ? "1:/ACBENCH.TMP" : "0:/ACBENCH.TMP";
    FIL file;
    BK_LOGI(TAG, "%s pass=%u block=%u KiB sync=%s alloc=%s\r\n", path, pass + 1,
            sizes[pass], periodic ? "1MiB" : "end", expand ? "contiguous" : "grow");
    FRESULT ret = f_open(&file, path, FA_CREATE_NEW | FA_WRITE | FA_READ);
    if (ret != FR_OK) {
        BK_LOGE(TAG, "create %s failed FR=%d (existing files preserved)\r\n", path, ret);
        return BENCH_FAILED;
    }
    int result = BENCH_FAILED;
    const char *stage = "expand";
    uint32_t start = now_us(), alloc_us = 0, sync_us = 0, max_sync = 0;
    if (expand) {
        ret = f_expand(&file, FILE_BYTES, 1);
        if (ret != FR_OK) goto cleanup;
        alloc_us = now_us() - start;
    }
    atomcam_nand_stats_reset();
    uint32_t write_us = 0;
    start = now_us();
    for (unsigned i = 0; i < count; ++i) {
        if (cancelled()) goto cleanup;
        UINT n;
        stage = "write";
        for (unsigned offset = 0; offset < block; offset += 512) {
            uint32_t marker = i * block + offset;
            memcpy(data + offset, &marker, sizeof(marker));
        }
        uint32_t t = now_us();
        ret = f_write(&file, data, block, &n);
        latency[i] = now_us() - t;
        write_us += latency[i];
        if (ret != FR_OK || n != block) goto cleanup;
        if (i + 1 == count || (periodic && ((i + 1) * block) % MIB == 0)) {
            stage = "sync";
            t = now_us();
            ret = f_sync(&file);
            uint32_t dt = now_us() - t;
            if (ret != FR_OK) goto cleanup;
            sync_us += dt;
            if (dt > max_sync) max_sync = dt;
        }
    }
    uint32_t elapsed = now_us() - start;
    qsort(latency, count, sizeof(*latency), compare_us);
    BK_LOGI(TAG, "write=%u KiB/s incl sync; raw=%u KiB/s; alloc=%u sync_total/max=%u/%u us\r\n",
            rate(elapsed), rate(write_us), (unsigned)alloc_us, (unsigned)sync_us, (unsigned)max_sync);
    BK_LOGI(TAG, "write us avg/p95/p99/max=%u/%u/%u/%u\r\n",
            (unsigned)(write_us / count), (unsigned)latency[(count * 95 - 1) / 100],
            (unsigned)latency[(count * 99 - 1) / 100], (unsigned)latency[count - 1]);
    if (!drive) {
        atomcam_nand_stats_t s = atomcam_nand_stats();
        BK_LOGI(TAG, "CMD24/25=%u/%u multi_blocks=%u busy us data/stop/max=%u/%u/%u\r\n",
                (unsigned)s.cmd24, (unsigned)s.cmd25, (unsigned)s.multi_blocks,
                (unsigned)s.data_busy_us, (unsigned)s.stop_busy_us, (unsigned)s.max_busy_us);
    }
    stage = "seek";
    ret = f_lseek(&file, 0);
    if (ret != FR_OK) goto cleanup;
    stage = "read/check";
    atomcam_nand_stats_reset();
    uint32_t read_us = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (cancelled()) goto cleanup;
        UINT n;
        uint32_t t = now_us();
        ret = f_read(&file, data, block, &n);
        read_us += now_us() - t;
        if (ret != FR_OK || n != block) goto cleanup;
        for (unsigned offset = 0; offset < block; offset += 512) {
            uint32_t marker = i * block + offset;
            if (memcmp(data + offset, &marker, sizeof(marker))) goto cleanup;
        }
    }
    BK_LOGI(TAG, "read=%u KiB/s\r\n", rate(read_us));
    if (!drive) {
        atomcam_nand_stats_t s = atomcam_nand_stats();
        BK_LOGI(TAG, "CMD17/18=%u/%u read_multi_blocks=%u\r\n",
                (unsigned)s.cmd17, (unsigned)s.cmd18, (unsigned)s.read_multi_blocks);
    }
    result = BENCH_DONE;
cleanup:
    if (cancelled()) result = BENCH_CANCELLED;
    if (result == BENCH_FAILED) BK_LOGE(TAG, "%s failed/short transfer FR=%d\r\n", stage, ret);
    FRESULT closed = f_close(&file);
    if (atomcam_storage_volume(drive, NULL) != ATOMCAM_VOLUME_MOUNTED ||
        f_unlink(path) != FR_OK || closed != FR_OK) {
        BK_LOGE(TAG, "cleanup error; check %s\r\n", path);
        return BENCH_FAILED;
    }
    return result;
}

static void worker(beken_thread_arg_t arg)
{
    unsigned drive = (unsigned)(uintptr_t)arg;
    int result = BENCH_FAILED;
    uint8_t *buffer = psram_malloc(MAX_BLOCK + 31u);
    uint32_t *latency = os_malloc((FILE_BYTES / 4096u) * sizeof(*latency));
    if (!buffer || !latency || !atomcam_storage_acquire()) {
        BK_LOGE(TAG, "allocation or storage lock failed\r\n");
        goto done;
    }
    uint8_t *data = (uint8_t *)(((uintptr_t)buffer + 31u) & ~(uintptr_t)31u);
    memset(data, 0xa5, MAX_BLOCK);
    FATFS *fs;
    DWORD clusters;
    if (atomcam_storage_volume(drive, NULL) != ATOMCAM_VOLUME_MOUNTED ||
        f_getfree(drive ? "1:" : "0:", &clusters, &fs) != FR_OK ||
        (uint64_t)clusters * fs->csize * 512u < FILE_BYTES + MIB) {
        BK_LOGE(TAG, "%u: not mounted or less than 5 MiB free\r\n", drive);
    } else {
        for (unsigned i = 0; i < BENCH_PASSES; ++i) {
            if (cancelled()) { result = BENCH_CANCELLED; break; }
            __atomic_store_n(&status, (int)i + 1, __ATOMIC_RELEASE);
            result = run_pass(drive, i, data, latency);
            if (result != BENCH_DONE) break;
        }
    }
    atomcam_storage_release();
done:
    if (buffer) psram_free(buffer);
    if (latency) os_free(latency);
    BK_LOGI(TAG, "%u: %s\r\n", drive, result == BENCH_DONE ? "done" :
            result == BENCH_CANCELLED ? "cancelled" : "failed");
    __atomic_store_n(&status, result, __ATOMIC_RELEASE);
    rtos_delete_thread(NULL);
}

void storage_bench_start(unsigned drive)
{
    __atomic_store_n(&cancel, false, __ATOMIC_RELEASE);
    __atomic_store_n(&status, 1, __ATOMIC_RELEASE);
    if (rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "io_bench", worker,
                           8192, (void *)(uintptr_t)drive) != BK_OK)
        __atomic_store_n(&status, BENCH_FAILED, __ATOMIC_RELEASE);
}
