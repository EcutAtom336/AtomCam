#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "atomcam_ffconf.h"
#include "ff.h"

/* Standalone diagnostics; no UI or mounted volumes. */
void atomcam_spi1_scope(void);
void atomcam_nand_read_diag(void);

#define ATOMCAM_STORAGE_INTERNAL "0:"
#define ATOMCAM_STORAGE_EXTERNAL "1:"
#define ATOMCAM_STORAGE_INTERNAL_DRIVE 0u
#define ATOMCAM_STORAGE_EXTERNAL_DRIVE 1u

typedef enum {
    ATOMCAM_TF_UNAVAILABLE,
    ATOMCAM_TF_NOT_INSERTED,
    ATOMCAM_TF_MOUNTED,
    ATOMCAM_TF_MOUNT_FAILED,
    ATOMCAM_TF_NEEDS_FORMAT,
    ATOMCAM_TF_DETECT_UNSTABLE,
} atomcam_tf_boot_status_t;

typedef struct {
    bool internal_mounted;
    atomcam_tf_boot_status_t tf;
    /* Selected data clocks, derived from the configured dividers, not measured.
     * Zero means no active clock passed the read probe. */
    uint32_t internal_clock_hz;
    uint32_t tf_clock_hz;
} atomcam_storage_boot_result_t;

/* Probe/mount both volumes, then start the TF hotplug monitor. No media writes. */
atomcam_storage_boot_result_t atomcam_storage_boot(void);
/* Hardware check only: retry the internal volume without restarting TF monitoring. */
bool atomcam_storage_retry_internal(uint32_t *clock_hz);

typedef enum {
    ATOMCAM_TF_FORMAT_IDLE, ATOMCAM_TF_FORMAT_OFFERED, ATOMCAM_TF_FORMAT_QUEUED,
    ATOMCAM_TF_FORMAT_RUNNING, ATOMCAM_TF_FORMAT_DONE, ATOMCAM_TF_FORMAT_FAILED,
} atomcam_tf_format_state_t;

/* Compare the full token when confirming, not just its display state. */
uint32_t atomcam_tf_format_snapshot(void);
static inline atomcam_tf_format_state_t atomcam_tf_format_state(uint32_t token)
{
    return (atomcam_tf_format_state_t)(token & 7u);
}
/* Destructive: call only after explicit on-device confirmation. Nonblocking. */
bool atomcam_tf_format_request(uint32_t token);

/* Hold this non-recursive lock around FatFs calls on either volume (AP task
 * context only; may block). Release it only after successful acquire.
 * A TF removal invalidates open handles; reopen files after reinsertion. */
bool atomcam_storage_acquire(void);
/* Bounded wait for background jobs; same ownership rules as acquire. */
bool atomcam_storage_acquire_timeout(uint32_t timeout_ms);

/* Successful begin holds the lock. Release to cancel or commit before reset-only sleep. */
bool atomcam_storage_sleep_begin(void);
bool atomcam_storage_sleep_commit(void);

/* Boot UI only. A nonzero LUN count leaves the disk mutex held until
 * the same task stops USB and calls usb_end. No open files are allowed. */
unsigned atomcam_storage_usb_begin(void);
atomcam_storage_boot_result_t atomcam_storage_usb_end(unsigned luns);
bool atomcam_storage_try_acquire(void);
/* Arm a cooperative I/O deadline while holding the lock; release clears it.
 * An already-running sector transfer finishes or hits its driver timeout. */
void atomcam_storage_limit_io(uint32_t started_ms, uint32_t budget_ms);
void atomcam_storage_release(void);

/* Log both drives without issuing media I/O. Hold the storage lock. */
void atomcam_storage_log_status(void);
/* Selected clock, not a measured rate. Caller holds the storage lock. */
uint32_t atomcam_storage_clock_hz(unsigned drive);

/* Per-operation counters, accessed only under the storage lock. */
typedef struct {
    uint32_t cmd17, cmd18, read_multi_blocks;
    uint32_t cmd24, cmd25, single_blocks, multi_blocks, dma_write_blocks;
    uint32_t acmd23, data_busy_us, stop_busy_us, max_busy_us;
    unsigned waits[6]; /* <100, <500, <1000, <5000, <20000, >=20000 us */
} atomcam_nand_stats_t;
#if ATOMCAM_TF_EDGE_DIAG
/* Caller holds the storage lock. Only step down from the mounted clock. */
enum { ATOMCAM_TF_RATES = 5, ATOMCAM_TF_PASSES = 10 };
unsigned atomcam_tf_bench_edge(void);
bool atomcam_tf_bench_select(unsigned edge);
bool atomcam_tf_bench_probe(uint32_t hz, unsigned edge);
bool atomcam_tf_bench_mode(bool high);
bool atomcam_tf_bench_restore(uint32_t hz, bool restore_high, unsigned edge);
uint32_t atomcam_tf_bench_rate(unsigned index);
bool atomcam_tf_bench_set(uint32_t hz);
#else
enum { ATOMCAM_TF_PASSES = 8 };
#endif
/* Photo, movie and F3 payload, under storage lock. Allow direct NAND CMD25 DMA. */
FRESULT atomcam_storage_write_data(FIL *file, const void *src, UINT bytes, UINT *written);
void atomcam_nand_stats_reset(void);
atomcam_nand_stats_t atomcam_nand_stats(void);

typedef enum {
    ATOMCAM_VOLUME_ERROR,
    ATOMCAM_VOLUME_ABSENT, /* TF not inserted or removal detected */
    ATOMCAM_VOLUME_MOUNTED,
} atomcam_storage_volume_status_t;

/* Call while holding the storage lock, using an ATOMCAM_STORAGE_*_DRIVE ID.
 * If fs is non-NULL, sets *fs to the mounted FatFs object (read-only), or
 * NULL if not mounted. Only use it while holding the lock. Never mounts. */
atomcam_storage_volume_status_t atomcam_storage_volume(unsigned drive, const FATFS **fs);
