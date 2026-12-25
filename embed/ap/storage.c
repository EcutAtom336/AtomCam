#include "storage.h"
#include "diskio.h"

#include <string.h>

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
#define SD_OCR_CCS       (1u << 30) /* Also HCS in ACMD41 */
#define SD_OCR_2V8       (3u << 15) /* 2.7–2.8 V or 2.8–2.9 V */
#define SD_IF_COND       0x1AAu    /* 2.7–3.6 V + check pattern */
#define SD_REG_BYTES     16
#define SECTOR_SIZE      512u
#define SD_DATA_START    0xFEu
#define SD_WRITE_TIMEOUT_MS 500u
#define TF_POLL_MS          20u
#define TF_DEBOUNCE_MS      50u
#define TF_FORMAT_BUDGET_MS 180000u

enum { DISK_NAND = ATOMCAM_STORAGE_INTERNAL_DRIVE, DISK_TF = ATOMCAM_STORAGE_EXTERNAL_DRIVE };
static FATFS volumes[FF_VOLUMES];
static uint32_t sector_counts[FF_VOLUMES];
static bool nand_block_addressed;
static bool nand_write_protected;
static unsigned nand_spi_half_us = 2;
static bool tf_detect_ready;
static bool tf_removed;
static uint32_t tf_removed_at;
static beken_mutex_t storage_mutex;
static atomcam_tf_boot_status_t tf_boot_status;
static uint8_t tf_bounce[SECTOR_SIZE] __attribute__((aligned(4)));
static uint8_t tf_mkfs_work[4096] __attribute__((aligned(4)));
static uint8_t tf_probe_sector[SECTOR_SIZE] __attribute__((aligned(4)));
static uint32_t tf_probe_sectors;
/* The lower three bits hold the state; the high bits identify this offer. */
static uint32_t tf_format_token;
static uint32_t io_started_ms, io_budget_ms; /* behind storage_mutex */

static bool io_expired(void)
{
    return io_budget_ms && rtos_get_time() - io_started_ms >= io_budget_ms;
}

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

/* Mode 0 with software CS and explicit 0xFF dummy bytes; the SDK's basic
 * SPI transmit API separates TX and RX into two phases. */
static uint8_t nand_spi_byte(uint8_t tx)
{
    uint8_t rx = 0;
    const unsigned half_us = nand_spi_half_us;
    for (unsigned bit = 0; bit < 8; ++bit) {
        if (tx & 0x80u) bk_gpio_set_output_high(NAND_MOSI);
        else bk_gpio_set_output_low(NAND_MOSI);
        bk_delay_us(half_us);
        bk_gpio_set_output_high(NAND_CLK);
        bk_delay_us(half_us);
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

/* A write may leave the card driving DAT0 low while programming. */
static bool nand_spi_wait_ready(void)
{
    uint32_t start = rtos_get_time();
    do {
        if (nand_spi_byte(0xFF) == 0xFF) return true;
    } while (!io_expired() && rtos_get_time() - start < SD_WRITE_TIMEOUT_MS);
    return false;
}

/* Keep CS asserted for any following R2/R3/R7 or data response. */
static uint8_t nand_spi_cmd(uint8_t cmd, uint32_t arg)
{
    uint8_t frame[] = {0x40u | cmd, arg >> 24, arg >> 16, arg >> 8, arg, 0};
    frame[5] = sd_cmd_crc(frame, 5);
    bk_gpio_set_output_low(NAND_CS);
    if (!nand_spi_wait_ready()) return 0xFF;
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

static uint16_t sd_data_crc(uint16_t crc, uint8_t byte)
{
    crc ^= (uint16_t)byte << 8;
    for (unsigned bit = 0; bit < 8; ++bit) {
        crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000u) ? 0x1021u : 0));
    }
    return crc;
}

/* CMD9/10 return a 16-byte register; CMD17 returns a 512-byte sector. */
static bool nand_read_data(uint8_t cmd, uint32_t arg, uint8_t *data, unsigned len)
{
    uint8_t r1 = nand_spi_cmd(cmd, arg);
    uint8_t token = 0xFF;
    if (r1 == 0) {
        uint32_t start = rtos_get_time();
        do {
            token = nand_spi_byte(0xFF);
        } while (token == 0xFF && rtos_get_time() - start < 100u);
    }
    if (token != SD_DATA_START) {
        nand_spi_end();
        BK_LOGW(TAG, "onboard SD NAND CMD%u failed (R1=0x%02x, token=0x%02x)\r\n",
                (unsigned)cmd, (unsigned)r1, (unsigned)token);
        return false;
    }

    uint16_t crc = 0;
    for (unsigned i = 0; i < len; ++i) {
        data[i] = nand_spi_byte(0xFF);
        crc = sd_data_crc(crc, data[i]);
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

static uint32_t init_onboard_nand(void)
{
    nand_spi_half_us = 2; /* Keep identification under the 400 kHz limit. */
    /* Deselect before driving CLK; GPIO2–5 are independent of the TF SDIO bus. */
    bk_err_t ret = setup_gpio(NAND_CS, true, true);
    if (ret == BK_OK) ret = setup_gpio(NAND_CLK, true, false);
    if (ret == BK_OK) ret = setup_gpio(NAND_MOSI, true, true);
    if (ret == BK_OK) ret = setup_gpio(NAND_MISO, false, false);
    if (ret != BK_OK) {
        BK_LOGW(TAG, "onboard SD NAND GPIO setup failed: %d\r\n", (int)ret);
        return 0;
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
        return 0;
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
        return 0;
    }
    nand_block_addressed = v2 && (ocr & SD_OCR_CCS);
    if (!nand_block_addressed) {
        cmd = 16;
        r1 = nand_spi_cmd(16, SECTOR_SIZE);
        nand_spi_end();
        if (r1 != 0) goto command_failed;
    }

    uint8_t cid[SD_REG_BYTES], csd[SD_REG_BYTES];
    if (!nand_read_data(10, 0, cid, sizeof(cid)) || !nand_read_data(9, 0, csd, sizeof(csd))) return 0;
    uint32_t sectors = nand_csd_sectors(csd);
    if (!sectors || (!nand_block_addressed && sectors - 1u > UINT32_MAX / SECTOR_SIZE)) {
        BK_LOGW(TAG, "onboard SD NAND invalid/unsupported CSD (structure=%u)\r\n", (unsigned)(csd[0] >> 6));
        return 0;
    }
    nand_write_protected = (csd[14] & 0x30u) != 0; /* CSD bits 13:12 */
    /* Use a conservative faster data clock only after a CRC-checked read. */
    uint8_t fast_csd[SD_REG_BYTES];
    nand_spi_half_us = 1;
    if (!nand_read_data(9, 0, fast_csd, sizeof(fast_csd)) || memcmp(csd, fast_csd, sizeof(csd))) {
        nand_spi_half_us = 2;
    }
    BK_LOGI(TAG, "onboard SD NAND detected (SPI, MID=0x%02x, OCR=0x%08lx, %lu sectors, %lu MiB)\r\n",
            (unsigned)cid[0], (unsigned long)ocr, (unsigned long)sectors, (unsigned long)(sectors / 2048u));
    BK_LOGI(TAG, "SD NAND SPI data half-period delay=%u us\r\n", nand_spi_half_us);
    return sectors;

command_failed:
    BK_LOGW(TAG, "onboard SD NAND init failed at CMD%u (R1=0x%02x)\r\n", cmd, (unsigned)r1);
    return 0;
}

static uint32_t nand_address(LBA_t sector)
{
    return nand_block_addressed ? sector : sector * SECTOR_SIZE;
}

static bool nand_write_sector(LBA_t sector, const uint8_t *data)
{
    uint8_t r1 = nand_spi_cmd(24, nand_address(sector));
    uint8_t response = 0xFF;
    bool ok = false;
    if (r1 == 0) {
        (void)nand_spi_byte(0xFF);
        (void)nand_spi_byte(SD_DATA_START);
        uint16_t crc = 0;
        for (unsigned i = 0; i < SECTOR_SIZE; ++i) {
            (void)nand_spi_byte(data[i]);
            crc = sd_data_crc(crc, data[i]);
        }
        (void)nand_spi_byte(crc >> 8);
        (void)nand_spi_byte(crc);
        for (unsigned i = 0; i < 8 && response == 0xFF; ++i) {
            response = nand_spi_byte(0xFF);
        }
        ok = nand_spi_wait_ready() && (response & 0x1Fu) == 0x05u;
    }
    nand_spi_end();
    if (!ok) {
        BK_LOGW(TAG, "onboard SD NAND CMD24 failed (LBA=%lu, R1=0x%02x, response=0x%02x)\r\n",
                (unsigned long)sector, (unsigned)r1, (unsigned)response);
        return false;
    }

    /* The data response doesn't report errors detected during programming. */
    r1 = nand_spi_cmd(13, 0);
    uint8_t status = nand_spi_byte(0xFF);
    nand_spi_end();
    if (r1 != 0 || status != 0) {
        BK_LOGW(TAG, "onboard SD NAND CMD13 write status: 0x%02x%02x\r\n",
                (unsigned)r1, (unsigned)status);
        return false;
    }
    return true;
}

static bool tf_present(void)
{
    return !bk_gpio_get_input(TF_DET);
}

static uint32_t init_tf_card(void)
{
    bk_err_t ret = bk_sdio_host_driver_init();
    if (ret == BK_OK) ret = bk_sd_card_init();
    if (ret != BK_OK) {
        BK_LOGW(TAG, "TF card inserted but SDIO init failed: %d\r\n", (int)ret);
        return 0;
    }

    uint32_t sectors = bk_sd_card_get_card_size();
    if (sectors) {
        BK_LOGI(TAG, "TF card detected (SDIO 4-bit, %lu sectors, %lu MiB)\r\n",
                (unsigned long)sectors, (unsigned long)(sectors / 2048u));
    } else {
        BK_LOGW(TAG, "TF card responded but CSD capacity is invalid/unsupported\r\n");
        (void)bk_sd_card_deinit();
    }
    return sectors;
}

DSTATUS disk_status(BYTE drive)
{
    if (drive >= FF_VOLUMES) return STA_NOINIT;
    if (drive == DISK_TF) {
        if (tf_removed) return STA_NOINIT | STA_NODISK;
        if (!sector_counts[drive]) return STA_NOINIT | STA_NODISK;
        if (!tf_present()) {
            /* Do not let a new card inherit the previous card's filesystem. */
            tf_removed = true;
            tf_removed_at = rtos_get_time();
            return STA_NOINIT | STA_NODISK;
        }
    }
    if (!sector_counts[drive]) return STA_NOINIT;
    return drive == DISK_NAND && nand_write_protected ? STA_PROTECT : 0;
}

DSTATUS disk_initialize(BYTE drive)
{
    if (drive == DISK_NAND && !sector_counts[drive]) sector_counts[drive] = init_onboard_nand();
    /* Only the detect task can initialize TF and register a fresh volume. */
    return disk_status(drive);
}

static DRESULT check_io(BYTE drive, LBA_t sector, UINT count)
{
    if (drive >= FF_VOLUMES || !count) return RES_PARERR;
    if (io_expired()) return RES_ERROR;
    if (disk_status(drive) & STA_NOINIT) return RES_NOTRDY;
    /* Subtract rather than add so a wrapped request can never pass. */
    if (sector >= sector_counts[drive] || count > sector_counts[drive] - sector) return RES_PARERR;
    return RES_OK;
}

static DRESULT tf_transfer(BYTE *read_buf, const BYTE *write_buf, LBA_t sector, UINT count)
{
    while (count) {
        if (io_expired()) return RES_ERROR;
        if (disk_status(DISK_TF) & STA_NOINIT) return RES_NOTRDY;
        bool unaligned = ((uintptr_t)(read_buf ? read_buf : write_buf) & 3u) != 0;
        /* The SDK can spend 512 ms per block and continue after a PIO
         * write timeout. A single sector prevents that masking the error. */
        UINT limit = io_budget_ms ? (write_buf ? 1u : 4u) : 64u;
        UINT chunk = unaligned ? 1u : (count > limit ? limit : count);
        size_t bytes = chunk * SECTOR_SIZE;
        bk_err_t ret;
        if (read_buf) {
            ret = bk_sd_card_read_blocks(unaligned ? tf_bounce : read_buf, sector, chunk);
            if (ret == BK_OK && unaligned) memcpy(read_buf, tf_bounce, bytes);
            read_buf += bytes;
        } else {
            if (unaligned) memcpy(tf_bounce, write_buf, bytes);
            ret = bk_sd_card_write_blocks(unaligned ? tf_bounce : write_buf, sector, chunk);
            write_buf += bytes;
        }
        if (disk_status(DISK_TF) & STA_NOINIT) return RES_NOTRDY;
        if (ret != BK_OK) {
            BK_LOGW(TAG, "TF sector I/O failed (LBA=%lu, err=%d)\r\n", (unsigned long)sector, (int)ret);
            return RES_ERROR;
        }
        sector += chunk;
        count -= chunk;
    }
    return RES_OK;
}

DRESULT disk_read(BYTE drive, BYTE *data, LBA_t sector, UINT count)
{
    if (!data) return RES_PARERR;
    DRESULT ret = check_io(drive, sector, count);
    if (ret != RES_OK) return ret;
    if (drive == DISK_TF) return tf_transfer(data, NULL, sector, count);
    for (UINT i = 0; i < count; ++i, data += SECTOR_SIZE) {
        if (io_expired() || !nand_read_data(17, nand_address(sector + i), data, SECTOR_SIZE)) return RES_ERROR;
    }
    return RES_OK;
}

DRESULT disk_write(BYTE drive, const BYTE *data, LBA_t sector, UINT count)
{
    if (!data) return RES_PARERR;
    DRESULT ret = check_io(drive, sector, count);
    if (ret != RES_OK) return ret;
    if (disk_status(drive) & STA_PROTECT) return RES_WRPRT;
    if (drive == DISK_TF) return tf_transfer(NULL, data, sector, count);
    for (UINT i = 0; i < count; ++i, data += SECTOR_SIZE) {
        if (io_expired() || !nand_write_sector(sector + i, data)) return RES_ERROR;
    }
    return RES_OK;
}

DRESULT disk_ioctl(BYTE drive, BYTE cmd, void *data)
{
    if (drive >= FF_VOLUMES) return RES_PARERR;
    if (disk_status(drive) & STA_NOINIT) return RES_NOTRDY;
    if (!data && cmd != CTRL_SYNC) return RES_PARERR;
    switch (cmd) {
    case CTRL_SYNC:
        if (io_expired()) return RES_ERROR;
        if (drive == DISK_TF) {
            if (bk_sd_card_rw_sync() != BK_OK) return RES_ERROR;
            /* The SDK can stop the transfer before card programming finishes. */
            uint32_t start = rtos_get_time();
            do {
                if (disk_status(drive) & STA_NOINIT) return RES_NOTRDY;
                if (bk_sd_card_get_card_state() == SD_CARD_TRANSFER) return RES_OK;
                rtos_delay_milliseconds(5);
            } while (!io_expired() && rtos_get_time() - start < SD_WRITE_TIMEOUT_MS);
            return RES_ERROR;
        }
        bk_gpio_set_output_low(NAND_CS);
        bool ready = nand_spi_wait_ready();
        nand_spi_end();
        return ready ? RES_OK : RES_ERROR;
    case GET_SECTOR_COUNT:
        *(LBA_t *)data = sector_counts[drive];
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)data = SECTOR_SIZE;
        return RES_OK;
    case GET_BLOCK_SIZE:
        *(DWORD *)data = 1; /* Erase geometry unknown. */
        return RES_OK;
    default:
        return RES_PARERR;
    }
}

static FRESULT mount_volume(BYTE drive, const char *path)
{
    FRESULT ret = f_mount(&volumes[drive], path, 1);
    if (drive == DISK_TF && (ret == FR_OK || ret == FR_NO_FILESYSTEM)) {
        /* End any open SDIO read transaction left by the mount probe. */
        DRESULT sync = disk_ioctl(drive, CTRL_SYNC, NULL);
        if (sync != RES_OK) ret = sync == RES_NOTRDY ? FR_NOT_READY : FR_DISK_ERR;
    }
    if (ret == FR_OK) {
        BK_LOGI(TAG, "%s mounted (FatFs)\r\n", path);
        return FR_OK;
    }

    (void)f_mount(NULL, path, 0);
    if (ret == FR_NO_FILESYSTEM) {
        BK_LOGW(TAG, "%s has no supported filesystem; not formatted\r\n", path);
    } else {
        BK_LOGW(TAG, "%s mount failed (FatFs=%d)\r\n", path, (int)ret);
    }
    return ret;
}

uint32_t atomcam_tf_format_snapshot(void)
{
    return __atomic_load_n(&tf_format_token, __ATOMIC_ACQUIRE);
}

bool atomcam_tf_format_request(uint32_t token)
{
    if (atomcam_tf_format_state(token) != ATOMCAM_TF_FORMAT_OFFERED) return false;
    uint32_t queued = (token & ~7u) | ATOMCAM_TF_FORMAT_QUEUED;
    return __atomic_compare_exchange_n(&tf_format_token, &token, queued, false,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static void tf_format_publish(atomcam_tf_format_state_t state, bool new_offer)
{
    uint32_t epoch = atomcam_tf_format_snapshot() & ~7u;
    if (new_offer) epoch += 8u;
    __atomic_store_n(&tf_format_token, epoch | (uint32_t)state, __ATOMIC_RELEASE);
}

static void tf_stop(void)
{
    if (!sector_counts[DISK_TF]) return;
    sector_counts[DISK_TF] = 0;
    bk_err_t err = bk_sd_card_deinit();
    if (err != BK_OK) BK_LOGW(TAG, "TF SDIO deinit failed: %d\r\n", (int)err);
}

static void tf_unmount(void)
{
    tf_format_publish(ATOMCAM_TF_FORMAT_IDLE, false);
    if (!sector_counts[DISK_TF]) return;
    /* The media may already be gone. Invalidate handles without syncing files. */
    (void)f_mount(NULL, ATOMCAM_STORAGE_EXTERNAL, 0);
    BK_LOGI(TAG, "1: unmounted (FatFs)\r\n");
    tf_stop();
}

static bool tf_read_format_probe(void *sector)
{
    DRESULT read = disk_read(DISK_TF, sector, 0, 1);
    return disk_ioctl(DISK_TF, CTRL_SYNC, NULL) == RES_OK && read == RES_OK;
}

static atomcam_tf_boot_status_t tf_mount(void)
{
    tf_format_publish(ATOMCAM_TF_FORMAT_IDLE, false);
    tf_removed = false;
    sector_counts[DISK_TF] = init_tf_card();
    if (!sector_counts[DISK_TF]) return ATOMCAM_TF_MOUNT_FAILED;
    FRESULT result = mount_volume(DISK_TF, ATOMCAM_STORAGE_EXTERNAL);
    if (result == FR_OK) return ATOMCAM_TF_MOUNTED;
    if (result == FR_NO_FILESYSTEM && tf_read_format_probe(tf_probe_sector)) {
        tf_probe_sectors = sector_counts[DISK_TF];
        tf_format_publish(ATOMCAM_TF_FORMAT_OFFERED, true);
        BK_LOGW(TAG, "TF needs format; Settings > External > F1 to review\r\n");
        return ATOMCAM_TF_NEEDS_FORMAT;
    }
    tf_stop();
    return ATOMCAM_TF_MOUNT_FAILED;
}

/* Runs on the hotplug task with exclusive FatFs/SDIO access. Only the
 * physically separate TF drive is ever passed to the formatter. */
static void tf_format_confirmed(void)
{
    tf_format_publish(ATOMCAM_TF_FORMAT_RUNNING, false);
    const char *stage = "check card";
    FRESULT result = FR_NOT_READY;
    if (sector_counts[DISK_TF] == tf_probe_sectors && tf_read_format_probe(tf_mkfs_work) &&
        memcmp(tf_probe_sector, tf_mkfs_work, sizeof(tf_probe_sector)) == 0) {
        result = mount_volume(DISK_TF, ATOMCAM_STORAGE_EXTERNAL);
        if (result == FR_OK) {
            BK_LOGI(TAG, "TF format skipped: a filesystem now mounts\r\n");
            tf_format_publish(ATOMCAM_TF_FORMAT_IDLE, false);
            return;
        }
        if (result == FR_NO_FILESYSTEM && disk_status(DISK_TF) == 0) {
            const MKFS_PARM options = {.fmt = FM_ANY, .n_fat = 2};
            stage = "mkfs";
            BK_LOGW(TAG, "Formatting confirmed TF 1: (%lu sectors)\r\n", (unsigned long)tf_probe_sectors);
            atomcam_storage_limit_io(rtos_get_time(), TF_FORMAT_BUDGET_MS);
            result = f_mkfs(ATOMCAM_STORAGE_EXTERNAL, &options, tf_mkfs_work, sizeof(tf_mkfs_work));
            atomcam_storage_limit_io(0, 0);
            if (result == FR_OK) {
                stage = "remount";
                result = mount_volume(DISK_TF, ATOMCAM_STORAGE_EXTERNAL);
            }
        }
    }
    if (result == FR_OK) {
        BK_LOGI(TAG, "TF format complete; 1: ready\r\n");
        tf_format_publish(ATOMCAM_TF_FORMAT_DONE, false);
    } else {
        BK_LOGW(TAG, "TF format failed at %s (FatFs=%d); no automatic retry\r\n", stage, (int)result);
        tf_format_publish(ATOMCAM_TF_FORMAT_FAILED, false);
    }
}

bool atomcam_storage_acquire(void)
{
    return storage_mutex && rtos_lock_mutex(&storage_mutex) == BK_OK;
}

bool atomcam_storage_try_acquire(void)
{
    return storage_mutex && rtos_trylock_mutex(&storage_mutex) == BK_OK;
}

void atomcam_storage_limit_io(uint32_t started_ms, uint32_t budget_ms)
{
    io_started_ms = started_ms;
    io_budget_ms = budget_ms;
}

void atomcam_storage_release(void)
{
    io_budget_ms = 0;
    (void)rtos_unlock_mutex(&storage_mutex);
}

atomcam_storage_volume_status_t atomcam_storage_volume(unsigned drive, const FATFS **fs)
{
    if (fs) *fs = NULL;
    if (drive >= FF_VOLUMES) return ATOMCAM_VOLUME_ERROR;
    if (drive == DISK_TF) {
        if (!tf_detect_ready) return ATOMCAM_VOLUME_ERROR;
        /* Check disk_status first so a sampled removal invalidates this card
         * even before the hotplug task has debounced the edge. */
        DSTATUS status = disk_status(drive);
        if (tf_removed || (!sector_counts[drive] && !tf_present())) return ATOMCAM_VOLUME_ABSENT;
        if (status & STA_NOINIT) return ATOMCAM_VOLUME_ERROR;
    } else if (disk_status(drive) & STA_NOINIT) {
        return ATOMCAM_VOLUME_ERROR;
    }
    if (!volumes[drive].fs_type) return ATOMCAM_VOLUME_ERROR;
    if (fs) *fs = &volumes[drive];
    return ATOMCAM_VOLUME_MOUNTED;
}

static void tf_monitor(void *arg)
{
    (void)arg;
    bool candidate = tf_present();
    uint32_t candidate_since = rtos_get_time();
    bool present = tf_boot_status == ATOMCAM_TF_MOUNTED || tf_boot_status == ATOMCAM_TF_MOUNT_FAILED ||
                   tf_boot_status == ATOMCAM_TF_NEEDS_FORMAT;
    bool known = present || tf_boot_status == ATOMCAM_TF_NOT_INSERTED;
    for (;;) {
        bool sample = tf_present();
        if (sample != candidate) {
            candidate = sample;
            candidate_since = rtos_get_time();
        }
        if (atomcam_storage_try_acquire()) {
            /* Latch even a removal sampled before the debounce completes. */
            sample = tf_present();
            if (!sample && sector_counts[DISK_TF]) (void)disk_status(DISK_TF);
            bool stable = rtos_get_time() - candidate_since >= TF_DEBOUNCE_MS;
            if (sample != candidate) {
                candidate = sample;
                candidate_since = rtos_get_time();
            } else if (stable && (!known || candidate != present)) {
                if (candidate) {
                    BK_LOGI(TAG, "TF card inserted (GPIO8 low)\r\n");
                    tf_mount();
                } else {
                    BK_LOGI(TAG, "%s (GPIO8 high)\r\n", known ? "TF card removed" : "TF card not inserted");
                    tf_unmount();
                    tf_removed = false;
                }
                present = candidate;
                known = true;
            } else if (stable && present && candidate && tf_removed &&
                       rtos_get_time() - tf_removed_at >= TF_DEBOUNCE_MS) {
                /* I/O saw GPIO8 go high, even if polling missed the short edge. */
                BK_LOGW(TAG, "TF card detect changed during I/O; reinitializing 1:\r\n");
                tf_unmount();
                tf_mount();
            } else if (stable && present && candidate && !tf_removed &&
                       atomcam_tf_format_state(atomcam_tf_format_snapshot()) == ATOMCAM_TF_FORMAT_QUEUED) {
                tf_format_confirmed();
            }
            atomcam_storage_release();
        }
        rtos_delay_milliseconds(TF_POLL_MS);
    }
}

static atomcam_tf_boot_status_t tf_probe_at_boot(void)
{
    bool present = tf_present();
    uint32_t started = rtos_get_time();
    do {
        rtos_delay_milliseconds(TF_POLL_MS);
        if (tf_present() != present) {
            /* Do not delay startup for a card that is being inserted/removed. */
            BK_LOGW(TAG, "TF detect unstable at boot\r\n");
            return ATOMCAM_TF_DETECT_UNSTABLE;
        }
    } while (rtos_get_time() - started < TF_DEBOUNCE_MS);

    if (!present) {
        BK_LOGI(TAG, "TF card not inserted (GPIO8 high)\r\n");
        return ATOMCAM_TF_NOT_INSERTED;
    }
    BK_LOGI(TAG, "TF card inserted (GPIO8 low)\r\n");
    return tf_mount();
}

atomcam_storage_boot_result_t atomcam_storage_boot(void)
{
    atomcam_storage_boot_result_t result = {.tf = ATOMCAM_TF_UNAVAILABLE};
    bk_err_t ret = rtos_init_mutex(&storage_mutex);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "storage mutex init failed: %d\r\n", (int)ret);
        return result;
    }
    if (atomcam_storage_acquire()) {
        result.internal_mounted = mount_volume(DISK_NAND, ATOMCAM_STORAGE_INTERNAL) == FR_OK;
        atomcam_storage_release();
    }
    ret = setup_gpio(TF_DET, false, false);
    if (ret != BK_OK) {
        BK_LOGW(TAG, "TF detect GPIO8 setup failed: %d\r\n", (int)ret);
        return result;
    }
    if (!atomcam_storage_acquire()) return result;
    tf_detect_ready = true;
    tf_boot_status = tf_probe_at_boot();
    atomcam_storage_release();

    ret = rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "atomcam_tf",
                             tf_monitor, 6144, NULL);
    if (ret == BK_OK) {
        result.tf = tf_boot_status;
    } else {
        BK_LOGW(TAG, "TF detect task creation failed: %d\r\n", (int)ret);
        if (atomcam_storage_acquire()) {
            tf_unmount();
            atomcam_storage_release();
        }
    }
    return result;
}
