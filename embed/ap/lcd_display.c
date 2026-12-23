#include "lcd_display.h"

#include <components/system.h>
#include <media_service.h>
#include <driver/gpio.h>
#include <driver/lcd_types.h>
#include <driver/pwr_clk.h>
#include <os/os.h>
#include <components/avdk_utils/avdk_error.h>
#include "gpio_driver.h"
#include "lcd_panel_devices.h"

#define TAG "AtomCam LCD"
#define LCD_BACKLIGHT_GPIO GPIO_6
#define PANEL_WIDTH 320
#define PANEL_HEIGHT 240
#define CMD_RAMWR 0x2C
#define PANEL_INIT_MAX_PARAMS 14

/* ZJY280KP-IF36 vendor I8080 example, USE_HORIZONTAL=3. Panel registers
 * and the BK controller/frame stride must agree on the landscape geometry. */
static const struct {
    uint8_t cmd;
    uint8_t count;
    uint16_t delay_ms;
    uint8_t params[PANEL_INIT_MAX_PARAMS];
} panel_init_steps[] = {
    {0x01, 0, 150, {0}},                         /* SWRESET */
    {0x11, 0, 120, {0}},                         /* SLPOUT */
    {0x36, 1, 0, {0xA0}},                        /* MADCTL: reversed landscape, RGB */
    {0x3A, 1, 0, {0x05}},                        /* COLMOD: 16-bit MCU pixels */
    {0xB2, 5, 0, {0x0C, 0x0C, 0x00, 0x33, 0x33}},
    {0xB7, 1, 0, {0x46}},                        /* Gate voltage */
    {0xBB, 1, 0, {0x1B}},                        /* VCOM */
    {0xC0, 1, 0, {0x2C}},
    {0xC2, 1, 0, {0x01}},
    {0xC3, 1, 0, {0x0F}},
    {0xC4, 1, 0, {0x20}},
    {0xC6, 1, 0, {0x0F}},
    {0xD0, 2, 0, {0xA7, 0xA1}},
    {0xD0, 2, 0, {0xA4, 0xA1}},
    {0xD6, 1, 0, {0xA1}},
    {0xE0, 14, 0, {0xF0, 0x05, 0x0A, 0x08, 0x07, 0x23, 0x32,
                    0x54, 0x48, 0x37, 0x11, 0x11, 0x2C, 0x33}},
    {0xE1, 14, 0, {0xF0, 0x07, 0x0C, 0x09, 0x09, 0x25, 0x31,
                    0x44, 0x47, 0x38, 0x12, 0x12, 0x2E, 0x34}},
    {0x21, 0, 0, {0}},                          /* INVON */
    {0x2A, 4, 0, {0, 0, (PANEL_WIDTH - 1) >> 8, (PANEL_WIDTH - 1) & 0xff}},
    {0x2B, 4, 0, {0, 0, (PANEL_HEIGHT - 1) >> 8, (PANEL_HEIGHT - 1) & 0xff}},
    {0x29, 0, 20, {0}},                         /* DISPON */
};

/* SDK mcu_display_ctlr_open() does not propagate the panel callback status. */
static bool panel_ready;

static bk_err_t panel_init(const void *handle)
{
    const bk_lcd_i80_handle_t *bus = handle;
    if (!bus || !bus->write_cmd) return BK_FAIL;

    rtos_delay_milliseconds(120);
    for (unsigned i = 0; i < sizeof(panel_init_steps) / sizeof(panel_init_steps[0]); ++i) {
        uint8_t count = panel_init_steps[i].count;
        uint32_t params[PANEL_INIT_MAX_PARAMS];
        for (unsigned j = 0; j < count; ++j) params[j] = panel_init_steps[i].params[j];
        bk_err_t ret = bus->write_cmd(panel_init_steps[i].cmd, count ? params : NULL, count);
        if (ret != BK_OK) {
            BK_LOGE(TAG, "panel command 0x%02x failed: %d\r\n", panel_init_steps[i].cmd, ret);
            return ret;
        }
        if (panel_init_steps[i].delay_ms) rtos_delay_milliseconds(panel_init_steps[i].delay_ms);
    }
    panel_ready = true;
    return BK_OK;
}

static bk_err_t panel_off(const void *handle)
{
    const bk_lcd_i80_handle_t *bus = handle;
    return bus && bus->write_cmd ? bus->write_cmd(0x28, NULL, 0) : BK_FAIL;
}

static void panel_write_frame(const void *handle)
{
    const bk_lcd_i80_handle_t *bus = handle;
    if (bus && bus->write_cmd) bus->write_cmd(CMD_RAMWR, NULL, 0);
}

static const lcd_mcu_t panel_mcu = {
    /* ST7789P3 §7.4.1 requires a WR cycle of at least 66 ns. Use a
     * conservative host clock; check the actual WR timing at the FPC. */
    .clk = LCD_10M,
    /* The SDK's continuation callback is really a new full frame here. */
    .start_transfer = panel_write_frame,
    .continue_transfer = panel_write_frame,
};

static const lcd_device_t panel = {
    .id = LCD_DEVICE_ST7789T3,
    .name = "zjy280kp-if36",
    .type = LCD_TYPE_MCU8080,
    .width = PANEL_WIDTH,
    .height = PANEL_HEIGHT,
    .src_fmt = ATOMCAM_LCD_FRAME_FORMAT,
    .out_fmt = PIXEL_FMT_RGB565,
    .mcu = &panel_mcu,
    .init = panel_init,
    .off = panel_off,
};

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

bk_err_t atomcam_lcd_open(bk_display_ctlr_handle_t *display,
                          uint16_t *width, uint16_t *height)
{
    bk_err_t ret = backlight_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "backlight GPIO6 init failed: %d\r\n", ret);
        return ret;
    }

    media_service_init();
    bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_VIDP_LCD,
                                 PM_POWER_MODULE_STATE_ON);

    panel_ready = false;
    bk_display_mcu_ctlr_config_t config = {.lcd_device = &panel};
    ret = bk_display_mcu_new(display, &config);
    if (ret != AVDK_ERR_OK) {
        BK_LOGE(TAG, "ST7789T3 display create failed: %d\r\n", ret);
        return (bk_err_t)ret;
    }

    ret = bk_display_open(*display);
    if (ret != AVDK_ERR_OK) {
        BK_LOGE(TAG, "ST7789T3 display open failed: %d\r\n", ret);
        bk_display_delete(*display);
        return (bk_err_t)ret;
    }

    if (!panel_ready) {
        BK_LOGE(TAG, "ZJY280KP-IF36 initialization failed\r\n");
        bk_display_close(*display);
        bk_display_delete(*display);
        return BK_FAIL;
    }

    *width = panel.width;
    *height = panel.height;
    BK_LOGI(TAG, "ZJY280KP-IF36 %ux%u landscape, I8080 LCD_10M, RGB565\r\n",
            (unsigned)*width, (unsigned)*height);
    return BK_OK;
}
