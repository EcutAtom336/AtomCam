#include "storage_probe.h"

#include <common/bk_include.h>
#include <bk_misc.h>
#include <components/system.h>
#include <driver/gpio.h>
#include <driver/sd_card.h>
#include <driver/sdio_host.h>
#include <os/os.h>
#include "gpio_driver.h"

#define TAG "AtomCam storage"
#define NAND_CLK  GPIO_2  /* U5 CLK through R26 */
#define NAND_CS   GPIO_3  /* U5 DAT3 */
#define NAND_MOSI GPIO_4  /* U5 CMD */
#define NAND_MISO GPIO_5  /* U5 DAT0 */
#define TF_DET    GPIO_8  /* U6 mechanical detect, active low */

#define SD_R1_IDLE       0x01u
#define SD_R1_ILLEGAL    0x04u
#define SD_OCR_READY     (1u << 31)
#define SD_OCR_CCS       (1u << 30)
#define SD_OCR_2V8       (3u << 15) /* 2.7–2.8 V or 2.8–2.9 V */
#define SD_IF_COND       0x1AAu    /* 2.7–3.6 V + check pattern */
#define SD_REG_BYTES     16

static bk_err_t setup_gpio(gpio_id_t pin, bool output, bool idle_high)
{
    bk_err_t ret = gpio_dev_unmap(pin);
    if (ret == BK_OK) {
        /* Board provides the TF_DET pull-up; SD NAND DAT0 needs a defined
         * level while the device is deselected or not responding. */
        ret = pin == NAND_MISO ? bk_gpio_pull_up(pin) : bk_gpio_disable_pull(pin);
    }
    if (ret == BK_OK) ret = output ? bk_gpio_enable_output(pin) : bk_gpio_enable_input(pin);
    if (ret == BK_OK && output) ret = bk_gpio_set_output_value(pin, idle_high);
    return ret;
}

/* Boot probe only. Use mode 0 with software CS and explicit 0xFF dummy bytes;
 * the SDK's basic SPI transmit API separates TX and RX into two phases. */
static uint8_t nand_spi_byte(uint8_t tx)
{
    uint8_t rx = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
        bk_gpio_set_output_value(NAND_MOSI, (tx & 0x80u) != 0);
        bk_delay_us(2);
        bk_gpio_set_output_high(NAND_CLK);
        bk_delay_us(2);
        rx = (uint8_t)((rx << 1) | bk_gpio_get_input(NAND_MISO));
        bk_gpio_set_output_low(NAND_CLK);
        tx <<= 1;
    }
    return rx;
}

/* CRC7 followed by the required end bit. CMD0 and CMD8 check CRC in SPI mode. */
static uint8_t sd_cmd_crc(const uint8_t *bytes, unsigned count)
{
    uint8_t crc = 0;
    for (unsigned i = 0; i < count; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (uint8_t)((crc << 1) ^ ((crc & 0x80u) ? 0x12u : 0));
        }
    }
    return crc | 1u;
}

/* Keep CS asserted for any following R3/R7 or data response. */
static uint8_t nand_spi_cmd(uint8_t cmd, uint32_t arg)
{
    uint8_t frame[] = {0x40u | cmd, arg >> 24, arg >> 16, arg >> 8, arg, 0};
    frame[5] = sd_cmd_crc(frame, 5);
    bk_gpio_set_output_low(NAND_CS);
    (void)nand_spi_byte(0xFF);
    for (unsigned i = 0; i < sizeof(frame); ++i) {
        (void)nand_spi_byte(frame[i]);
    }
    for (unsigned i = 0; i < 8; ++i) {
        uint8_t r1 = nand_spi_byte(0xFF);
        if (!(r1 & 0x80u)) return r1;
    }
    return 0xFF;
}

static void nand_spi_end(void)
{
    bk_gpio_set_output_high(NAND_CS);
    (void)nand_spi_byte(0xFF);
}

static uint32_t nand_spi_read_u32(void)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) value = (value << 8) | nand_spi_byte(0xFF);
    return value;
}

static bool nand_read_register(uint8_t cmd, uint8_t reg[SD_REG_BYTES])
{
    uint8_t r1 = nand_spi_cmd(cmd, 0);
    uint8_t token = 0xFF;
    if (r1 == 0) {
        uint32_t start = rtos_get_time();
        do {
            token = nand_spi_byte(0xFF);
        } while (token == 0xFF && rtos_get_time() - start < 100u);
    }
    if (token != 0xFE) {
        nand_spi_end();
        BK_LOGW(TAG, "onboard SD NAND CMD%u failed (R1=0x%02x, token=0x%02x)\r\n",
                (unsigned)cmd, (unsigned)r1, (unsigned)token);
        return false;
    }

    uint16_t crc = 0;
    for (unsigned i = 0; i < SD_REG_BYTES; ++i) {
        reg[i] = nand_spi_byte(0xFF);
        crc ^= (uint16_t)reg[i] << 8;
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000u) ? 0x1021u : 0));
        }
    }
    uint16_t wire_crc = (uint16_t)nand_spi_byte(0xFF) << 8;
    wire_crc |= nand_spi_byte(0xFF);
    nand_spi_end();
    if (crc != wire_crc) {
        BK_LOGW(TAG, "onboard SD NAND CMD%u data CRC mismatch\r\n", (unsigned)cmd);
        return false;
    }
    return true;
}

static uint32_t nand_csd_sectors(const uint8_t csd[SD_REG_BYTES])
{
    switch (csd[0] >> 6) {
    case 0: { /* CSD v1: (C_SIZE + 1) * 2^(C_SIZE_MULT+2) * 2^READ_BL_LEN */
        unsigned read_bl_len = csd[5] & 0xFu;
        if (read_bl_len < 9 || read_bl_len > 11) return 0;
        uint32_t c_size = ((uint32_t)(csd[6] & 3u) << 10) | ((uint32_t)csd[7] << 2) | (csd[8] >> 6);
        unsigned mult = ((csd[9] & 3u) << 1) | (csd[10] >> 7);
        return (c_size + 1) << (mult + 2 + read_bl_len - 9);
    }
    case 1: { /* CSD v2 as documented for MKDV4GCL-ABB: units of 512 KiB */
        uint32_t c_size = ((uint32_t)(csd[7] & 0x3Fu) << 16) | ((uint32_t)csd[8] << 8) | csd[9];
        return (c_size + 1) << 10;
    }
    default:
        return 0;
    }
}

static void probe_onboard_nand(void)
{
    /* Deselect before driving CLK; GPIO2–5 are independent of the TF SDIO bus. */
    bk_err_t ret = setup_gpio(NAND_CS, true, true);
    if (ret == BK_OK) ret = setup_gpio(NAND_CLK, true, false);
    if (ret == BK_OK) ret = setup_gpio(NAND_MOSI, true, true);
    if (ret == BK_OK) ret = setup_gpio(NAND_MISO, false, false);
    if (ret != BK_OK) {
        BK_LOGW(TAG, "onboard SD NAND GPIO setup failed: %d\r\n", (int)ret);
        return;
    }

    rtos_delay_milliseconds(40);
    for (unsigned i = 0; i < 10; ++i) (void)nand_spi_byte(0xFF); /* >=74 clocks, CS/MOSI high */

    uint8_t r1;
    unsigned cmd = 0;
    for (unsigned i = 0; ; ++i) {
        r1 = nand_spi_cmd(0, 0);
        nand_spi_end();
        if (r1 == SD_R1_IDLE) break;
        if (i == 4) goto command_failed;
        rtos_delay_milliseconds(10);
    }

    cmd = 8;
    r1 = nand_spi_cmd(8, SD_IF_COND);
    bool v2 = r1 == SD_R1_IDLE;
    uint32_t r7 = v2 ? nand_spi_read_u32() : 0;
    nand_spi_end();
    if (!v2 && r1 != (SD_R1_IDLE | SD_R1_ILLEGAL)) goto command_failed;
    if (v2 && (r7 & 0xFFFu) != SD_IF_COND) {
        BK_LOGW(TAG, "onboard SD NAND CMD8 voltage/echo mismatch (R7=0x%08lx)\r\n", (unsigned long)r7);
        return;
    }

    uint32_t start = rtos_get_time();
    do {
        cmd = 55;
        r1 = nand_spi_cmd(55, 0);
        nand_spi_end();
        if (r1 != 0 && r1 != SD_R1_IDLE) goto command_failed;
        cmd = 41; /* ACMD41, following CMD55 */
        r1 = nand_spi_cmd(41, v2 ? SD_OCR_CCS : 0);
        nand_spi_end();
        if (r1 == 0) break;
        if (r1 != SD_R1_IDLE) goto command_failed;
        rtos_delay_milliseconds(10);
    } while (rtos_get_time() - start < 1000u);
    if (r1 != 0) goto command_failed;

    cmd = 58;
    r1 = nand_spi_cmd(58, 0);
    uint32_t ocr = r1 == 0 ? nand_spi_read_u32() : 0;
    nand_spi_end();
    if (r1 != 0) goto command_failed;
    if (!(ocr & SD_OCR_READY) || !(ocr & SD_OCR_2V8)) {
        BK_LOGW(TAG, "onboard SD NAND not ready/unsupported voltage (OCR=0x%08lx)\r\n", (unsigned long)ocr);
        return;
    }

    uint8_t cid[SD_REG_BYTES], csd[SD_REG_BYTES];
    if (!nand_read_register(10, cid) || !nand_read_register(9, csd)) return;
    uint32_t sectors = nand_csd_sectors(csd);
    if (!sectors) {
        BK_LOGW(TAG, "onboard SD NAND invalid/unsupported CSD (structure=%u)\r\n", (unsigned)(csd[0] >> 6));
        return;
    }
    BK_LOGI(TAG, "onboard SD NAND detected (SPI, MID=0x%02x, OCR=0x%08lx, %lu sectors, %lu MiB)\r\n",
            (unsigned)cid[0], (unsigned long)ocr, (unsigned long)sectors, (unsigned long)(sectors / 2048u));
    return;

command_failed:
    BK_LOGW(TAG, "onboard SD NAND init failed at CMD%u (R1=0x%02x)\r\n", cmd, (unsigned)r1);
}

static void probe_tf_card(void)
{
    bk_err_t ret = setup_gpio(TF_DET, false, false);
    if (ret != BK_OK) {
        BK_LOGW(TAG, "TF detect GPIO8 setup failed: %d\r\n", (int)ret);
        return;
    }
    bool empty = bk_gpio_get_input(TF_DET);
    rtos_delay_milliseconds(20);
    if (empty != bk_gpio_get_input(TF_DET)) {
        BK_LOGW(TAG, "TF detect unstable (GPIO8); re-seat card and reboot\r\n");
        return;
    }
    if (empty) {
        BK_LOGI(TAG, "TF card not inserted (GPIO8 high)\r\n");
        return;
    }

    ret = bk_sdio_host_driver_init();
    if (ret == BK_OK) ret = bk_sd_card_init();
    if (ret != BK_OK) {
        BK_LOGW(TAG, "TF card inserted but SDIO init failed: %d\r\n", (int)ret);
        return;
    }

    uint32_t sectors = bk_sd_card_get_card_size();
    if (sectors) {
        BK_LOGI(TAG, "TF card detected (SDIO 4-bit, %lu sectors, %lu MiB)\r\n",
                (unsigned long)sectors, (unsigned long)(sectors / 2048u));
    } else {
        BK_LOGW(TAG, "TF card responded but CSD capacity is invalid/unsupported\r\n");
    }
    ret = bk_sd_card_deinit();
    if (ret != BK_OK) BK_LOGW(TAG, "TF SDIO deinit failed: %d\r\n", (int)ret);
}

void atomcam_storage_boot(void)
{
    probe_onboard_nand();
    probe_tf_card();
}
