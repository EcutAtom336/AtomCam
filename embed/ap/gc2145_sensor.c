#include "gc2145_sensor.h"
#include "gc2145_regs.h"

#include <components/system.h>
#include <driver/gpio.h>
#include <driver/i2c.h>
#include <os/os.h>
#include "gpio_driver.h"
#include "sys_driver.h"

#define TAG "AtomCam GC2145"
#define CAMERA_I2C I2C_ID_1
#define CAMERA_MCLK GPIO_27
#define CAMERA_PWDN GPIO_54
#define CAMERA_RESETB GPIO_55
#define GC2145_ADDR 0x3c
#define GC2145_ID_HIGH_REG 0xf0
#define GC2145_ID_LOW_REG 0xf1
#define GC2145_CHIP_ID 0x2145
#define GC2145_TIMEOUT_MS 30

static bk_err_t configure_output(gpio_id_t pin, bool high)
{
    bk_err_t ret = gpio_dev_unmap(pin);
    if (ret != BK_OK) return ret;
    /* Unmapping disables output. BK7258 rejects level writes until the
     * pin is in output mode (BK_ERR_GPIO_NOT_OUTPUT_MODE). */
    ret = bk_gpio_enable_output(pin);
    if (ret != BK_OK) return ret;
    return high ? bk_gpio_set_output_high(pin) : bk_gpio_set_output_low(pin);
}

static bk_err_t prepare_sensor(const char **stage)
{
    *stage = "assert RESETB GPIO55";
    bk_err_t ret = configure_output(CAMERA_RESETB, false);
    if (ret != BK_OK) return ret;
    *stage = "assert PWDN GPIO54";
    ret = configure_output(CAMERA_PWDN, true);
    if (ret != BK_OK) return ret;
    rtos_delay_milliseconds(10);

    *stage = "map MCLK GPIO27";
    ret = gpio_dev_map(CAMERA_MCLK, GPIO_DEV_CLK_AUXS_CIS);
    if (ret != BK_OK) return ret;
    *stage = "start 24 MHz MCLK";
    /* Same 24 MHz source/divider as the BK SDK's dvp_camera_mclk_enable. */
    if (sys_drv_set_auxs_cis(3, 19) != SYS_DRV_SUCCESS ||
        sys_drv_set_cis_auxs_clk_en(1) != SYS_DRV_SUCCESS) {
        return BK_FAIL;
    }
    rtos_delay_milliseconds(10);

    *stage = "release PWDN GPIO54";
    ret = bk_gpio_set_output_low(CAMERA_PWDN);
    if (ret != BK_OK) return ret;
    rtos_delay_milliseconds(10);
    *stage = "release RESETB GPIO55";
    ret = bk_gpio_set_output_high(CAMERA_RESETB);
    if (ret != BK_OK) return ret;
    rtos_delay_milliseconds(10);
    return BK_OK;
}

static void stop_sensor(void)
{
    bk_gpio_set_output_high(CAMERA_PWDN);
    bk_gpio_set_output_low(CAMERA_RESETB);
    sys_drv_set_cis_auxs_clk_en(0);
    gpio_dev_unmap(CAMERA_MCLK);
}

static bk_err_t transfer_reg(uint8_t reg, uint8_t *value, bool read)
{
    /* Boot-only, serialized access. The SDK's ISR retains the data pointer,
     * so the transfer byte must survive even if a semaphore wait times out. */
    static uint8_t data;
    data = read ? 0 : *value;
    const i2c_mem_param_t param = {
        .dev_addr = GC2145_ADDR,
        .mem_addr = reg,
        .mem_addr_size = I2C_MEM_ADDR_SIZE_8BIT,
        .data = &data,
        .data_size = 1,
        .timeout_ms = GC2145_TIMEOUT_MS,
    };
    bk_err_t ret = read ? bk_i2c_memory_read(CAMERA_I2C, &param)
                        : bk_i2c_memory_write(CAMERA_I2C, &param);
    if (read && ret == BK_OK) *value = data;
    return ret;
}

static bk_err_t detect_sensor(void)
{
    uint8_t high = 0, low = 0;
    uint8_t reg = GC2145_ID_HIGH_REG;
    bk_err_t ret = transfer_reg(reg, &high, true);
    if (ret == BK_OK) {
        reg = GC2145_ID_LOW_REG;
        ret = transfer_reg(reg, &low, true);
    }
    if (ret != BK_OK) {
        BK_LOGW(TAG, "GC2145 not detected: I2C1 addr=0x%02X reg=0x%02X read failed (%d)\r\n",
                GC2145_ADDR, (unsigned)reg, (int)ret);
        return ret;
    }

    unsigned id = ((unsigned)high << 8) | low;
    if (id != GC2145_CHIP_ID) {
        BK_LOGW(TAG, "GC2145 not detected: unexpected ID 0x%04X (expected 0x%04X)\r\n",
                id, GC2145_CHIP_ID);
        return BK_ERR_NOT_FOUND;
    }
    BK_LOGI(TAG, "GC2145 detected (id=0x%04X, I2C1 addr=0x%02X)\r\n", id, GC2145_ADDR);
    return BK_OK;
}

static bk_err_t load_registers(void)
{
    for (const sensor_reg_t *entry = gc2145_init_regs;
         entry->reg != 0xff || entry->val != 0xff; ++entry) {
        uint8_t value = entry->val;
        bk_err_t ret = transfer_reg(entry->reg, &value, false);
        if (ret != BK_OK) {
            BK_LOGW(TAG, "GC2145 init failed: table entry %u reg=0x%02X (%d)\r\n",
                    (unsigned)(entry - gc2145_init_regs), (unsigned)entry->reg, (int)ret);
            return ret;
        }
    }
    BK_LOGI(TAG, "GC2145 sensor initialized (DVP capture off)\r\n");
    return BK_OK;
}

bk_err_t atomcam_gc2145_boot(void)
{
    const char *stage;
    bk_err_t ret = prepare_sensor(&stage);
    if (ret != BK_OK) {
        BK_LOGW(TAG, "GC2145 probe skipped: %s failed (%d)\r\n", stage, (int)ret);
        stop_sensor();
        return ret;
    }

    /* bk_init() starts the I2C driver. The AP GPIO table maps I2C1 to P0/P1. */
    const i2c_config_t config = {
        .baud_rate = I2C_BAUD_RATE_100KHZ,
        .addr_mode = I2C_ADDR_MODE_7BIT,
    };
    ret = bk_i2c_init(CAMERA_I2C, &config);
    if (ret != BK_OK) {
        BK_LOGW(TAG, "GC2145 probe skipped: I2C1 setup failed (%d)\r\n", (int)ret);
        stop_sensor();
        return ret;
    }

    ret = detect_sensor();
    if (ret == BK_OK) ret = load_registers();
    if (ret != BK_OK) stop_sensor();
    bk_err_t close_ret = bk_i2c_deinit(CAMERA_I2C);
    if (close_ret != BK_OK) {
        BK_LOGW(TAG, "I2C1 release failed (%d)\r\n", (int)close_ret);
    }
    return ret == BK_OK ? close_ret : ret;
}
