#include "photo_jpeg.h"
#include "atomcam_gc2145.h"
#include "jpeg_header.h"
#include "sys_driver.h"
#include "dvp_stream.h"
#include "preview.h"
#include "bsp_camera.h"
#include <components/system.h>
#include <driver/dma.h>
#include <driver/yuv_buf.h>
#include <driver/jpeg_enc.h>
#include "jpeg_hal.h"
#include <os/os.h>
#include <os/mem.h>
#if CONFIG_CACHE_ENABLE
#include "cache.h"
#endif

#define TAG "AtomCam DVP"
#define WIDTH ATOMCAM_GC2145_WIDTH
#define HEIGHT ATOMCAM_GC2145_HEIGHT
#define STRIP_BYTES (WIDTH * 8u * 2u)
#define DMA_BLOCK 10240u

#define SAMPLE_BYTES (DVP_VIEW_W * DVP_VIEW_H * sizeof(uint32_t))
#define SLOT_BYTES (PHOTO_JPEG_MAX_BYTES + SAMPLE_BYTES)
_Static_assert(WIDTH == DVP_VIEW_W * 5 && HEIGHT == DVP_VIEW_H * 5 && HEIGHT % 8 == 0,
               "DVP preview requires 5:1 sampling of complete strips");
_Static_assert(PHOTO_JPEG_MAX_BYTES % 32 == 0, "Separate DMA and sampled cache lines");

/* IRQ and worker are on CPU0. DMA and strip ISR write the same slot.
 * A nonzero ready size pins the other slot for the worker. If it falls
 * behind, reuse the writing slot rather than overwrite a published one. */
static uint32_t sequence;
static bool limit_preview;
static uint32_t preview_request;

void atomcam_camera_set_preview(uint32_t request)
{
    /* Validate the packed BSP request before the ISR uses it for SRAM offsets. */
    focus_view_t view = focus_view(request);
    if (view.col > FOCUS_STEPS || view.row > FOCUS_STEPS || view.sensitivity > 2) return;
    __atomic_store_n(&preview_request, request, __ATOMIC_RELAXED);
}

void dvp_stream_limit_preview(bool limit)
{
    __atomic_store_n(&limit_preview, limit, __ATOMIC_RELAXED);
}

static struct {
    frame_buffer_t *buffers[2];
    uint8_t *slot[2];
    uint32_t *samples[2], request[2];
    focus_view_t view;
    beken_semaphore_t *wake;
    unsigned writing, strip, first_bank;
    uint32_t ready, ready_sequence;
    bool complete, missed, skip_view;
    volatile bool active, failed, corrupt;
    unsigned eof, fifo, resolution, slow, frame_errors, dma_errors, dropped;
    unsigned strips[2], vsync, resets, incomplete, invalid;
} stream;

uint32_t dvp_stream_sequence(void)
{
    return __atomic_load_n(&sequence, __ATOMIC_ACQUIRE);
}

static struct {
    dma_id_t channel;
    uint8_t *cache;
    bool opened, yuv_open, dma_ready;
} encoder = {.channel = DMA_ID_MAX};

static bool prepare_dma(dma_id_t channel, uint8_t *out)
{
    dma_config_t cfg = {0};
    cfg.mode = DMA_WORK_MODE_REPEAT;
    cfg.src.dev = DMA_DEV_JPEG;
    cfg.src.width = DMA_DATA_WIDTH_32BITS;
    cfg.src.addr_inc_en = DMA_ADDR_INC_ENABLE;
    cfg.src.addr_loop_en = DMA_ADDR_LOOP_ENABLE;
    if (bk_jpeg_enc_get_fifo_addr(&cfg.src.start_addr) != BK_OK) return false;
    cfg.dst.dev = DMA_DEV_DTCM;
    cfg.dst.width = DMA_DATA_WIDTH_32BITS;
    cfg.dst.addr_inc_en = DMA_ADDR_INC_ENABLE;
    cfg.dst.addr_loop_en = DMA_ADDR_LOOP_ENABLE;
    cfg.dst.start_addr = (uintptr_t)out;
    cfg.dst.end_addr = cfg.dst.start_addr + PHOTO_JPEG_MAX_BYTES;
    if (bk_dma_init(channel, &cfg) != BK_OK) return false;
    encoder.dma_ready = true;
    if (bk_dma_set_transfer_len(channel, DMA_BLOCK) != BK_OK)
        return false;
#if CONFIG_SPE
    if (bk_dma_set_src_burst_len(channel, BURST_LEN_SINGLE) != BK_OK ||
        bk_dma_set_dest_burst_len(channel, BURST_LEN_INC16) != BK_OK ||
        bk_dma_set_src_sec_attr(channel, DMA_ATTR_SEC) != BK_OK ||
        bk_dma_set_dest_sec_attr(channel, DMA_ATTR_SEC) != BK_OK) return false;
#endif
    return true;
}

static void strip_isr(yuv_buf_unit_t unit, void *arg)
{
    (void)unit;
    if (!stream.active) return;
    unsigned bank = arg == &stream.strips[1];
    ++stream.strips[bank];
    unsigned n = stream.strip++;
    if (!n) {
        stream.first_bank = bank;
        uint32_t request = __atomic_load_n(&preview_request, __ATOMIC_RELAXED);
        stream.request[stream.writing] = request;
        stream.view = focus_view(request);
        /* Latch at the first strip: never publish a partially sampled view. */
        stream.skip_view = __atomic_load_n(&limit_preview, __ATOMIC_RELAXED) && stream.eof % 3u;
    }
    if (n >= HEIGHT / 8 || ((n & 1u) ^ stream.first_bank) != bank) stream.missed = true;
    if (stream.missed || stream.corrupt || stream.skip_view) return;
    if (stream.view.zoom && !preview_strip_visible(stream.view, n)) return;
    const uint32_t *src = (const uint32_t *)(encoder.cache + bank * STRIP_BYTES);
#if CONFIG_CACHE_ENABLE
    flush_dcache((void *)src, STRIP_BYTES);
#endif
    preview_pick_strip(stream.samples[stream.writing], src, n, stream.view);
}

static void error_isr(yuv_buf_unit_t unit, void *arg)
{
    (void)unit;
    if (!stream.active) return;
    ++*(unsigned *)arg;
    stream.corrupt = true;
}

/* Match the SDK's recovery at a frame boundary if starting mid-frame
 * produced a receiver error without a corresponding JPEG EOF. */
static void vsync_isr(yuv_buf_unit_t unit, void *arg)
{
    (void)unit;
    (void)arg;
    if (!stream.active || stream.failed) return;
    ++stream.vsync;
    if (!stream.corrupt) return;
    ++stream.resets;
    stream.strip = 0;
    stream.missed = false;
    stream.corrupt = false;
    dma_id_t ch = encoder.channel;
    uintptr_t dst = (uintptr_t)stream.slot[stream.writing];
    if (bk_yuv_buf_stop(JPEG_MODE) != BK_OK || bk_jpeg_enc_soft_reset() != BK_OK ||
        bk_yuv_buf_soft_reset() != BK_OK || bk_dma_stop(ch) != BK_OK ||
        bk_dma_set_dest_addr(ch, dst, dst + PHOTO_JPEG_MAX_BYTES) != BK_OK ||
        bk_dma_start(ch) != BK_OK || bk_yuv_buf_start(JPEG_MODE) != BK_OK) stream.failed = true;
}

static void jpeg_isr(jpeg_unit_t unit, void *arg)
{
    (void)unit;
    if (!stream.active || stream.failed) return;
    if (arg) {
        ++stream.frame_errors;
        stream.corrupt = true;
        return;
    }
    ++stream.eof;
    uint32_t seq = __atomic_add_fetch(&sequence, 1, __ATOMIC_RELEASE);
    bool complete = !stream.missed && stream.strip == HEIGHT / 8;
    if (!complete) ++stream.incomplete;
    stream.strip = 0;
    stream.missed = false;
    dma_id_t ch = encoder.channel;
    bool flushed = bk_dma_flush_src_buffer(ch) == BK_OK;
    uint32_t size = bk_jpeg_enc_get_frame_size();
    uint32_t remaining = bk_dma_get_remain_len(ch);
    if (bk_dma_stop(ch) != BK_OK) {
        stream.failed = true;
        return;
    }
    if (!flushed || !jpeg_dma_complete(size, remaining, DMA_BLOCK, PHOTO_JPEG_MAX_BYTES)) {
        ++stream.dma_errors;
    } else if (stream.corrupt || __atomic_load_n(&stream.ready, __ATOMIC_ACQUIRE)) {
        ++stream.dropped;
    } else {
        /* Keep this slot untouched until the worker finishes validation. */
        stream.complete = complete && !stream.skip_view;
        stream.ready_sequence = seq;
        stream.writing ^= 1u;
        __atomic_store_n(&stream.ready, size, __ATOMIC_RELEASE);
        (void)rtos_set_semaphore(stream.wake);
    }
    stream.corrupt = false;
    uintptr_t dst = (uintptr_t)stream.slot[stream.writing];
    if (bk_dma_set_dest_addr(ch, dst, dst + PHOTO_JPEG_MAX_BYTES) != BK_OK ||
        bk_dma_start(ch) != BK_OK) stream.failed = true;
}

/* BK7258 jpeg_hal_switch_mode enables automatic rate control and initializes
 * both quantizers. Leave the tables, DQT emission and step size to hardware.
 * The public bk_jpeg_enc_encode_config defers writes until AFTER the next
 * EOF and changes the step. Bind to unit 0 and set only the byte targets
 * while idle, before DMA/YUV start. These targets are not hard frame caps. */
static bool configure_jpeg_quality(jpeg_quality_t quality)
{
    if (quality == JPEG_QUALITY_NORMAL) return true; /* SDK UXGA: 30-50 KiB */
    uint32_t low = (quality == JPEG_QUALITY_LOW ? 16u : 52u) * 1024u;
    uint32_t high = (quality == JPEG_QUALITY_LOW ? 26u : 63u) * 1024u;
    uint32_t actual_high, actual_low;
    jpeg_hal_t hal = {0};
    if ((quality != JPEG_QUALITY_LOW && quality != JPEG_QUALITY_HIGH) ||
        !low || low >= high || high > UINT16_MAX || high > PHOTO_JPEG_MAX_BYTES - 8u ||
        jpeg_hal_init(&hal) != BK_OK || jpeg_hal_set_target_size(&hal, high, low) != BK_OK ||
        bk_jpeg_enc_get_encode_config(&actual_high, &actual_low) != BK_OK ||
        actual_high != high || actual_low != low) {
        BK_LOGE(TAG, "JPEG quality %u configuration failed\r\n", (unsigned)quality);
        return false;
    }
    BK_LOGI(TAG, "JPEG quality %u target %u-%u bytes\r\n", (unsigned)quality,
            (unsigned)actual_low, (unsigned)actual_high);
    return true;
}

bool dvp_stream_open(beken_semaphore_t *wake, jpeg_quality_t quality)
{
    os_memset(&stream, 0, sizeof(stream));
    stream.wake = wake;
    for (unsigned i = 0; i < 2; ++i) {
        stream.buffers[i] = frame_buffer_display_malloc(SLOT_BYTES);
        if (!stream.buffers[i]) goto fail;
        stream.slot[i] = stream.buffers[i]->frame;
        stream.samples[i] = (uint32_t *)(stream.slot[i] + PHOTO_JPEG_MAX_BYTES);
#if CONFIG_CACHE_ENABLE
        flush_dcache(stream.slot[i], PHOTO_JPEG_MAX_BYTES);
#endif
    }
    encoder.cache = os_malloc(2 * STRIP_BYTES);
    if (!encoder.cache) goto fail;
    yuv_buf_config_t cfg = {.work_mode = JPEG_MODE, .mclk_div = YUV_MCLK_DIV_3,
        .x_pixel = WIDTH / 8, .y_pixel = HEIGHT / 8, .base_addr = encoder.cache,
        .yuv_mode_cfg = {YUV_FORMAT_YUYV, SYNC_HIGH_LEVEL, SYNC_HIGH_LEVEL}};
    if (bk_yuv_buf_init(&cfg) != BK_OK) goto fail;
    encoder.yuv_open = true;
    encoder.channel = bk_fixed_dma_alloc(DMA_DEV_JPEG, DMA_ID_8);
    jpeg_config_t jpeg = {.mode = JPEG_MODE, .x_pixel = WIDTH / 8, .y_pixel = HEIGHT / 8,
                          .sensor_fmt = YUV_FORMAT_YUYV, .vsync = SYNC_HIGH_LEVEL, .hsync = SYNC_HIGH_LEVEL};
    if (encoder.channel == DMA_ID_MAX || bk_jpeg_enc_init(&jpeg) != BK_OK) goto fail;
    encoder.opened = true;
    if (!configure_jpeg_quality(quality) || !prepare_dma(encoder.channel, stream.slot[0])) goto fail;
    if (bk_jpeg_enc_register_isr(JPEG_EOF, jpeg_isr, NULL) != BK_OK ||
        bk_jpeg_enc_register_isr(JPEG_FRAME_ERR, jpeg_isr, &stream.frame_errors) != BK_OK ||
        bk_yuv_buf_register_isr(YUV_BUF_VSYNC_NEGEDGE, vsync_isr, NULL) != BK_OK ||
        bk_yuv_buf_register_isr(YUV_BUF_SM0_WR, strip_isr, &stream.strips[0]) != BK_OK ||
        bk_yuv_buf_register_isr(YUV_BUF_SM1_WR, strip_isr, &stream.strips[1]) != BK_OK ||
        bk_yuv_buf_register_isr(YUV_BUF_FULL, error_isr, &stream.fifo) != BK_OK ||
        bk_yuv_buf_register_isr(YUV_BUF_SEN_RESL, error_isr, &stream.resolution) != BK_OK ||
        bk_yuv_buf_register_isr(YUV_BUF_ENC_SLOW, error_isr, &stream.slow) != BK_OK) goto fail;
#if CONFIG_CACHE_ENABLE
    flush_dcache(encoder.cache, 2 * STRIP_BYTES);
#endif
    if (bk_dma_start(encoder.channel) != BK_OK) goto fail;
    stream.active = true;
    if (bk_yuv_buf_start(JPEG_MODE) != BK_OK) goto fail;
    return true;
fail:
    dvp_stream_close();
    return false;
}

void dvp_stream_close(void)
{
    stream.active = false;
    if (encoder.yuv_open && encoder.opened) {
        (void)bk_yuv_buf_start(UNKNOW_MODE);
        (void)bk_yuv_buf_stop(JPEG_MODE);
    }
    if (encoder.dma_ready) (void)bk_dma_stop(encoder.channel);
    if (encoder.channel != DMA_ID_MAX) {
        if (encoder.dma_ready) bk_dma_deinit(encoder.channel);
        bk_dma_free(DMA_DEV_JPEG, encoder.channel);
        encoder.channel = DMA_ID_MAX;
        encoder.dma_ready = false;
    }
    if (encoder.opened) {
        bk_jpeg_enc_deinit();
        /* JPEG teardown also gates the sensor clock. */
        if (sys_drv_set_cis_auxs_clk_en(1) != SYS_DRV_SUCCESS)
            BK_LOGE(TAG, "Failed to restore GC2145 MCLK after JPEG teardown\r\n");
        encoder.opened = false;
    }
    if (encoder.yuv_open) (void)bk_yuv_buf_deinit();
    encoder.yuv_open = false;
    if (encoder.cache) os_free(encoder.cache);
    encoder.cache = NULL;
    for (unsigned i = 0; i < 2; ++i) {
        if (stream.buffers[i]) frame_buffer_display_free(stream.buffers[i]);
        stream.buffers[i] = NULL;
    }
}

void dvp_stream_log(void)
{
    BK_LOGI(TAG, "Direct IRQ total vs=%u eof=%u sm0=%u sm1=%u incomplete=%u fifo=%u res=%u slow=%u jpeg=%u dma=%u bad=%u drop=%u reset=%u\r\n",
            stream.vsync, stream.eof, stream.strips[0], stream.strips[1], stream.incomplete,
            stream.fifo, stream.resolution, stream.slow, stream.frame_errors, stream.dma_errors,
            stream.invalid, stream.dropped, stream.resets);
}

void dvp_stream_release(void)
{
    __atomic_store_n(&stream.ready, 0, __ATOMIC_RELEASE);
}

int dvp_stream_acquire(dvp_frame_t *frame)
{
    if (stream.failed) return -1;
    uint32_t size = __atomic_load_n(&stream.ready, __ATOMIC_ACQUIRE);
    if (!size) return 0;
    unsigned slot = stream.writing ^ 1u;
    uint8_t *data = stream.slot[slot];
#if CONFIG_CACHE_ENABLE
    flush_dcache(data, size);
#endif
    uint32_t w, h;
    size = jpeg_trim_padding(data, size);
    if (!jpeg_dimensions(data, size, &w, &h) || w != WIDTH || h != HEIGHT) {
        ++stream.invalid;
        dvp_stream_release();
        return 0;
    }
    *frame = (dvp_frame_t){data, size, stream.ready_sequence, stream.request[slot],
                           stream.complete ? stream.samples[slot] : NULL};
    return 1;
}
