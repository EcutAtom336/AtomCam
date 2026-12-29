#include "bsp_video.h"
#include "app_config.h"
#include "dvp_stream.h"
#include "video_audio.h"
#include "video_file.h"
#include "photo_jpeg.h"
#include "photo_job.h"
#include "psram_mem_slab.h"
#include <components/system.h>
#include <os/mem.h>
#include <os/os.h>
#include <stdatomic.h>

#define TAG "AtomCam video"
#define QUEUE_DEPTH 24u /* 1.536 s, about 1 MiB at 42 KiB/JPEG */
#define PRESSURE_HIGH 4u
#define PRESSURE_LOW 1u
#define JPEG_WAIT_MS 1500u
/* Leave space for sample tables below mp4lib's 2,000,000,000 byte limit. */
#define MAX_PAYLOAD 1900000000u

typedef struct {
    bsp_camera_frame_t jpeg;
    unsigned size;
    uint32_t queued_at;
    uint8_t aac[VIDEO_AAC_BYTES];
} packet_t;

/* DVP never waits for the mic, filesystem or UI. An epoch also invalidates
 * a copy that was in progress when a recording ended. */
static bsp_camera_frame_t latest;
static unsigned epoch;
static bool accepting;
static struct {
    beken_queue_t queue;
    atomic_bool stop, failed, mic_done, done;
    atomic_uint outstanding; /* submitted pairs, including the active write */
    bool early;
    int preference, width, height;
} rec;

int bsp_video_write(const bsp_camera_frame_t *frame)
{
    uint32_t irq = rtos_enter_critical();
    unsigned session = epoch;
    bool wanted = accepting;
    rtos_exit_critical(irq);
    if (!wanted) return 0;
    if (!frame || !frame->data || !frame->size || frame->size > PHOTO_JPEG_MAX_BYTES) return -1;
    bsp_camera_frame_t copy = *frame;
    copy.data = bk_psram_frame_buffer_malloc(PSRAM_HEAP_ENCODE, frame->size);
    if (!copy.data) return -1;
    os_memcpy(copy.data, frame->data, frame->size);
    irq = rtos_enter_critical();
    if (accepting && epoch == session) {
        bsp_camera_frame_t old = latest;
        latest = copy;
        copy = old;
    }
    rtos_exit_critical(irq);
    bsp_camera_free(&copy);
    return 0;
}

static bsp_camera_frame_t take_jpeg(bool finish)
{
    uint32_t irq = rtos_enter_critical();
    if (finish) accepting = false;
    bsp_camera_frame_t frame = latest;
    latest = (bsp_camera_frame_t){0};
    rtos_exit_critical(irq);
    return frame;
}

static void free_packet(packet_t *p)
{
    bsp_camera_free(&p->jpeg);
    psram_free(p);
}

/* The ADC is the timebase. Each AAC access unit corresponds to exactly one
 * picture. A bounded PSRAM queue absorbs occasional card programming stalls. */
static void capture_audio(beken_thread_arg_t arg)
{
    bool opened = video_mic_open();
    if (!opened) rec.failed = true;
    uint32_t started = rtos_get_time(), last = started;
    unsigned submitted = 0;
    bool first = true, throttled = false;
    /* FDK consumes one full PCM block before its first non-priming AU.
     * Keep that slot's picture; don't pair it with the next ADC block. */
    bsp_camera_frame_t delayed = {0};
    while (!rec.failed) {
        packet_t *p = psram_malloc(sizeof(*p));
        if (!p) { rec.failed = true; break; }
        bool flush = rec.stop;
        p->jpeg = delayed;
        delayed = flush ? (bsp_camera_frame_t){0} : take_jpeg(false);
        int n = video_mic_read(p->aac, flush);
        if (n <= 0) {
            free_packet(p);
            if (n < 0 || rtos_get_time() - last >= JPEG_WAIT_MS) rec.failed = true;
            if (flush) break;
            continue;
        }
        p->size = n;
        if (p->jpeg.data) {
            last = rtos_get_time();
            first = false;
        } else if (rtos_get_time() - last >= JPEG_WAIT_MS) {
            rec.failed = true;
        }
        /* Discard pre-roll until the sensor has actually produced a frame. */
        if (first || rec.failed) { free_packet(p); continue; }
        unsigned pending = atomic_fetch_add(&rec.outstanding, 1);
        if ((!throttled && pending >= PRESSURE_HIGH) || (throttled && pending <= PRESSURE_LOW)) {
            throttled = !throttled;
            dvp_stream_limit_preview(throttled);
            BK_LOGI(TAG, "REC preview /%u pending=%u in=%u elapsed=%u ms\r\n",
                    throttled ? 3u : 1u, pending, submitted, (unsigned)(rtos_get_time() - started));
        }
        p->queued_at = rtos_get_time();
        if (rtos_push_to_queue(&rec.queue, &p, flush ? 1000 : VIDEO_SAMPLE_MS) != BK_OK) {
            atomic_fetch_sub(&rec.outstanding, 1);
            free_packet(p);
            /* No I/O error: end at the last admitted pair. Never skip an
             * audio block and resume with a discontinuous timeline. */
            rec.early = true;
            BK_LOGW(TAG, "REC queue full: in=%u elapsed=%u ms, draining %u pairs\r\n",
                    submitted, (unsigned)(rtos_get_time() - started), (unsigned)rec.outstanding);
            break;
        }
        ++submitted;
    }
    bsp_camera_free(&delayed);
    if (opened) video_mic_close();
    rec.mic_done = true;
    rtos_delete_thread(NULL);
}

static void write_movie(beken_thread_arg_t arg)
{
    mp4_t *mp4 = video_file_create(rec.preference, rec.width, rec.height);
    if (!mp4 || rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY - 1, "video_mic",
                                    capture_audio, 16384, NULL) != BK_OK) {
        rec.failed = rec.mic_done = true;
    }
    unsigned frames = 0, bytes = 0, repeats = 0, worst = 0;
    unsigned window = 0, write_ms = 0, lag = 0;
    bsp_camera_frame_t current = {0};
    for (;;) {
        packet_t *p;
        bool finished = rec.mic_done;
        if (rtos_pop_from_queue(&rec.queue, &p, finished ? BEKEN_NO_WAIT : 100) != BK_OK) {
            if (finished) break;
            continue;
        }
        if (p->jpeg.data) {
            bsp_camera_free(&current);
            current = p->jpeg;
            p->jpeg = (bsp_camera_frame_t){0};
        } else ++repeats;
        if (!rec.failed) {
            uint32_t start = rtos_get_time();
            unsigned queued = start - p->queued_at;
            if (queued > lag) lag = queued;
            if (!current.data || MP4_write_frame(mp4, current.data, current.size) ||
                MP4_write_audio(mp4, p->aac, p->size)) rec.failed = true;
            else {
                ++frames;
                bytes += current.size + p->size;
                if (bytes >= MAX_PAYLOAD) rec.stop = true;
            }
            unsigned ms = rtos_get_time() - start;
            if (ms > worst) worst = ms;
            write_ms += ms;
            if (++window == 32 || frames == 8 || rec.failed) {
                BK_LOGI(TAG, "REC pairs=%u avg=%u B write_avg=%u max=%u lag=%u ms pending=%u\r\n",
                        frames, frames ? bytes / frames : 0, write_ms / window, worst, lag,
                        (unsigned)rec.outstanding);
                video_file_log_io();
                window = write_ms = lag = 0;
            }
        }
        atomic_fetch_sub(&rec.outstanding, 1);
        free_packet(p);
        /* With a backlog, this higher-priority writer can otherwise retake
         * the disk mutex before the waiting snapshot worker runs. */
        if (!rec.failed && atomcam_photo_busy()) rtos_delay_milliseconds(1);
    }
    bsp_camera_free(&current);
    current = take_jpeg(true);
    bsp_camera_free(&current);
    dvp_stream_limit_preview(false);
    if (window) video_file_log_io();
    if (!mp4 || !video_file_close(mp4, frames && !rec.failed)) rec.failed = true;
    BK_LOGI(TAG, "frames=%u repeated=%u bytes=%u max_write=%u ms\r\n", frames, repeats, bytes, worst);
    rec.done = true;
    rtos_delete_thread(NULL);
}

int bsp_video_start(int width, int height)
{
    if (rec.queue || width <= 0 || height <= 0) return -1;
    if (rtos_init_queue(&rec.queue, "movie", sizeof(packet_t *), QUEUE_DEPTH) != BK_OK) return -1;
    rec.width = width;
    rec.height = height;
    rec.preference = app_config.media_storage;
    rec.done = rec.stop = rec.failed = rec.mic_done = false;
    rec.outstanding = 0;
    rec.early = false;
    uint32_t irq = rtos_enter_critical();
    ++epoch;
    accepting = true;
    rtos_exit_critical(irq);
    /* DVP strip IRQs and conversion run on AP0. Give the polling SPI/DMA
     * writer AP1 at the capture priority, above the LVGL refresh task. */
    if (rtos_core1_create_thread(NULL, BEKEN_APPLICATION_PRIORITY - 1, "video_file",
                                 write_movie, 8192, NULL) == BK_OK) return 0;
    bsp_camera_frame_t frame = take_jpeg(true);
    bsp_camera_free(&frame);
    rtos_deinit_queue(&rec.queue);
    rec.queue = NULL;
    return -1;
}

bool bsp_video_is_recording(void)
{
    return rec.queue && !rec.done;
}

void atomcam_video_finish(void)
{
    rec.stop = true;
}

int bsp_video_stop(void)
{
    if (!rec.queue) return -1;
    atomcam_video_finish();
    while (!rec.done) rtos_delay_milliseconds(5);
    rtos_deinit_queue(&rec.queue);
    rec.queue = NULL;
    if (rec.failed) return -1;
    return rec.early ? BSP_VIDEO_SAVED_EARLY : 0;
}
