#include <components/system.h>
#include <driver/dma2d.h>
#include <os/os.h>
#include "ui_dma2d.h"
#include "src/draw/sw/blend/lv_draw_sw_blend_private.h"

#define TAG "AtomCam DMA2D"
#define IRQ_MASK (DMA2D_TRANS_COMPLETE | DMA2D_TRANS_ERROR | DMA2D_CFG_ERROR)
#define STATUS_MASK (DMA2D_TRANS_COMPLETE_STATUS | DMA2D_TRANS_ERROR_STATUS | DMA2D_CFG_ERROR_STATUS)
#define WAIT_MS 30u

/* This port is the sole DMA2D client; the SDK display port is not running.
 * LVGL's two SW workers can render different tiles concurrently. Serialize
 * only the blits and keep all ISR state alive even after a timeout. */
static beken_semaphore_t owner, done;
static uintptr_t screen;
static uint32_t stride, screen_bytes;
static bool enabled;
static unsigned irq_error;

static void transfer_irq(void *error)
{
    if (error) __atomic_store_n(&irq_error, 1, __ATOMIC_RELEASE);
    rtos_set_semaphore(&done);
}

static bool psram_range(uintptr_t start, uint32_t bytes)
{
    /* BK7258 AP mpu_cfg.c maps PSRAM as normal non-cacheable (MAIR 1).
     * A local D-cache flush would not synchronize the other SMP core. */
#if CONFIG_MPU && CONFIG_SPE && !CONFIG_LV_CODE_LOAD_PSRAM && !CONFIG_CACHE_ENABLE
    return bytes <= SOC_PSRAM_DATA_SIZE && start - SOC_PSRAM_DATA_BASE <= SOC_PSRAM_DATA_SIZE - bytes;
#else
    return false;
#endif
}

void atomcam_ui_dma2d_init(void *pixels, uint16_t width, uint16_t height)
{
    stride = width * 2u;
    if (!width || width > 0x3fffu || !height || ((stride | (uintptr_t)pixels) & 3u) ||
        !psram_range((uintptr_t)pixels, stride * height)) goto fail;
    screen_bytes = stride * height;
    if (rtos_init_semaphore_ex(&owner, 1, 1) != BK_OK ||
        rtos_init_semaphore_ex(&done, 1, 0) != BK_OK ||
        bk_dma2d_driver_init() != BK_OK || bk_dma2d_is_transfer_busy()) goto fail;
    if (bk_dma2d_int_status_clear(STATUS_MASK) != BK_OK ||
        bk_dma2d_register_int_callback_isr(DMA2D_CFG_ERROR_ISR, transfer_irq, &irq_error) != BK_OK ||
        bk_dma2d_register_int_callback_isr(DMA2D_TRANS_ERROR_ISR, transfer_irq, &irq_error) != BK_OK ||
        bk_dma2d_register_int_callback_isr(DMA2D_TRANS_COMPLETE_ISR, transfer_irq, NULL) != BK_OK ||
        bk_dma2d_int_enable(IRQ_MASK, true) != BK_OK) {
        bk_dma2d_driver_deinit();
        goto fail;
    }
    screen = (uintptr_t)pixels;
    enabled = true;
    BK_LOGI(TAG, "LVGL RGB565 hook ready\r\n");
    return;
fail:
    if (owner) rtos_deinit_semaphore(&owner);
    if (done) rtos_deinit_semaphore(&done);
    BK_LOGW(TAG, "Init failed; using software copy\r\n");
}

static bool copy_rows(const lv_draw_sw_blend_image_dsc_t *dsc)
{
    /* The SDK helper programs and starts M2M in pairs of RGB565 pixels.
     * Both buffers remain owned by this LVGL task until we return. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    dma2d_memcpy_psram((void *)dsc->src_buf, dsc->dest_buf, dsc->dest_w, dsc->dest_h, 0, 0);
    if (rtos_get_semaphore(&done, WAIT_MS) != BK_OK ||
        __atomic_load_n(&irq_error, __ATOMIC_ACQUIRE)) return false;

    /* The SDK clears the IRQ *after* calling us. Don't let the next worker
     * rearm the peripheral while that write is still pending on CPU2. */
    uint32_t start = rtos_get_time();
    while (bk_dma2d_is_transfer_busy() || (bk_dma2d_int_status_get() & STATUS_MASK)) {
        if (rtos_get_time() - start >= 2u) return false;
    }
    return !__atomic_load_n(&irq_error, __ATOMIC_ACQUIRE);
}

lv_result_t atomcam_ui_dma2d_blit(const lv_draw_sw_blend_image_dsc_t *dsc)
{
    /* Take only whole, contiguous screen rows. The preview normally arrives
     * as two 320x120 tiles. LVGL also calls this macro for swapped sources. */
    uintptr_t src = (uintptr_t)dsc->src_buf, dst = (uintptr_t)dsc->dest_buf;
    if (!screen || dsc->src_color_format != LV_COLOR_FORMAT_RGB565 ||
        dsc->dest_w != (int32_t)stride / 2 || dsc->dest_h < 8 || dsc->dest_h > UINT16_MAX ||
        dsc->src_stride != (int32_t)stride || dsc->dest_stride != (int32_t)stride ||
        ((src | dst) & 3u)) return LV_RESULT_INVALID;
    uint32_t bytes = stride * dsc->dest_h;
    if (bytes > screen_bytes || dst - screen > screen_bytes - bytes ||
        !psram_range(src, bytes) || (src < screen + screen_bytes && src + bytes > screen) ||
        rtos_get_semaphore(&owner, WAIT_MS) != BK_OK) return LV_RESULT_INVALID;

    static unsigned copies;
    lv_result_t result = LV_RESULT_INVALID;
    if (enabled && !bk_dma2d_is_transfer_busy()) {
        if (copy_rows(dsc)) {
            result = LV_RESULT_OK;
            if (++copies == 1 || copies % 512 == 0)
                BK_LOGI(TAG, "RGB565 M2M done=%u last=%dx%d\r\n", copies, dsc->dest_w, dsc->dest_h);
        } else {
            /* Never retry after an error: a late interrupt cannot satisfy a
             * later transfer. Quiesce DMA before LVGL rewrites these rows. */
            enabled = false;
            bk_dma2d_int_enable(IRQ_MASK, false);
            bk_dma2d_soft_reset();
            if (bk_dma2d_is_transfer_busy()) bk_reboot();
            BK_LOGW(TAG, "M2M %s after %u copies; using software\r\n",
                    __atomic_load_n(&irq_error, __ATOMIC_ACQUIRE) ? "error" : "timeout", copies);
        }
    }
    rtos_set_semaphore(&owner);
    return result;
}
