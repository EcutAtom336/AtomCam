#include <string.h>
#include <components/system.h>
#include <components/bk_display.h>
#include <media_service.h>
#include <frame_buffer.h>
#include <driver/gpio.h>
#include <driver/pwr_clk.h>
#include <components/avdk_utils/avdk_error.h>
#include "gpio_driver.h"
#include "lcd_panel_devices.h"

#define TAG "AtomCam LCD"
#define LCD_BACKLIGHT_GPIO GPIO_6

static bk_display_ctlr_handle_t s_display;

static bk_err_t display_frame_free(void *frame)
{
    frame_buffer_display_free((frame_buffer_t *)frame);
    return BK_OK;
}

static bk_err_t backlight_init(void)
{
    bk_err_t ret = bk_gpio_driver_init();
    if (ret != BK_OK) {
        return ret;
    }

    /* AP owns the confirmed GPIO6 backlight now; remove any inherited mux. */
    ret = gpio_dev_unmap(LCD_BACKLIGHT_GPIO);
    if (ret != BK_OK) {
        return ret;
    }

    ret = bk_gpio_enable_output(LCD_BACKLIGHT_GPIO);
    if (ret == BK_OK) {
        ret = bk_gpio_set_output_high(LCD_BACKLIGHT_GPIO);
    }
    return ret;
}

static void fill_test_pattern(uint16_t *pixels, uint16_t width, uint16_t height)
{
    static const uint16_t colors[] = {
        0xF800, 0x07E0, 0x001F, 0xFFE0, 0xF81F, 0x07FF, 0xFFFF, 0x0000
    };
    const uint16_t bars = sizeof(colors) / sizeof(colors[0]);

    for (uint16_t y = 0; y < height; ++y) {
        for (uint16_t x = 0; x < width; ++x) {
            pixels[(size_t)y * width + x] = colors[(size_t)x * bars / width];
        }
    }
}

bk_err_t atomcam_lcd_init(void)
{
    bk_err_t ret = backlight_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "backlight GPIO6 init failed: %d\r\n", ret);
        return ret;
    }

    media_service_init();
    bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_VIDP_LCD,
                                 PM_POWER_MODULE_STATE_ON);

    bk_display_mcu_ctlr_config_t config = {0};
    config.lcd_device = &lcd_device_st7789t3;
    ret = bk_display_mcu_new(&s_display, &config);
    if (ret != AVDK_ERR_OK) {
        BK_LOGE(TAG, "ST7789T3 display create failed: %d\r\n", ret);
        return (bk_err_t)ret;
    }

    ret = bk_display_open(s_display);
    if (ret != AVDK_ERR_OK) {
        BK_LOGE(TAG, "ST7789T3 display open failed: %d\r\n", ret);
        return (bk_err_t)ret;
    }

    const uint32_t bytes = (uint32_t)lcd_device_st7789t3.width *
                           lcd_device_st7789t3.height * sizeof(uint16_t);
    frame_buffer_t *frame = frame_buffer_display_malloc(bytes);
    if (frame == NULL) {
        BK_LOGE(TAG, "display test frame allocation failed\r\n");
        return BK_FAIL;
    }

    frame->fmt = PIXEL_FMT_RGB565_LE;
    frame->width = lcd_device_st7789t3.width;
    frame->height = lcd_device_st7789t3.height;
    fill_test_pattern((uint16_t *)frame->frame, frame->width, frame->height);
    ret = bk_display_flush(s_display, frame, display_frame_free);
    if (ret != AVDK_ERR_OK) {
        display_frame_free(frame);
        BK_LOGE(TAG, "display test pattern flush failed: %d\r\n", ret);
        return (bk_err_t)ret;
    }

    BK_LOGI(TAG, "ST7789 240x320 ready; GPIO6 backlight on\r\n");
    return BK_OK;
}
