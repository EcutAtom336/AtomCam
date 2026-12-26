#include "atomcam_gc2145.h"
#include "gc2145.h"
#include "gc2145_port.h"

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
#define GC2145_TIMEOUT_MS 30

static bool sensor_initialized;
static bool bus_open;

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
    BK_LOGI(TAG, "GC2145 MCLK configured: GPIO27 AUXS_CIS, nominal 24 MHz (source=3 divider=20)\r\n");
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

static bk_err_t open_bus(void)
{
    if (bus_open) return BK_OK;
    const i2c_config_t config = {.baud_rate = I2C_BAUD_RATE_100KHZ, .addr_mode = I2C_ADDR_MODE_7BIT};
    bk_err_t ret = bk_i2c_init(CAMERA_I2C, &config);
    bus_open = ret == BK_OK;
    return ret;
}

static bk_err_t close_bus(void)
{
    if (!bus_open) return BK_OK;
    bk_err_t ret = bk_i2c_deinit(CAMERA_I2C);
    bus_open = false;
    if (ret != BK_OK) BK_LOGW(TAG, "GC2145 I2C1 release failed: %d\r\n", (int)ret);
    return ret;
}

static bk_err_t transfer_reg(uint8_t reg, uint8_t *value, bool read)
{
    /* Serialized on the boot/camera owner. The ISR retains the data pointer,
     * so the transfer byte must survive even if a semaphore wait times out. */
    static uint8_t data;
    data = read ? 0 : *value;
    const i2c_mem_param_t param = {
        .dev_addr = GC2145_SCCB_ADDR,
        .mem_addr = reg,
        .mem_addr_size = I2C_MEM_ADDR_SIZE_8BIT,
        .data = &data,
        .data_size = 1,
        .timeout_ms = GC2145_TIMEOUT_MS,
    };
    bk_err_t ret = read ? bk_i2c_memory_read(CAMERA_I2C, &param)
                        : bk_i2c_memory_write(CAMERA_I2C, &param);
    if (read && ret == BK_OK) *value = data;
    if (ret != BK_OK) BK_LOGW(TAG, "GC2145 SCCB %s reg=0x%02x failed: %d\r\n",
                              read ? "read" : "write", reg, (int)ret);
    return ret;
}

int gc2145_port_read(uint8_t reg, uint8_t *value)
{
    return transfer_reg(reg, value, true);
}

int gc2145_port_write(uint8_t reg, uint8_t value)
{
    return transfer_reg(reg, &value, false);
}

void gc2145_port_delay_ms(unsigned ms)
{
    rtos_delay_milliseconds(ms);
}

void gc2145_port_mismatch(uint8_t reg, uint8_t actual, uint8_t expected)
{
    BK_LOGW(TAG, "GC2145 register 0x%02X=0x%02X expected 0x%02X\r\n", reg, actual, expected);
}

static bk_err_t boot_once(void)
{
    const char *stage;
    bk_err_t ret = prepare_sensor(&stage);
    if (ret != BK_OK) {
        BK_LOGW(TAG, "GC2145 probe skipped: %s failed (%d)\r\n", stage, (int)ret);
        stop_sensor();
        return ret;
    }

    /* Only the sensor owns I2C1 until shutdown. */
    ret = open_bus();
    if (ret != BK_OK) {
        BK_LOGW(TAG, "GC2145 probe skipped: I2C1 setup failed (%d)\r\n", (int)ret);
        stop_sensor();
        return ret;
    }

    uint16_t id;
    ret = gc2145_read_id(&id);
    if (ret == BK_OK && id != GC2145_CHIP_ID) {
        BK_LOGW(TAG, "GC2145 not detected: unexpected ID 0x%04X\r\n", (unsigned)id);
        ret = BK_ERR_NOT_FOUND;
    }
    if (ret == BK_OK) {
        BK_LOGI(TAG, "GC2145 detected (id=0x%04X, I2C1 addr=0x%02X)\r\n",
                (unsigned)id, GC2145_SCCB_ADDR);
        ret = gc2145_init(ATOMCAM_GC2145_WIDTH, ATOMCAM_GC2145_HEIGHT, GC2145_YUYV);
    }
    if (ret != BK_OK) {
        (void)close_bus();
        stop_sensor();
        return ret;
    }
    BK_LOGI(TAG, "GC2145 %ux%u YUYV ready\r\n",
            (unsigned)ATOMCAM_GC2145_WIDTH, (unsigned)ATOMCAM_GC2145_HEIGHT);
    uint8_t pll, div;
    if (gc2145_port_read(0xf8, &pll) == BK_OK && gc2145_port_read(0xfa, &div) == BK_OK)
        BK_LOGI(TAG, "GC2145 clock F8=0x%02X FA=0x%02X\r\n", (unsigned)pll, (unsigned)div);
    sensor_initialized = true;
    return BK_OK;
}

bk_err_t atomcam_gc2145_boot(void)
{
    if (sensor_initialized) return BK_OK;
    bk_err_t ret = boot_once();
    if (ret == BK_OK) return BK_OK;
    /* boot_once releases I2C and asserts PWDN/RESETB on failure. Retry
     * the entire sequence rather than continuing a partial register table. */
    BK_LOGW(TAG, "GC2145 boot failed (%d), retrying after 100 ms\r\n", (int)ret);
    rtos_delay_milliseconds(100);
    ret = boot_once();
    BK_LOGI(TAG, "GC2145 boot retry result=%d\r\n", (int)ret);
    return ret;
}

void atomcam_gc2145_shutdown(void)
{
    if (!sensor_initialized) return;
    (void)close_bus();
    stop_sensor();
    sensor_initialized = false;
}
