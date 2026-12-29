#include "bsp_camera.h"
#include "app_config.h"
#include "bsp_video.h"
#include "atomcam_gc2145.h"
#include "dvp_stream.h"
#include "preview.h"

#include <components/system.h>
#include <driver/gpio.h>
#include <driver/pwr_clk.h>

#include <os/os.h>
#include <os/mem.h>
#include "gpio_driver.h"
#include "psram_mem_slab.h"
#include "sys_driver.h"
#include "sys_ll.h"

#if !CONFIG_YUV_BUF
#error "AtomCam camera requires CONFIG_YUV_BUF"
#endif

#define TAG "AtomCam camera"
#define WIDTH ATOMCAM_GC2145_WIDTH
#define HEIGHT ATOMCAM_GC2145_HEIGHT
#define VIEW_BYTES (DVP_VIEW_W * DVP_VIEW_H * 2u)
#define WAIT_MS 1500u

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

/* The UI takes ownership of frames under the same SMP lock as the worker.
 * No DMA pointer ever crosses into LVGL or the asynchronous storage job. */
static struct {
    beken_semaphore_t wake, joined;
    bsp_camera_frame_t latest;
    bsp_camera_frame_t shot;
    uint32_t generation, after;
    jpeg_quality_t quality;
    bool requested, quit, fault, initialized, fresh_requested;
    unsigned mapped, view_count;
    uint32_t saved_sel, saved_div;
} cam;

/* BK7258 uses the JPEG clock fields for the video domain. Match the SDK
 * H.264 driver's 480 MHz / (1 + 1) setting while the receiver is in use.
 * AUXS_CIS (GC2145 MCLK) is a separate clock. Change only while idle. */
static void video_clock_start(void)
{
    cam.saved_sel = sys_ll_get_cpu_clk_div_mode1_cksel_jpeg();
    cam.saved_div = sys_ll_get_cpu_clk_div_mode1_clkdiv_jpeg();
    (void)sys_drv_set_clk_div_mode1_clkdiv_jpeg(1);
    (void)sys_drv_set_jpeg_clk_sel(1);
    uint32_t sel = sys_ll_get_cpu_clk_div_mode1_cksel_jpeg();
    uint32_t div = sys_ll_get_cpu_clk_div_mode1_clkdiv_jpeg();
    BK_LOGI(TAG, "Video clock sel/div %u/%u -> %u/%u (target 1/1, 240 MHz)\r\n",
            (unsigned)cam.saved_sel, (unsigned)cam.saved_div, (unsigned)sel, (unsigned)div);
}

static void video_clock_restore(void)
{
    (void)sys_drv_set_jpeg_clk_sel(cam.saved_sel);
    (void)sys_drv_set_clk_div_mode1_clkdiv_jpeg(cam.saved_div);
}

/* Only copy the compressed payload on a shutter request. A new request or
 * viewfinder generation can invalidate the copy while it is in progress. */
static void capture_shot(const dvp_frame_t *frame, uint32_t generation)
{
    uint32_t irq = rtos_enter_critical();
    uint32_t after = cam.after;
    bool wanted = cam.fresh_requested && cam.generation == generation &&
                  (int32_t)(frame->sequence - after) > 0;
    rtos_exit_critical(irq);
    if (!wanted) return;
    uint8_t *copy = bk_psram_frame_buffer_malloc(PSRAM_HEAP_ENCODE, frame->size);
    if (!copy) {
        BK_LOGW(TAG, "No memory for shutter JPEG (%u bytes)\r\n", (unsigned)frame->size);
        return;
    }
    os_memcpy(copy, frame->jpeg, frame->size);
    irq = rtos_enter_critical();
    if (cam.requested && cam.generation == generation && cam.fresh_requested && cam.after == after) {
        cam.shot = (bsp_camera_frame_t){.width = WIDTH, .height = HEIGHT, .data = copy, .size = frame->size};
        cam.fresh_requested = false;
        copy = NULL;
    }
    rtos_exit_critical(irq);
    if (copy) bk_psram_frame_buffer_free(copy);
}

static void publish_view(const dvp_frame_t *frame, uint32_t generation, uint8_t **spare)
{
    if (!*spare) *spare = bk_psram_frame_buffer_malloc(PSRAM_HEAP_YUV, VIEW_BYTES);
    if (!*spare) return;
    static focus_filter_t filter; /* Single worker; keep line rings off its 6 KiB stack. */
    unsigned score = preview_render((uint32_t *)*spare, frame->samples,
                                    focus_view(frame->preview_request), &filter);
    uint32_t irq = rtos_enter_critical();
    if (cam.requested && cam.generation == generation) {
        uint8_t *old = cam.latest.data;
        cam.latest = (bsp_camera_frame_t){DVP_VIEW_W, DVP_VIEW_H, *spare, VIEW_BYTES,
                                          frame->preview_request, score};
        *spare = old;
    }
    rtos_exit_critical(irq);
}

static void camera_worker(beken_thread_arg_t arg)
{
    (void)arg;
    uint8_t *spare = NULL;
    uint32_t session = 0, last_frame = 0, stats_at = 0;
    unsigned valid = 0, views = 0, bytes = 0;
    bool running = false, restarted = false;
    for (;;) {
        uint32_t irq = rtos_enter_critical();
        bool quit = cam.quit;
        bool requested = cam.requested && !cam.fault && !quit;
        uint32_t generation = cam.generation;
        jpeg_quality_t quality = cam.quality;
        unsigned presented = cam.view_count;
        rtos_exit_critical(irq);
        if (running && (!requested || session != generation)) {
            dvp_stream_close();
            video_clock_restore();
            running = false;
        }
        if (!requested) {
            /* A recycled preview can split the display heap between the freed
             * DVP slots and the remaining space. Gallery needs 3750 KiB in
             * one block even for a thumbnail. Don't pin it while asleep. */
            if (spare) {
                bk_psram_frame_buffer_free(spare);
                spare = NULL;
            }
            atomcam_gc2145_shutdown();
            if (quit) break;
            (void)rtos_get_semaphore(&cam.wake, BEKEN_WAIT_FOREVER);
            continue;
        }
        if (!running) {
            if (session != generation) restarted = false;
            session = generation;
            bk_err_t ret = atomcam_gc2145_boot();
            /* A cold start can outlast a quick visit to the camera page. */
            irq = rtos_enter_critical();
            bool current = cam.requested && !cam.quit && cam.generation == session;
            if (current && ret != BK_OK) cam.fault = true;
            rtos_exit_critical(irq);
            if (!current || ret != BK_OK) continue;
            video_clock_start();
            running = dvp_stream_open(&cam.wake, quality);
            if (!running) {
                video_clock_restore();
                irq = rtos_enter_critical();
                if (cam.generation == session) cam.fault = true;
                rtos_exit_critical(irq);
                BK_LOGE(TAG, "Direct DVP start failed\r\n");
                continue;
            }
            valid = bytes = 0;
            views = presented;
            stats_at = last_frame = rtos_get_time();
        }
        dvp_frame_t frame;
        int result = dvp_stream_acquire(&frame);
        uint32_t now = rtos_get_time();
        if (result < 0 || (!result && now - last_frame >= WAIT_MS)) {
            BK_LOGW(TAG, "Direct DVP stalled, retry=%u\r\n", (unsigned)!restarted);
            dvp_stream_log();
            dvp_stream_close();
            video_clock_restore();
            running = false;
            if (restarted) {
                irq = rtos_enter_critical();
                if (cam.generation == session) cam.fault = true;
                rtos_exit_critical(irq);
            }
            restarted = true;
            continue;
        }
        if (!result) {
            (void)rtos_get_semaphore(&cam.wake, 100);
            continue;
        }
        last_frame = now;
        ++valid;
        bytes += frame.size;
        /* Forward the compressed frame before releasing its DMA slot. */
        const bsp_camera_frame_t jpeg = {.width = WIDTH, .height = HEIGHT,
                                         .data = (uint8_t *)frame.jpeg, .size = frame.size};
        (void)bsp_video_write(&jpeg);
        capture_shot(&frame, session);
        if (frame.samples) publish_view(&frame, session, &spare);
        dvp_stream_release();
        uint32_t ms = now - stats_at;
        if (ms >= 5000u) {
            unsigned jpeg = valid * 10000u / ms, view = (presented - views) * 10000u / ms;
            BK_LOGI(TAG, "Direct UXGA %u.%u fps, preview %u.%u fps, valid=%u avg=%u\r\n",
                    jpeg / 10, jpeg % 10, view / 10, view % 10, valid, bytes / valid);
            dvp_stream_log();
            stats_at = now;
            views = presented;
            valid = bytes = 0;
        }
    }
    (void)rtos_set_semaphore(&cam.joined);
    rtos_delete_thread(NULL);
}

static void release_camera_resources(void)
{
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
    bk_err_t ret = bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_VIDP_JPEG_EN,
                                               PM_POWER_MODULE_STATE_ON);
    if (ret != BK_OK) goto fail;
    for (unsigned i = 0; i < sizeof(dvp_inputs) / sizeof(dvp_inputs[0]); ++i) {
        ret = gpio_dev_unmap(dvp_inputs[i].gpio);
        if (ret != BK_OK) goto fail;
        ret = gpio_dev_map(dvp_inputs[i].gpio, dvp_inputs[i].function);
        if (ret != BK_OK) goto fail;
        ++cam.mapped;
    }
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
    if (start) {
        /* Snapshot on the UI thread; a receiver retry keeps the same setting. */
        cam.quality = app_jpeg_quality(app_config.jpeg_quality);
        cam.requested = true;
    }
    if (cam.shot.data) {
        *frame = cam.shot;
        cam.shot = (bsp_camera_frame_t){0};
    } else if (cam.latest.data) {
        *frame = cam.latest;
        cam.latest = (bsp_camera_frame_t){0};
        ++cam.view_count;
    }
    rtos_exit_critical(irq);
    if (start) (void)rtos_set_semaphore(&cam.wake);
    return frame->data ? 0 : -1;
}

void bsp_camera_free(bsp_camera_frame_t *frame)
{
    if (!frame) return;
    if (frame->data) bk_psram_frame_buffer_free(frame->data);
    *frame = (bsp_camera_frame_t){0};
}

void atomcam_camera_request_fresh_frame(void)
{
    if (!cam.initialized) return;
    uint32_t irq = rtos_enter_critical();
    bsp_camera_frame_t old = cam.shot;
    cam.shot = (bsp_camera_frame_t){0};
    cam.after = dvp_stream_sequence();
    cam.fresh_requested = true;
    rtos_exit_critical(irq);
    bsp_camera_free(&old);
}

void bsp_camera_stop(void)
{
    if (!cam.initialized) return;
    uint32_t irq = rtos_enter_critical();
    cam.requested = false;
    bsp_camera_frame_t shot = cam.shot;
    cam.shot = (bsp_camera_frame_t){0};
    cam.fresh_requested = false;
    cam.fault = false; /* A future session may retry a failed receiver start. */
    ++cam.generation;
    bsp_camera_frame_t latest = cam.latest;
    cam.latest = (bsp_camera_frame_t){0};
    rtos_exit_critical(irq);
    (void)rtos_set_semaphore(&cam.wake);
    bsp_camera_free(&latest);
    bsp_camera_free(&shot);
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
