#include "photo_jpeg.h"
#include "atomcam_gc2145.h"
#include "jpeg_header.h"
#include "sys_driver.h"
#include "yuv_buf_hal.h"
#include <components/system.h>
#include <driver/dma.h>
#include <driver/yuv_buf.h>
#include <driver/jpeg_enc.h>
#include <driver/jpeg_dec.h>
#include <os/os.h>
#include <os/mem.h>
#if CONFIG_CACHE_ENABLE
#include "cache.h"
#endif

#define TAG "AtomCam JPEG"
#define WIDTH ATOMCAM_GC2145_WIDTH
#define HEIGHT ATOMCAM_GC2145_HEIGHT
#define STRIP_BYTES (WIDTH * 8u * 2u)
#define DMA_BLOCK 10240u
#define DMA_TRAILER 5u
#define JPEG_TIMEOUT_MS 1500u

/* The storage lock serializes photo and gallery workers. Keep ISR targets
 * alive across calls, including timeout cleanup on the other SMP core. */
static beken_semaphore_t wake;
static unsigned events;
enum { LINE = 1, DONE = 2, ERROR = 4 };
static uint32_t decoded_width, decoded_height;

static bool begin_job(void)
{
    if (!wake && rtos_init_semaphore_ex(&wake, 1, 0) != BK_OK) return false;
    (void)rtos_get_semaphore(&wake, BEKEN_NO_WAIT);
    __atomic_store_n(&events, 0, __ATOMIC_RELEASE);
    return true;
}

static void signal_event(unsigned event)
{
    __atomic_fetch_or(&events, event, __ATOMIC_RELEASE);
    (void)rtos_set_semaphore(&wake);
}

static unsigned wait_event(uint32_t start)
{
    for (;;) {
        unsigned flags = __atomic_exchange_n(&events, 0, __ATOMIC_ACQUIRE);
        if (flags) return flags;
        uint32_t elapsed = rtos_get_time() - start;
        if (elapsed >= JPEG_TIMEOUT_MS || rtos_get_semaphore(&wake, JPEG_TIMEOUT_MS - elapsed) != BK_OK)
            return ERROR;
    }
}

/* One session per open viewfinder. The writer owns each completed output,
 * so closing the camera cannot free a JPEG while FatFs is using it. */
static struct {
    dma_id_t channel;
    uint8_t *cache;
    bool opened, dma_ready;
    volatile bool active; /* CPU0 worker and JPEG ISR */
} encoder = {.channel = DMA_ID_MAX};

static void encoder_isr(jpeg_unit_t unit, void *arg)
{
    (void)unit;
    if (!encoder.active) return;
    if (arg) signal_event((uintptr_t)arg);
    else bk_yuv_buf_rencode_start(); /* Header emitted: feed first strip. */
}

static void fill_strip(uint8_t *cache, const uint8_t *src, unsigned index)
{
    uint32_t *dst = (uint32_t *)(cache + (index & 1u) * STRIP_BYTES);
    const uint32_t *in = (const uint32_t *)(src + index * STRIP_BYTES);
    /* GC2145 Cb,Y0,Cr,Y1 -> BK big-endian YUYV (Cr,Y1,Cb,Y0). */
    for (unsigned i = 0; i < STRIP_BYTES / 4; ++i) dst[i] = (in[i] << 16) | (in[i] >> 16);
#if CONFIG_CACHE_ENABLE
    flush_dcache(dst, STRIP_BYTES);
#endif
}

static bool prepare_dma(dma_id_t channel, uint8_t *out)
{
    if (encoder.dma_ready)
        return bk_dma_set_dest_addr(channel, (uintptr_t)out, (uintptr_t)out + PHOTO_JPEG_MAX_BYTES) == BK_OK;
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
    if (bk_dma_init(channel, &cfg) != BK_OK || bk_dma_set_transfer_len(channel, DMA_BLOCK) != BK_OK)
        return false;
#if CONFIG_SPE
    if (bk_dma_set_src_burst_len(channel, BURST_LEN_SINGLE) != BK_OK ||
        bk_dma_set_dest_burst_len(channel, BURST_LEN_INC16) != BK_OK ||
        bk_dma_set_src_sec_attr(channel, DMA_ATTR_SEC) != BK_OK ||
        bk_dma_set_dest_sec_attr(channel, DMA_ATTR_SEC) != BK_OK) return false;
#endif
    encoder.dma_ready = true;
    return true;
}

void photo_encoder_close(void)
{
    encoder.active = false;
    if (encoder.channel != DMA_ID_MAX) {
        if (encoder.dma_ready) bk_dma_deinit(encoder.channel);
        bk_dma_free(DMA_DEV_JPEG, encoder.channel);
        encoder.channel = DMA_ID_MAX;
        encoder.dma_ready = false;
    }
    if (encoder.opened) {
        bk_jpeg_enc_deinit();
        /* SDK teardown gates GPIO27 AUXS_CIS. Only do this on session exit
         * or fault recovery, never on the normal shutter path. */
        if (sys_drv_set_cis_auxs_clk_en(1) != SYS_DRV_SUCCESS)
            BK_LOGE(TAG, "Failed to restore GC2145 MCLK after JPEG teardown\r\n");
        encoder.opened = false;
    }
    if (encoder.cache) os_free(encoder.cache);
    encoder.cache = NULL;
}

bool photo_encoder_open(void)
{
    if (encoder.opened) return true;
    encoder.cache = os_malloc(2 * STRIP_BYTES);
    if (!encoder.cache) return false;
    encoder.channel = bk_fixed_dma_alloc(DMA_DEV_JPEG, DMA_ID_8);
    jpeg_config_t jpeg = {.mode = JPEG_MODE, .x_pixel = WIDTH / 8, .y_pixel = HEIGHT / 8};
    if (encoder.channel == DMA_ID_MAX || bk_jpeg_enc_init(&jpeg) != BK_OK) goto fail;
    encoder.opened = true;
    if (bk_jpeg_enc_register_isr(JPEG_HEAD_OUTPUT, encoder_isr, NULL) != BK_OK ||
        bk_jpeg_enc_register_isr(JPEG_LINE_CLEAR, encoder_isr, (void *)LINE) != BK_OK ||
        bk_jpeg_enc_register_isr(JPEG_EOF, encoder_isr, (void *)DONE) != BK_OK ||
        bk_jpeg_enc_register_isr(JPEG_FRAME_ERR, encoder_isr, (void *)ERROR) != BK_OK) goto fail;
    return true;
fail:
    photo_encoder_close();
    return false;
}

/* No changes to the live YUV receiver here. DMA remains stopped until
 * the worker has crossed a frame boundary and selected no-sensor mode. */
frame_buffer_t *photo_encoder_prepare(const uint8_t *src)
{
    if (!photo_encoder_open() || !begin_job()) return NULL;
    frame_buffer_t *out = frame_buffer_encode_malloc(PHOTO_JPEG_MAX_BYTES);
    if (!out) return NULL;
    if (!prepare_dma(encoder.channel, out->frame)) {
        bk_dma_deinit(encoder.channel);
        encoder.dma_ready = false;
        frame_buffer_encode_free(out);
        return NULL;
    }
    fill_strip(encoder.cache, src, 0);
    fill_strip(encoder.cache, src, 1);
#if CONFIG_CACHE_ENABLE
    flush_dcache(out->frame, PHOTO_JPEG_MAX_BYTES);
#endif
    return out;
}

static uint32_t encode(const uint8_t *src)
{
    uint32_t length = 0;
    dma_id_t channel = encoder.channel;
    uint8_t *cache = encoder.cache;
    yuv_buf_hal_t hal;
    yuv_buf_config_t yuv = {.work_mode = JPEG_MODE, .mclk_div = YUV_MCLK_DIV_3,
                            .x_pixel = WIDTH / 8, .y_pixel = HEIGHT / 8,
                            .base_addr = (void *)cache, .yuv_mode_cfg.yuv_format = YUV_FORMAT_YUYV};
    if (yuv_buf_hal_init(&hal) != BK_OK) return 0;
    yuv_buf_hal_set_global_ctrl(&hal);
    if (yuv_buf_hal_set_jpeg_mode_config(&hal, &yuv) != BK_OK ||
        bk_yuv_buf_enable_nosensor_encode_mode() != BK_OK) return 0;
    encoder.active = true;
    if (bk_dma_start(channel) != BK_OK || bk_yuv_buf_start(JPEG_MODE) != BK_OK) goto stop_dma;
    uint32_t start = rtos_get_time();
    unsigned consumed = 0;
    for (;;) {
        unsigned flags = wait_event(start);
        if (flags & ERROR) break;
        if (flags & DONE) {
            bk_yuv_buf_stop(JPEG_MODE);
            if (bk_dma_flush_src_buffer(channel) != BK_OK) break;
            uint32_t reported = bk_jpeg_enc_get_frame_size();
            uint32_t remaining = bk_dma_get_remain_len(channel);
            /* The DMA repeats within the output ring. Its last block includes
             * five trailer bytes excluded from the encoder length register. */
            if (reported <= PHOTO_JPEG_MAX_BYTES - 8 && remaining <= DMA_BLOCK &&
                (reported + DMA_TRAILER + remaining) % DMA_BLOCK == 0) length = reported;
            else BK_LOGW(TAG, "JPEG DMA mismatch: size=%u remaining=%u\r\n",
                         (unsigned)reported, (unsigned)remaining);
            break;
        }
        if (++consumed < HEIGHT / 8) {
            if (bk_yuv_buf_rencode_start() != BK_OK) break;
            if (consumed + 1 < HEIGHT / 8) fill_strip(cache, src, consumed + 1);
        }
    }
stop_dma:
    encoder.active = false;
    bk_yuv_buf_stop(JPEG_MODE);
    bk_dma_stop(channel);
    return length;
}

bool photo_encoder_run(const uint8_t *src, frame_buffer_t *out)
{
    uint32_t size = encode(src);
    uint32_t w, h;
    if (size) {
#if CONFIG_CACHE_ENABLE
        flush_dcache(out->frame, size);
#endif
        size = jpeg_trim_padding(out->frame, size);
        if (jpeg_dimensions(out->frame, size, &w, &h) && w == WIDTH && h == HEIGHT) {
            out->length = size;
            return true;
        }
    }
    BK_LOGW(TAG, "Invalid encoder output (%u bytes)\r\n", (unsigned)size);
    photo_encoder_close(); /* Rebuild on the next shot after a hardware fault. */
    return false;
}

static void decode_error(jpeg_dec_res_t *result)
{
    (void)result;
    signal_event(ERROR);
}

static void decode_done(jpeg_dec_res_t *result)
{
    decoded_width = result->pixel_x;
    decoded_height = result->pixel_y;
    signal_event(result->ok ? DONE : ERROR);
}

frame_buffer_t *photo_jpeg_decode(frame_buffer_t *jpeg)
{
    uint32_t width, height, length = jpeg->length;
    uint8_t *data = jpeg->frame;
    if (length > PHOTO_JPEG_MAX_BYTES || length + PHOTO_JPEG_PADDING > jpeg->size ||
        !jpeg_dimensions(data, length, &width, &height) || !begin_job()) return NULL;
    uint32_t bytes = width * height * 2;
    frame_buffer_t *out = frame_buffer_display_malloc(bytes);
    if (!out) return NULL;
    os_memset(data + length, 0, PHOTO_JPEG_PADDING);
#if CONFIG_CACHE_ENABLE
    flush_dcache(data, length + PHOTO_JPEG_PADDING);
    flush_dcache(out->frame, bytes);
#endif
    if (bk_jpeg_dec_driver_init() == BK_OK) {
        bool ok = bk_jpeg_dec_isr_register(DEC_ERR, decode_error) == BK_OK &&
                  bk_jpeg_dec_isr_register(DEC_END_OF_FRAME, decode_done) == BK_OK &&
                  bk_jpeg_dec_out_format(PIXEL_FMT_YUYV) == BK_OK &&
                  bk_jpeg_dec_hw_start(length, data, out->frame) == BK_OK &&
                  wait_event(rtos_get_time()) == DONE && decoded_width == width && decoded_height == height;
        bk_jpeg_dec_driver_deinit();
        if (ok) {
#if CONFIG_CACHE_ENABLE
            flush_dcache(out->frame, bytes);
#endif
            out->width = width;
            out->height = height;
            return out;
        }
    }
    BK_LOGW(TAG, "Hardware decode failed (%u bytes)\r\n", (unsigned)length);
    frame_buffer_display_free(out);
    return NULL;
}
