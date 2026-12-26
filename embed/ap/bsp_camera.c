#include "bsp_camera.h"
#include "atomcam_gc2145.h"
#include "photo_jpeg.h"
#include "photo_pixels.h"
#include "yuv_buf_hal.h"

#include <components/system.h>
#include <driver/gpio.h>
#include <driver/pwr_clk.h>
#include <driver/yuv_buf.h>
#include <os/os.h>
#if CONFIG_CACHE_ENABLE
#include "cache.h"
#endif
#include "frame_buffer.h"
#include "gpio_driver.h"
#include "psram_mem_slab.h"
#include "sys_driver.h"

#if !CONFIG_YUV_BUF
#error "AtomCam camera requires CONFIG_YUV_BUF"
#endif

#define TAG "AtomCam camera"
#define WIDTH ATOMCAM_GC2145_WIDTH
#define HEIGHT ATOMCAM_GC2145_HEIGHT
#define PIXELS (WIDTH * HEIGHT)
#define RAW_BYTES (PIXELS * 2u)
#define CACHE_LINE_BYTES 32u /* frame_buffer_display_malloc uses 32-byte alignment. */
#define VIEW_W 320u
#define VIEW_H 240u
#define VIEW_BYTES (VIEW_W * VIEW_H * 2u)
_Static_assert(WIDTH == VIEW_W * 5 && HEIGHT == VIEW_H * 5, "5:1 LCD preview");
#define WAIT_MS 1500u
#define RAW_CANARY UINT32_C(0xf1ad02f7)

_Static_assert(WIDTH % 16u == 0 && HEIGHT % 8u == 0, "BK YUV buffer uses 8px blocks");
_Static_assert(RAW_BYTES % CACHE_LINE_BYTES == 0, "DMA spans whole cache lines");

static const struct {
    gpio_id_t gpio;
    gpio_dev_t function;
} dvp_inputs[] = {
    {GPIO_29, GPIO_DEV_JPEG_PCLK}, {GPIO_30, GPIO_DEV_JPEG_HSYNC},
    {GPIO_31, GPIO_DEV_JPEG_VSYNC},
    {GPIO_32, GPIO_DEV_JPEG_PXDATA0}, {GPIO_33, GPIO_DEV_JPEG_PXDATA1},
    {GPIO_34, GPIO_DEV_JPEG_PXDATA2}, {GPIO_35, GPIO_DEV_JPEG_PXDATA3},
    {GPIO_36, GPIO_DEV_JPEG_PXDATA4}, {GPIO_37, GPIO_DEV_JPEG_PXDATA5},
    {GPIO_38, GPIO_DEV_JPEG_PXDATA6}, {GPIO_39, GPIO_DEV_JPEG_PXDATA7},
};

/* Control and buffer handoffs use short SDK SMP critical sections. No heap,
 * conversion or blocking waits inside these sections or the hardware ISR. */
static struct {
    frame_buffer_t *raw; /* Only one UXGA slot fits in the display slab. */
    beken_semaphore_t encoded;
    const uint8_t *encode_src;
    frame_buffer_t *encode_result;
    beken_semaphore_t wake;
    beken_semaphore_t joined;
    uint8_t *latest;
    uint32_t generation;
    bool requested;
    bool quit;
    bool fault;
    bool initialized;
    bool fresh_requested;
    bool pending;
    bool frozen;       /* EOF stopped DMA for the shutter. */
    bool shutter_ready;
    bool borrowed;     /* UI or save worker owns the frozen slot. */
    unsigned discard;
    unsigned mapped;
    unsigned eof_count, error_count, view_count;
} cam;

static void dvp_done(yuv_buf_unit_t unit, void *arg)
{
    (void)unit;
    (void)arg;
    uint32_t irq = rtos_enter_critical();
    ++cam.eof_count;
    if (cam.discard) {
        --cam.discard;
        rtos_exit_critical(irq);
        return;
    }
    if (cam.frozen) {
        rtos_exit_critical(irq);
        return;
    }
    if (cam.fresh_requested && cam.requested) {
        /* Clear the SDK VSYNC restart latch before the next active line. */
        (void)bk_yuv_buf_start(UNKNOW_MODE);
        (void)bk_yuv_buf_stop(YUV_MODE);
        cam.frozen = true;
        cam.fresh_requested = false;
    }
    cam.pending = true;
    rtos_exit_critical(irq);
    (void)rtos_set_semaphore(&cam.wake);
}

static void dvp_error(yuv_buf_unit_t unit, void *arg)
{
    (void)unit;
    (void)arg;
    uint32_t irq = rtos_enter_critical();
    if (cam.frozen && !cam.pending) {
        rtos_exit_critical(irq);
        return;
    }
    if (cam.frozen) cam.fresh_requested = true; /* Retry a faulty shutter EOF. */
    ++cam.error_count;
    cam.pending = false;
    cam.discard = 1;
    rtos_exit_critical(irq);
}

static const yuv_buf_config_t preview_config = {
    .work_mode = YUV_MODE,
    .mclk_div = YUV_MCLK_DIV_3,
    .x_pixel = WIDTH / 8u,
    .y_pixel = HEIGHT / 8u,
    .yuv_mode_cfg = {YUV_FORMAT_YUYV, SYNC_HIGH_LEVEL, SYNC_HIGH_LEVEL},
};

static void dvp_pause(void)
{
    /* The SDK ISR toggles YUV_MODE on VSYNC. Both the ISR and this worker
     * run on CPU0, so mask the source before stopping and resetting YUV.
     * In this SDK start(UNKNOW_MODE) only clears the driver's mode latch.
     * stop(YUV_MODE) does not clear it: without this, a VSYNC on the next
     * init could re-enable capture before our PSRAM base is set. */
    sys_drv_int_group2_disable(YUV_BUF_INTERRUPT_CTRL_BIT);
    (void)bk_yuv_buf_start(UNKNOW_MODE);
    (void)bk_yuv_buf_stop(YUV_MODE);
}

static void dvp_stop(void)
{
    dvp_pause();
    photo_encoder_close();
    (void)bk_yuv_buf_deinit();
    frame_buffer_display_free(cam.raw);
    cam.raw = NULL;
}

static bk_err_t dvp_start(void)
{
    /* EOF is not proof of a DMA write. Mark the raw buffer before enabling
     * the receiver so a short/empty frame is not mistaken for green pixels. */
    cam.raw = frame_buffer_display_malloc(RAW_BYTES);
    if (!cam.raw) return BK_ERR_NO_MEM;
    uint32_t *words = (uint32_t *)cam.raw->frame;
    for (size_t j = 0; j < RAW_BYTES / sizeof(*words); ++j) words[j] = RAW_CANARY;
#if CONFIG_CACHE_ENABLE
    flush_dcache(words, RAW_BYTES);
#endif
    if (!photo_encoder_open()) BK_LOGW(TAG, "JPEG unavailable, will retry on shutter\r\n");
    bk_err_t ret = bk_yuv_buf_init(&preview_config);
    if (ret != BK_OK) {
        photo_encoder_close();
        frame_buffer_display_free(cam.raw);
        cam.raw = NULL;
        return ret;
    }

    cam.pending = cam.frozen = false;
    cam.discard = 2; /* Enabling the receiver may catch the sensor mid-frame. */
    cam.eof_count = cam.error_count = 0;

    ret = bk_yuv_buf_set_em_base_addr((uint32_t)(uintptr_t)cam.raw->frame);
    if (ret == BK_OK) ret = bk_yuv_buf_register_isr(YUV_BUF_SEN_RESL, dvp_error, NULL);
    if (ret == BK_OK) ret = bk_yuv_buf_register_isr(YUV_BUF_FULL, dvp_error, NULL);
    if (ret == BK_OK) ret = bk_yuv_buf_register_isr(YUV_BUF_YUV_ARV, dvp_done, NULL);
    if (ret == BK_OK) ret = bk_yuv_buf_start(YUV_MODE);
    if (ret != BK_OK) dvp_stop();
    return ret;
}

static bool raw_frame_valid(const uint8_t *data)
{
    const uint32_t *words = (const uint32_t *)data;
    const size_t stride = WIDTH / 2u;
    uint32_t any = 0, all = UINT32_MAX;
    unsigned untouched = 0;
    /* Include the tail: a short DMA transfer may still fill the first lines. */
    static const unsigned rows[] = {0, HEIGHT / 4u, HEIGHT / 2u, HEIGHT * 3u / 4u, HEIGHT - 1u};
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
        const uint32_t *line = &words[rows[i] * stride];
        for (unsigned j = 0; j < 3; ++j) {
            uint32_t sample = line[j * (stride - 1u) / 2u];
            any |= sample;
            all &= sample;
            if (sample == RAW_CANARY) ++untouched;
        }
    }
    /* A lone word can match by chance, but an unwritten span leaves several. */
    /* The BK7258 raw PSRAM words on AtomCam are Cb,Y0,Cr,Y1 in
     * ascending addresses, despite the sensor/bus mode being YUYV. */
    const uint32_t chroma = UINT32_C(0x00ff00ff);
    return untouched < 2 && (any & chroma) != 0 && (all & chroma) != chroma;
}

static void log_frame_error(const char *message)
{
    uint32_t irq = rtos_enter_critical();
    unsigned eof = cam.eof_count, errors = cam.error_count;
    rtos_exit_critical(irq);
    BK_LOGW(TAG, "%s: eof=%u err=%u\r\n", message, eof, errors);
}

/* Only the CPU0 worker touches YUV_BUF. The save worker holds the storage
 * lock and retains the source until this synchronous handoff completes. */
frame_buffer_t *photo_jpeg_encode(const bsp_camera_frame_t *frame)
{
    if (!cam.initialized || !frame || !frame->data || frame->width != WIDTH || frame->height != HEIGHT ||
        frame->size < RAW_BYTES || ((uintptr_t)frame->data & 3)) return NULL;
    uint32_t irq = rtos_enter_critical();
    cam.encode_src = frame->data;
    rtos_exit_critical(irq);
    (void)rtos_set_semaphore(&cam.wake);
    (void)rtos_get_semaphore(&cam.encoded, BEKEN_WAIT_FOREVER);
    return cam.encode_result;
}

/* Keep only an LCD-sized preview, never a second full-resolution copy.
 * Select the centre of each 5x5 cell; share chroma within each output pair. */
static void sample_view(uint8_t *dst, const uint8_t *src)
{
    for (unsigned y = 0; y < VIEW_H; ++y) {
        const uint8_t *row = src + (5 * y + 2) * WIDTH * 2;
        camera_sample_row_5x(dst + y * VIEW_W * 2, row, VIEW_W);
    }
}

static bk_err_t dvp_resume(void)
{
    /* Reconfigure only YUV_BUF registers. Keep clocks, ISRs, DMA allocation
     * and JPEG tables live. No VSYNC may see the HAL's default PSRAM base. */
    yuv_buf_hal_t hal;
    if (yuv_buf_hal_init(&hal) != BK_OK) return BK_FAIL;
    yuv_buf_hal_set_global_ctrl(&hal);
    if (yuv_buf_hal_set_yuv_mode_config(&hal, &preview_config) != BK_OK) return BK_FAIL;
    cam.pending = cam.frozen = false;
    cam.discard = 1; /* Only the partial frame overlapping the switch. */
    cam.eof_count = cam.error_count = 0;
    if (bk_yuv_buf_set_em_base_addr((uintptr_t)cam.raw->frame) != BK_OK) return BK_FAIL;
    yuv_buf_hal_clear_interrupt_status(&hal, yuv_buf_hal_get_interrupt_status(&hal));
    if (bk_yuv_buf_start(YUV_MODE) != BK_OK) return BK_FAIL;
    sys_drv_int_group2_enable(YUV_BUF_INTERRUPT_CTRL_BIT);
    return BK_OK;
}

static void camera_worker(beken_thread_arg_t arg)
{
    (void)arg;
    bool running = false, waiting_for_frame = false;
    bool restarted = false, logged_bad_frame = false;
    uint32_t stream_generation = 0, started_at = 0;
    uint8_t *spare = NULL;
    uint32_t stats_at = 0;
    unsigned last_eof = 0, last_views = 0;

    for (;;) {
        uint32_t irq = rtos_enter_critical();
        bool quit = cam.quit;
        bool requested = cam.requested && !cam.fault && !quit;
        uint32_t generation = cam.generation;
        const uint8_t *src = cam.encode_src;
        cam.encode_src = NULL;
        rtos_exit_critical(irq);

        if (src) {
            dvp_pause();
            cam.encode_result = photo_encoder_prepare(src);
            if (cam.encode_result && !photo_encoder_run(src, cam.encode_result)) {
                frame_buffer_encode_free(cam.encode_result);
                cam.encode_result = NULL;
            }
            (void)rtos_set_semaphore(&cam.encoded);
            continue;
        }

        /* A stopped viewfinder must not free a shutter frame still waiting
         * for storage preparation or being handed to the JPEG worker. */
        irq = rtos_enter_critical();
        bool held = cam.borrowed || cam.shutter_ready;
        bool resume = cam.frozen && !cam.pending && !held;
        rtos_exit_critical(irq);
        if (held) {
            (void)rtos_get_semaphore(&cam.wake, BEKEN_WAIT_FOREVER);
            continue;
        }
        if (running && requested && stream_generation == generation && resume) {
            dvp_pause();
            if (dvp_resume() == BK_OK) {
                started_at = rtos_get_time();
                waiting_for_frame = true;
                restarted = logged_bad_frame = false;
            } else {
                dvp_stop();
                running = false;
            }
        }

        if (running && (!requested || stream_generation != generation)) {
            dvp_stop();
            running = false;
        }
        if (quit) break;

        if (requested && !running) {
            if (generation != stream_generation) restarted = false;
            bk_err_t ret = dvp_start();
            if (ret == BK_OK) {
                running = true;
                stream_generation = generation;
                waiting_for_frame = true;
                logged_bad_frame = false;
                started_at = rtos_get_time();
            } else {
                irq = rtos_enter_critical();
                if (cam.generation == generation) cam.fault = true;
                rtos_exit_critical(irq);
                BK_LOGE(TAG, "DVP start failed: %d\r\n", (int)ret);
            }
        }

        if (running && waiting_for_frame && rtos_get_time() - started_at >= WAIT_MS) {
            log_frame_error("No usable DVP frame; check GC2145 PCLK/sync/data");
            if (!restarted) {
                /* One controlled receiver restart without arming DMA on a
                 * stale buffer. Do not enter a continuous reset loop. */
                restarted = true;
                dvp_stop();
                running = false;
                continue;
            }
            waiting_for_frame = false;
        }

        irq = rtos_enter_critical();
        bool pending = running && cam.pending;
        bool frozen = cam.frozen;
        cam.pending = false;
        rtos_exit_critical(irq);
        if (!pending) {
            (void)rtos_get_semaphore(&cam.wake, running ? WAIT_MS : BEKEN_WAIT_FOREVER);
            continue;
        }

        const uint8_t *data = cam.raw->frame;
#if CONFIG_CACHE_ENABLE
        flush_dcache(cam.raw->frame, RAW_BYTES);
#endif
        bool valid = raw_frame_valid(data);
        if (valid) {
            if (waiting_for_frame) {
                stats_at = rtos_get_time();
                irq = rtos_enter_critical();
                last_eof = cam.eof_count;
                last_views = cam.view_count;
                rtos_exit_critical(irq);
                BK_LOGI(TAG, "DVP first valid frame in %u ms\r\n", (unsigned)(rtos_get_time() - started_at));
            }
            waiting_for_frame = logged_bad_frame = false;
            if (!frozen) {
                if (!spare) spare = bk_psram_frame_buffer_malloc(PSRAM_HEAP_YUV, VIEW_BYTES);
                if (spare) sample_view(spare, data);
            }
        } else if (!logged_bad_frame) {
            logged_bad_frame = true;
            log_frame_error("Rejected DVP frame");
        }

        irq = rtos_enter_critical();
        if (cam.requested && !cam.quit && cam.generation == stream_generation) {
            if (frozen) {
                if (valid && !cam.fresh_requested) cam.shutter_ready = true;
                else cam.fresh_requested = true;
            } else if (valid && spare && !cam.fresh_requested && !cam.frozen && !cam.pending) {
                uint8_t *previous = cam.latest;
                cam.latest = spare;
                spare = previous;
            }
        }
        unsigned eof = cam.eof_count, views = cam.view_count, errors = cam.error_count;
        rtos_exit_critical(irq);
        uint32_t now = rtos_get_time(), ms = now - stats_at;
        if (valid && ms >= 5000) {
            unsigned sensor = (eof - last_eof) * 10000u / ms;
            unsigned view = (views - last_views) * 10000u / ms;
            BK_LOGI(TAG, "UXGA DVP %u.%u fps, preview %u.%u fps, errors=%u\r\n",
                    sensor / 10, sensor % 10, view / 10, view % 10, errors);
            stats_at = now;
            last_eof = eof;
            last_views = views;
        }
    }

    if (spare) bk_psram_frame_buffer_free(spare);
    (void)rtos_set_semaphore(&cam.joined);
    rtos_delete_thread(NULL);
}

static void release_camera_resources(void)
{
    if (cam.encoded) (void)rtos_deinit_semaphore(&cam.encoded);
    if (cam.wake) (void)rtos_deinit_semaphore(&cam.wake);
    if (cam.joined) (void)rtos_deinit_semaphore(&cam.joined);
    while (cam.mapped) (void)gpio_dev_unmap(dvp_inputs[--cam.mapped].gpio);
    atomcam_gc2145_shutdown();
    (void)bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_VIDP_JPEG_EN,
                                      PM_POWER_MODULE_STATE_OFF);
}

int bsp_camera_init(void)
{
    if (cam.initialized) return -1;
    bk_err_t ret = atomcam_gc2145_boot();
    if (ret != BK_OK) return -1;

    ret = bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_VIDP_JPEG_EN,
                                      PM_POWER_MODULE_STATE_ON);
    if (ret != BK_OK) goto fail;
    for (unsigned i = 0; i < sizeof(dvp_inputs) / sizeof(dvp_inputs[0]); ++i) {
        ret = gpio_dev_unmap(dvp_inputs[i].gpio);
        if (ret != BK_OK) goto fail;
        ret = gpio_dev_map(dvp_inputs[i].gpio, dvp_inputs[i].function);
        if (ret != BK_OK) goto fail;
        ++cam.mapped;
    }
    ret = rtos_init_semaphore_ex(&cam.encoded, 1, 0);
    if (ret != BK_OK) goto fail;
    ret = rtos_init_semaphore(&cam.wake, 1);
    if (ret != BK_OK) goto fail;
    ret = rtos_init_semaphore(&cam.joined, 1);
    if (ret != BK_OK) goto fail;

    cam.quit = false;
    cam.fault = false;
    cam.fresh_requested = false;
    cam.requested = false;
#if CONFIG_FREERTOS_SMP
    ret = rtos_core0_create_thread(NULL, BEKEN_APPLICATION_PRIORITY - 1, "atomcam_dvp",
                                  camera_worker, 6144, NULL);
#else
    ret = rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY - 1, "atomcam_dvp",
                            camera_worker, 6144, NULL);
#endif
    if (ret != BK_OK) goto fail;
    cam.initialized = true;
    return 0;

fail:
    BK_LOGE(TAG, "Camera setup failed: %d\r\n", (int)ret);
    release_camera_resources();
    return -1;
}

bool bsp_camera_is_ready(void)
{
    uint32_t irq = rtos_enter_critical();
    bool ready = cam.initialized && !cam.fault;
    rtos_exit_critical(irq);
    return ready;
}

int bsp_camera_width(void)
{
    return cam.initialized ? (int)WIDTH : 0;
}

int bsp_camera_height(void)
{
    return cam.initialized ? (int)HEIGHT : 0;
}

int bsp_camera_capture(bsp_camera_frame_t *frame)
{
    if (!frame || frame->data || !cam.initialized) return -1;
    uint32_t irq = rtos_enter_critical();
    bool start = !cam.requested && !cam.fault;
    if (start) cam.requested = true;
    bool full = cam.shutter_ready;
    uint8_t *data = full ? cam.raw->frame : cam.latest;
    if (full) {
        cam.shutter_ready = false;
        cam.borrowed = true;
    } else {
        if (data) ++cam.view_count;
        cam.latest = NULL;
    }
    rtos_exit_critical(irq);
    if (start) (void)rtos_set_semaphore(&cam.wake);
    if (!data) return -1; /* No fresh frame: never wait in the LVGL task. */

    *frame = full ? (bsp_camera_frame_t){WIDTH, HEIGHT, data, RAW_BYTES}
                  : (bsp_camera_frame_t){VIEW_W, VIEW_H, data, VIEW_BYTES};
    return 0;
}

void bsp_camera_free(bsp_camera_frame_t *frame)
{
    if (!frame) return;
    if (frame->data && frame->width == WIDTH) {
        uint32_t irq = rtos_enter_critical();
        cam.borrowed = false;
        rtos_exit_critical(irq);
        (void)rtos_set_semaphore(&cam.wake);
    } else if (frame->data) bk_psram_frame_buffer_free(frame->data);
    *frame = (bsp_camera_frame_t){0};
}

void atomcam_camera_request_fresh_frame(void)
{
    if (!cam.initialized) return;
    uint32_t irq = rtos_enter_critical();
    /* Do not publish a frame currently being converted or queued before the shutter. */
    cam.pending = cam.shutter_ready = false;
    cam.fresh_requested = true;
    uint8_t *data = cam.latest;
    cam.latest = NULL;
    rtos_exit_critical(irq);
    (void)rtos_set_semaphore(&cam.wake);
    if (data) bk_psram_frame_buffer_free(data);
}

void bsp_camera_stop(void)
{
    if (!cam.initialized) return;
    uint32_t irq = rtos_enter_critical();
    cam.requested = false;
    cam.shutter_ready = false;
    cam.fresh_requested = false;
    cam.fault = false; /* A future session may retry a failed receiver start. */
    ++cam.generation;
    uint8_t *data = cam.latest;
    cam.latest = NULL;
    rtos_exit_critical(irq);
    (void)rtos_set_semaphore(&cam.wake);
    if (data) bk_psram_frame_buffer_free(data);
}

void bsp_camera_deinit(void)
{
    if (!cam.initialized) return;
    bsp_camera_stop();
    uint32_t irq = rtos_enter_critical();
    cam.quit = true;
    rtos_exit_critical(irq);
    (void)rtos_set_semaphore(&cam.wake);
    (void)rtos_get_semaphore(&cam.joined, BEKEN_WAIT_FOREVER);
    release_camera_resources();
    cam.initialized = false;
}
