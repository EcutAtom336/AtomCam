#include "lcd_display.h"

#include <components/system.h>
#include <media_service.h>
#include <driver/gpio.h>
#include <driver/aon_rtc.h>
#include <driver/lcd_types.h>
#include <driver/pwr_clk.h>
#include <os/os.h>
#include <components/avdk_utils/avdk_error.h>
#include "gpio_driver.h"
#include "lcd_panel_devices.h"

#define TAG "AtomCam LCD"
#define LCD_BACKLIGHT_GPIO GPIO_6
#define PANEL_WIDTH 240
#define PANEL_HEIGHT 320
#define CMD_RAMWR 0x2C
#define PANEL_INIT_MAX_PARAMS 14

/* Native GRAM rows follow the gate scan. LVGL stays in landscape. */
static const struct {
    uint8_t cmd;
    uint8_t count;
    uint16_t delay_ms;
    uint8_t params[PANEL_INIT_MAX_PARAMS];
} panel_init_steps[] = {
    {0x01, 0, 150, {0}},                         /* SWRESET */
    {0x11, 0, 120, {0}},                         /* SLPOUT */
    {0x36, 1, 0, {0x00}},                        /* MADCTL: native, RGB */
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

/* SDK clock selection, not measured WR. */
#ifndef ATOMCAM_LCD_MHZ
#define ATOMCAM_LCD_MHZ 30
#endif
#define LCD_CLOCK_ENUM(mhz) LCD_##mhz##M
#define LCD_CLOCK(mhz) LCD_CLOCK_ENUM(mhz)

/* BK7258 gpio_ll_set_io_mode: bits 3:2 = 00 output, 11 input;
 * bit 1 is the output latch. Switch mux and direction in one write. */
enum { PIN_CS = GPIO_22, PIN_RS = GPIO_24, PIN_WR = GPIO_25, PIN_RD = GPIO_26,
       PIN_LOW = 0, PIN_HIGH = 2, PIN_INPUT = 12 };

static void bus_delay(void)
{
    for (volatile unsigned i = 0; i < 128; ++i) { }
}

static uint16_t read_scanline(void)
{
    bk_gpio_set_value(PIN_RS, PIN_LOW);
    for (unsigned bit = 0; bit < 8; ++bit)
        bk_gpio_set_value(GPIO_47 - bit, ((0x45u >> bit) & 1u) ? PIN_HIGH : PIN_LOW);
    bk_gpio_set_value(PIN_CS, PIN_LOW);
    bk_gpio_set_value(PIN_WR, PIN_LOW);
    bus_delay();
    bk_gpio_set_value(PIN_WR, PIN_HIGH);
    bus_delay();
    for (unsigned bit = 0; bit < 8; ++bit)
        bk_gpio_set_value(GPIO_47 - bit, PIN_INPUT);
    bk_gpio_set_value(PIN_RS, PIN_HIGH);
    uint16_t line = 0;
    for (unsigned cycle = 0; cycle < 3; ++cycle) {
        bk_gpio_set_value(PIN_RD, PIN_LOW);
        bus_delay();
        if (cycle != 0) { /* dummy, MSB, LSB */
            for (unsigned pin = GPIO_40; pin <= GPIO_47; ++pin)
                line = (line << 1) | (bk_gpio_get_value(pin) & 1u);
        }
        bk_gpio_set_value(PIN_RD, PIN_HIGH);
        bus_delay();
    }
    bk_gpio_set_value(PIN_CS, PIN_HIGH);
    return line;
}

/* Borrow only between transfers. Leave RESET (P23) alone. */
static const gpio_id_t pins[] = { PIN_CS, PIN_RD, PIN_WR, PIN_RS,
    GPIO_40, GPIO_41, GPIO_42, GPIO_43, GPIO_44, GPIO_45, GPIO_46, GPIO_47 };
enum { PIN_COUNT = sizeof(pins) / sizeof(pins[0]) };

static void begin_read(uint32_t *saved)
{
    for (unsigned i = 0; i < PIN_COUNT; ++i) {
        saved[i] = bk_gpio_get_value(pins[i]);
        bk_gpio_set_value(pins[i], i < 4 ? PIN_HIGH : PIN_INPUT);
    }
}

static void end_read(const uint32_t *saved)
{
    /* Restore CS last, with RD high during data bus turnaround. */
    for (unsigned i = PIN_COUNT; i > 0; --i)
        bk_gpio_set_value(pins[i - 1], saved[i - 1]);
}

static void probe_scanline(void)
{
    uint32_t saved[PIN_COUNT];
    begin_read(saved);
    uint16_t samples[16];
    uint32_t start = bk_aon_rtc_get_us();
    for (unsigned i = 0; i < 16; ++i) {
        if (i) rtos_delay_milliseconds(2);
        samples[i] = read_scanline();
    }
    uint32_t elapsed = (uint32_t)bk_aon_rtc_get_us() - start;
    end_read(saved);
    for (unsigned i = 0; i < 16; i += 8) {
        BK_LOGI(TAG, "GSCAN %u us [%u]: %u %u %u %u %u %u %u %u\r\n",
                elapsed, i, samples[i], samples[i+1], samples[i+2], samples[i+3],
                samples[i+4], samples[i+5], samples[i+6], samples[i+7]);
    }
}

/* At 30M one write takes ~10.9 ms vs ~15.8 ms of active scan.
 * Start late in the previous scan, so the writer stays behind it but
 * ahead of the next one. SDK serializes RAMWR callbacks in its LCD task. */
static bool wait_scan_window(void)
{
    uint32_t saved[PIN_COUNT];
    uint32_t start = bk_aon_rtc_get_us();
    begin_read(saved);
    bool ready = false;
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        uint32_t before = bk_aon_rtc_get_us();
        if (before - start >= 22000u) break;
        uint16_t line = read_scanline();
        if (line >= 344) break;
        if (line >= 286 && line <= 334) {
            if ((uint32_t)bk_aon_rtc_get_us() - before > 300u) continue;
            ready = true;
            break;
        }
        rtos_delay_milliseconds(line < 230 ? 2 : 1);
    }
    end_read(saved);
    return ready;
}

static volatile uint32_t ramwr_us, transfer_us;

void atomcam_lcd_replacement_done(void)
{
    /* SDK releases the previous frame at the replacement frame's EOF. */
    transfer_us = (uint32_t)bk_aon_rtc_get_us() - ramwr_us;
}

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
    probe_scanline();
    panel_ready = true;
    return BK_OK;
}

static bk_err_t panel_off(const void *handle)
{
    const bk_lcd_i80_handle_t *bus = handle;
    atomcam_lcd_backlight(false);
    if (!bus || !bus->write_cmd || bus->write_cmd(0x28, NULL, 0) != BK_OK) return BK_FAIL;
    bk_err_t ret = bus->write_cmd(0x10, NULL, 0); /* ST7789 SLPIN */
    rtos_delay_milliseconds(120);
    return ret;
}

static void panel_write_frame(const void *handle)
{
    const bk_lcd_i80_handle_t *bus = handle;
    if (!bus || !bus->write_cmd) return;
    static unsigned count;
    static uint32_t sum, peak, misses, wait_peak;
    uint32_t us = transfer_us;
    transfer_us = 0;
    if (us) {
        sum += us;
        if (us > peak) peak = us;
        if (++count == 60) {
            BK_LOGI(TAG, "RAMWR to EOF (60): avg=%u max=%u us\r\n", sum / count, peak);
            BK_LOGI(TAG, "GSCAN sync: misses=%u max_wait=%u us\r\n", misses, wait_peak);
            count = sum = peak = misses = wait_peak = 0;
        }
    }
    uint32_t start = bk_aon_rtc_get_us();
    if (!wait_scan_window()) ++misses; /* Fail open, never stall the UI. */
    ramwr_us = bk_aon_rtc_get_us();
    uint32_t waited = ramwr_us - start;
    if (waited > wait_peak) wait_peak = waited;
    bus->write_cmd(CMD_RAMWR, NULL, 0);
}

static const lcd_mcu_t panel_mcu = {
    /* ST7789P3 §7.4.1: verify WR >= 66 ns at the FPC. */
    .clk = LCD_CLOCK(ATOMCAM_LCD_MHZ),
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

bk_err_t atomcam_lcd_backlight(bool on)
{
    return bk_gpio_set_output_value(LCD_BACKLIGHT_GPIO, on);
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
        ret = atomcam_lcd_backlight(true);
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

    *width = panel.height;
    *height = panel.width;
    BK_LOGI(TAG, "ZJY280KP-IF36 %ux%u landscape, I8080 LCD_%uM, RGB565 native-sync\r\n",
            (unsigned)*width, (unsigned)*height, ATOMCAM_LCD_MHZ);
    return BK_OK;
}
