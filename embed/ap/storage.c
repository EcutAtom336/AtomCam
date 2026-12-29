#include "storage.h"
#include "atomcam_scope.h"
#include "diskio.h"

#include <string.h>

#include <common/bk_include.h>
#include <bk_misc.h>
#include <components/system.h>
#include <driver/gpio.h>
#include <driver/sd_card.h>
#include <driver/sdio_host.h>
#include <driver/spi.h>
#include <driver/aon_rtc.h>
#include "sd_crc.h"
#include <os/os.h>
#include "gpio_driver.h"
#include "gpio_ll.h"
#include "sdio_ll.h"
#include "spi_ll.h"
#include "sys_hal.h"
#include "sys_driver.h"
#if defined(ATOMCAM_SPI1_SCOPE) || defined(ATOMCAM_NAND_READ_DIAG)
#include "sys_ll.h"
#endif
#include "nand_diag_frame.h"
#include "nand_write_window.h"
#include <driver/dma.h>
#if CONFIG_CACHE_ENABLE
#include "cache.h"
#endif

#define TAG "AtomCam storage"
#define NAND_SPI  SPI_ID_1 /* GPIO2 SCK, GPIO4 MOSI, GPIO5 MISO */
#define NAND_CS   GPIO_3  /* U5 DAT3; GPIO CS spans command, response and data */
#define NAND_SPI_INIT_HZ 250000u
#define NAND_SPI_XTAL_HZ 26000000u
#define NAND_SPI_APLL_HZ 98304000u /* Stock APLL, not the SDK's rounded 98 MHz. */
#define NAND_SPI_DS_HZ 24576000u /* DIV=2, below the 25 MHz Default Speed limit. */
/* A boot-time read probe cannot validate FIFO headroom when camera IRQs
 * preempt the polling task. Leave space for the entire unattended burst. */
#define NAND_SPI_BURST 32u
#define NAND_SPI_TIMEOUT_MS 25u
#define STORAGE_PROBE_READS 3u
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
#define SD_MULTI_WRITE_START 0xFCu
#define SD_MULTI_WRITE_STOP  0xFDu
#define NAND_READ_BATCH      32u
#define NAND_WRITE_BATCH     32u
#ifndef ATOMCAM_NAND_ACMD23
#define ATOMCAM_NAND_ACMD23 1 /* Set to 0 for comparison on the same board. */
#endif
#define SD_WRITE_TIMEOUT_MS 500u
/* Set the cap to 20 to skip High Speed negotiation and probing. */
#ifndef ATOMCAM_TF_MAX_MHZ
#define ATOMCAM_TF_MAX_MHZ 40u
#endif
#define TF_BOOT_SAMPLE_MS   20u
#define TF_DEBOUNCE_MS      50u
#define TF_FORMAT_BUDGET_MS 180000u

enum { DISK_NAND = ATOMCAM_STORAGE_INTERNAL_DRIVE, DISK_TF = ATOMCAM_STORAGE_EXTERNAL_DRIVE };
static FATFS volumes[FF_VOLUMES];
static uint32_t sector_counts[FF_VOLUMES];
static uint32_t data_clock_hz[FF_VOLUMES]; /* selected, behind storage_mutex */
static bool nand_block_addressed;
static bool nand_write_protected;
static bool nand_multi_write_unsupported;
static bool nand_preerase = ATOMCAM_NAND_ACMD23 != 0;
static bool nand_multi_read_unsupported;
static bool nand_stream_unknown; /* CMD18 or CMD25 may still be active. */
static spi_hw_t *const nand_hw = (spi_hw_t *)SPI_LL_REG_BASE(NAND_SPI);
static bool nand_spi_initialized;
static bool nand_spi_fault;
#ifdef ATOMCAM_NAND_READ_DIAG
static unsigned diag_timeouts, diag_r1_count;
static uint8_t diag_r1_bytes[8], diag_previous;
static bool diag_early, diag_align_rx;
#endif
static atomcam_nand_stats_t nand_stats;

uint32_t atomcam_storage_clock_hz(unsigned drive)
{
    return drive < FF_VOLUMES ? data_clock_hz[drive] : 0;
}

void atomcam_nand_stats_reset(void) { nand_stats = (atomcam_nand_stats_t){0}; }
atomcam_nand_stats_t atomcam_nand_stats(void) { return nand_stats; }
static uint8_t probe_reference[SECTOR_SIZE] __attribute__((aligned(4)));
static uint8_t probe_readback[SECTOR_SIZE] __attribute__((aligned(4)));
static bool tf_detect_ready;
static bool tf_removed;
static beken_semaphore_t tf_wake;
static bool tf_irq_pending;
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
        /* Board provides the TF_DET pull-up. */
        ret = bk_gpio_disable_pull(pin);
    }
    if (ret == BK_OK) ret = output ? bk_gpio_enable_output(pin) : bk_gpio_enable_input(pin);
    if (ret == BK_OK && output) ret = bk_gpio_set_output_value(pin, idle_high);
    return ret;
}

static bool nand_spi_timeout(unsigned received, unsigned chunk, unsigned remaining, uint32_t start)
{
    uint32_t status = spi_ll_get_interrupt_status(nand_hw);
    spi_ll_disable_tx(nand_hw);
    spi_ll_disable_rx(nand_hw);
    nand_spi_fault = true;
#ifdef ATOMCAM_NAND_READ_DIAG
    ++diag_timeouts;
#endif
    BK_LOGW(TAG, "SPI1 timeout %s rx=%u/%u remaining=%u status=0x%08lx elapsed=%u ms\r\n",
            received < chunk ? "RX" : "TX-finish", received, chunk, remaining,
            (unsigned long)status, (unsigned)(rtos_get_time() - start));
    return false;
}

/* The SDK's basic transfer separates TX and RX; SD needs simultaneous
 * TX/RX with 0xFF on MOSI while reading. Use bounded polling bursts on SPI1. */
static bool nand_spi_transfer(const uint8_t *tx, uint8_t *rx, unsigned count)
{
    while (count && !nand_spi_fault) {
        unsigned chunk = count > NAND_SPI_BURST ? NAND_SPI_BURST : count;
        spi_ll_clear_tx_fifo(nand_hw);
        spi_ll_clear_rx_fifo(nand_hw);
        spi_ll_clear_tx_finish_int_status(nand_hw);
        spi_ll_clear_rx_finish_int_status(nand_hw);
        spi_ll_set_tx_trans_len(nand_hw, chunk);
        spi_ll_set_rx_trans_len(nand_hw, chunk);
        for (unsigned i = 0; i < chunk; ++i) spi_ll_write_byte(nand_hw, tx ? *tx++ : 0xFF);
        spi_ll_enable_tx_rx(nand_hw);
        uint32_t start = rtos_get_time();
        unsigned received = 0;
        for (; received < chunk; ++received) {
            while (!spi_ll_is_rx_fifo_rd_ready(nand_hw)) {
                /* A context switch can occur between sampling SPI and
                 * reading the clock. Never abort on a stale status bit. */
                if (rtos_get_time() - start >= NAND_SPI_TIMEOUT_MS &&
                    !spi_ll_is_rx_fifo_rd_ready(nand_hw))
                    return nand_spi_timeout(received, chunk, count, start);
            }
            uint8_t byte = (uint8_t)spi_ll_read_byte(nand_hw);
#ifdef ATOMCAM_NAND_READ_DIAG
            if (diag_align_rx && rx) byte = nand_diag_realign(&diag_previous, byte);
#endif
            if (rx) *rx++ = byte;
        }
        while (!spi_ll_is_tx_finish_int_triggered(nand_hw, spi_ll_get_interrupt_status(nand_hw))) {
            if (rtos_get_time() - start >= NAND_SPI_TIMEOUT_MS &&
                !spi_ll_is_tx_finish_int_triggered(nand_hw, spi_ll_get_interrupt_status(nand_hw)))
                return nand_spi_timeout(received, chunk, count, start);
        }
        spi_ll_disable_tx(nand_hw);
        spi_ll_disable_rx(nand_hw);
        count -= chunk;
    }
    return !nand_spi_fault;
}

static uint8_t nand_spi_byte(uint8_t tx)
{
    uint8_t rx = 0xFF;
    return nand_spi_transfer(&tx, &rx, 1) ? rx : 0xFF;
}

static unsigned storage_drive(gpio_id_t pin)
{
    /* BK7258 GPIO_CFG[9:8], read from the actual pad register, not the pin table. */
    return (gpio_ll_get_value((gpio_hw_t *)GPIO_LL_REG_BASE, pin) >> 8) & 3u;
}

/* Apply after SDK pin mux setup, which resets SPI drive strengths. The
 * capacity field only affects outputs; MISO remains an input. */
static void storage_set_drive(gpio_id_t first, gpio_id_t last)
{
    char before[7] = {0}, after[7] = {0}; /* SPI1: 4 pins; SDIO: 6 pins. */
    for (gpio_id_t pin = first; pin <= last; ++pin) {
        before[pin - first] = '0' + storage_drive(pin);
        bk_gpio_set_capacity(pin, GPIO_DRIVER_CAPACITY_1);
        after[pin - first] = '0' + storage_drive(pin);
    }
    BK_LOGI(TAG, "GPIO%u-%u drive readback %s -> %s\r\n", (unsigned)first, (unsigned)last, before, after);
}

static bk_err_t nand_spi_init(void)
{
    if (nand_spi_initialized) return BK_OK;
    const spi_config_t config = {
        .role = SPI_ROLE_MASTER, .bit_width = SPI_BIT_WIDTH_8BITS,
        .polarity = SPI_POLARITY_LOW, .phase = SPI_PHASE_1ST_EDGE,
        .wire_mode = SPI_4WIRE_MODE, .bit_order = SPI_MSB_FIRST,
        .baud_rate = NAND_SPI_INIT_HZ,
    };
    bk_err_t ret = setup_gpio(NAND_CS, true, true);
    if (ret == BK_OK) ret = bk_spi_driver_init();
    if (ret == BK_OK) ret = bk_spi_init(NAND_SPI, &config);
    if (ret != BK_OK) return ret;

    /* Latch TX completion for polling without allowing the SDK ISR to
     * consume FIFO data or clear the flag. Only mask the SPI1 ICU line. */
    sys_drv_int_disable(SPI1_INTERRUPT_CTRL_BIT);
    spi_ll_disable_slave_release_int(nand_hw);
    spi_ll_enable_tx_finish_int(nand_hw);
    spi_ll_disable_rx_finish_int(nand_hw);
    spi_ll_disable_tx_fifo_int(nand_hw);
    spi_ll_disable_rx_fifo_int(nand_hw);
    spi_ll_disable_tx_underflow_int(nand_hw);
    spi_ll_disable_rx_overflow_int(nand_hw);
    ret = setup_gpio(NAND_CS, true, true); /* bk_spi_init mapped hardware CS */
    if (ret == BK_OK) ret = bk_gpio_pull_up(GPIO_5);
    if (ret != BK_OK) {
        (void)bk_spi_deinit(NAND_SPI);
        return ret;
    }
    storage_set_drive(GPIO_2, GPIO_5);
    nand_spi_initialized = true;
    return BK_OK;
}

/* Keep read clocks independent of the previous write payload. The scope
 * sends longer transfers and needs its original fixed dummy word. */
#if !defined(ATOMCAM_SPI1_SCOPE) && !defined(ATOMCAM_NAND_READ_DIAG)
#define NAND_DATA_TX_DMA 1
static uint8_t nand_ff[SECTOR_SIZE] __attribute__((aligned(32)));
#endif
static dma_id_t nand_tx_dma_init(void)
{
#ifdef NAND_DATA_TX_DMA
    memset(nand_ff, 0xff, sizeof(nand_ff));
#if CONFIG_CACHE_ENABLE
    flush_dcache(nand_ff, sizeof(nand_ff));
#endif
#else
    static uint32_t dummy __attribute__((aligned(32))) = 0xffffffffu;
#if CONFIG_CACHE_ENABLE
    flush_dcache(&dummy, sizeof(dummy));
#endif
#endif
    const dma_config_t config = {
        .mode = DMA_WORK_MODE_SINGLE,
        .src = {.dev = DMA_DEV_DTCM, .width = DMA_DATA_WIDTH_32BITS,
#ifdef NAND_DATA_TX_DMA
                .addr_inc_en = DMA_ADDR_INC_ENABLE, .start_addr = (uint32_t)nand_ff,
                .end_addr = (uint32_t)nand_ff + SECTOR_SIZE},
#else
                .addr_inc_en = DMA_ADDR_INC_DISABLE, .start_addr = (uint32_t)&dummy},
#endif
        .dst = {.dev = DMA_DEV_GSPI1, .width = DMA_DATA_WIDTH_8BITS,
                .addr_inc_en = DMA_ADDR_INC_DISABLE, .start_addr = SPI_R_DATA(NAND_SPI)},
    };
    dma_id_t id = bk_dma_alloc(DMA_DEV_GSPI1);
    if (id == DMA_ID_MAX) return id;
    if (bk_dma_init(id, &config) != BK_OK) goto release;
#if CONFIG_SPE
    if (bk_dma_set_src_sec_attr(id, DMA_ATTR_SEC) != BK_OK ||
        bk_dma_set_dest_sec_attr(id, DMA_ATTR_SEC) != BK_OK) {
        bk_dma_deinit(id);
        goto release;
    }
#endif
    return id;
release:
    bk_dma_free(DMA_DEV_GSPI1, id);
    return DMA_ID_MAX;
}

#ifdef ATOMCAM_SPI1_SCOPE
#define SCOPE_BYTES 4092u
_Static_assert(SCOPE_BYTES <= SPI_F_TX_TRANS_LEN_M && SCOPE_BYTES % 4 == 0, "SPI DMA length");
static bool scope_dma_burst(dma_id_t id)
{
    if (!bk_gpio_get_output(NAND_CS) || bk_dma_set_transfer_len(id, SCOPE_BYTES) != BK_OK)
        return false;
    spi_ll_clear_tx_fifo(nand_hw);
    spi_ll_clear_tx_finish_int_status(nand_hw);
    spi_ll_set_tx_trans_len(nand_hw, SCOPE_BYTES);
    uint32_t start = rtos_get_time();
    spi_ll_enable_tx(nand_hw);
    bool ok = bk_dma_start(id) == BK_OK;
    while (ok) {
        bool expired = rtos_get_time() - start >= NAND_SPI_TIMEOUT_MS;
        if (spi_ll_is_tx_finish_int_triggered(nand_hw, spi_ll_get_interrupt_status(nand_hw)) &&
            !bk_dma_get_enable_status(id)) break;
        if (expired) ok = false;
    }
    spi_ll_disable_tx(nand_hw);
    if (!ok) BK_LOGE(TAG, "SPI1 DMA TX failed: status=0x%08lx remaining=%lu\r\n",
                     (unsigned long)spi_ll_get_interrupt_status(nand_hw),
                     (unsigned long)bk_dma_get_remain_len(id));
    return bk_dma_stop(id) == BK_OK && ok;
}

#endif

#if defined(ATOMCAM_SPI1_SCOPE) || defined(ATOMCAM_NAND_READ_DIAG)
/* Mirror the BK7258 SPI HAL trigger sequence, but keep SPI1 on XTAL while
 * the shared PLL changes. A readback is NOT a measurement of PLL lock. */
static void scope_apll(uint32_t cal, uint32_t config)
{
    sys_hal_apll_cal_val_set(cal);
    sys_hal_apll_config_set(config);
    sys_hal_apll_spi_trigger_set(1);
    delay(10);
    sys_hal_apll_spi_trigger_set(0);
    rtos_delay_milliseconds(10);
}

#endif

#ifdef ATOMCAM_SPI1_SCOPE
void atomcam_spi1_scope(void)
{
    /* DIV=1: experimental extrapolation from SDK I2S presets, APLL=2*SCK.
     * 28 MHz is a known unstable control. Keep CS high throughout. */
#define SCOPE_KHZ(k) { (k) * 1000u, 1u, 0x80000000u | (uint32_t)(((uint64_t)(k) << 26) / 20800u) }
    static const struct { unsigned hz, div; uint32_t cal; } steps[] = {
        {24576000, 2, 0x8973CA6F},
        SCOPE_KHZ(28000), SCOPE_KHZ(28500), SCOPE_KHZ(29000), SCOPE_KHZ(29500),
        SCOPE_KHZ(30000), SCOPE_KHZ(31000), SCOPE_KHZ(32000), SCOPE_KHZ(33000),
        SCOPE_KHZ(34000), SCOPE_KHZ(35000), SCOPE_KHZ(36000), SCOPE_KHZ(37000),
        SCOPE_KHZ(38000), SCOPE_KHZ(39000), SCOPE_KHZ(40000),
    };
#undef SCOPE_KHZ
    if (nand_spi_init() != BK_OK || !bk_gpio_get_output(NAND_CS)) {
        BK_LOGE(TAG, "SPI1 scope: setup or CS failed\r\n");
        return;
    }
    if (setup_gpio(GPIO_51, false, false) != BK_OK) {
        BK_LOGE(TAG, "SPI1 scope: shutter GPIO51 setup failed\r\n");
        return;
    }
    spi_ll_disable_rx(nand_hw);
    dma_id_t dma = nand_tx_dma_init();
    if (dma == DMA_ID_MAX) {
        BK_LOGE(TAG, "SPI1 scope: DMA setup failed\r\n");
        return;
    }
    uint32_t saved_cfg = sys_ll_get_ana_reg25_value();
    uint32_t saved_cal = sys_ll_get_ana_reg26_value();
    bool powered_down = sys_ll_get_ana_reg5_pwdaudpll();
    BK_LOGI(TAG, "SPI1 scope: TX DMA %u B, GPIO2 SCK, GPIO3 CS high; targets NOT measured; shutter GPIO51: next\r\n", SCOPE_BYTES);
    /* Active low, external pull-up. Require a stable release even at boot. */
    bool sampled_down = !bk_gpio_get_input(GPIO_51);
    bool armed = false;
    uint32_t changed_at = rtos_get_time();
    sys_hal_apll_en(1);
    const unsigned count = sizeof(steps) / sizeof(steps[0]);
    for (unsigned i = 0; ; i = (i + 1) % count) {
        sys_hal_spi_select_clock(NAND_SPI, SPI_CLK_XTAL);
        scope_apll(steps[i].cal, 0xC2A0AE86);
        spi_ll_set_clk_div(nand_hw, steps[i].div);
        sys_hal_spi_select_clock(NAND_SPI, SPI_CLK_APLL);
        unsigned src = sys_ll_get_cpu_26m_wdt_clk_div_clksel_spi1();
        uint32_t cal = sys_ll_get_ana_reg26_value();
        unsigned div = nand_hw->ctrl.clk_rate;
        BK_LOGI(TAG, "SPI1 scope #%u %s target=%u Hz SRC=%u DIV=%u CAL=0x%08lx CFG=0x%08lx\r\n",
                i + 1, i == 0 ? "reference" : (i == 1 ? "unstable control" : "experimental"),
                steps[i].hz, src, div, (unsigned long)cal, (unsigned long)sys_ll_get_ana_reg25_value());
        bool ok = src == 1 && cal == steps[i].cal && div == steps[i].div;
        uint32_t start = rtos_get_time();
        uint32_t last_yield = start;
        uint64_t active_us = 0;
        unsigned batches = 0;
        while (ok) {
            uint64_t before = bk_aon_rtc_get_us();
            ok = scope_dma_burst(dma);
            if (!ok) break;
            active_us += bk_aon_rtc_get_us() - before;
            ++batches;
            uint32_t now = rtos_get_time();
            bool down = !bk_gpio_get_input(GPIO_51);
            if (down != sampled_down) {
                sampled_down = down;
                changed_at = now;
            }
            bool stable = now - changed_at >= 25u;
            if (stable && !down) armed = true;
            bool next = stable && down && armed;
            if (next || now - start >= 5000u) {
                if (active_us) {
                    unsigned kbps = (unsigned)((uint64_t)batches * SCOPE_BYTES * 8000u / active_us);
                    BK_LOGI(TAG, "SPI1 scope #%u DMA avg_us/%uB=%u payload_kbps=%u batches=%u\r\n",
                            i + 1, SCOPE_BYTES, (unsigned)(active_us / batches), kbps, batches);
                }
                if (next) {
                    armed = false;
                    break;
                }
                start = now;
                active_us = 0;
                batches = 0;
            }
            if (now - last_yield >= 100u) {
                rtos_delay_milliseconds(1);
                last_yield = rtos_get_time();
            }
        }
        if (!ok) {
            BK_LOGE(TAG, "SPI1 scope aborted at #%u: check SRC/CAL/DIV, CS and transfer\r\n", i + 1);
            break;
        }
    }
    sys_hal_spi_select_clock(NAND_SPI, SPI_CLK_XTAL);
    spi_ll_set_clk_div(nand_hw, NAND_SPI_XTAL_HZ / (2u * NAND_SPI_INIT_HZ));
    scope_apll(saved_cal, saved_cfg);
    if (powered_down) sys_hal_apll_en(0);
    bk_dma_deinit(dma);
    bk_dma_free(DMA_DEV_GSPI1, dma);
    BK_LOGI(TAG, "SPI1 scope failed; SCK stopped, APLL restore requested\r\n");
}
#endif

/* Select the fastest representable SCK no higher than the target. Round
 * the divider UP (the SDK setter rounds down and can overshoot the limit). */
static unsigned nand_spi_set_ceiling(unsigned target_hz, bool use_apll)
{
    unsigned xtal_div = (NAND_SPI_XTAL_HZ / 2u + target_hz - 1u) / target_hz;
    unsigned apll_div = (NAND_SPI_APLL_HZ / 2u + target_hz - 1u) / target_hz;
    unsigned xtal_hz = NAND_SPI_XTAL_HZ / (2u * xtal_div);
    unsigned apll_hz = NAND_SPI_APLL_HZ / (2u * apll_div);
    bool apll = use_apll && apll_hz > xtal_hz && apll_div <= SPI_F_CLK_DIV_M;
    /* No clocks are emitted while selecting the source or divider. */
    spi_ll_set_clk_div(nand_hw, apll ? apll_div : xtal_div);
    sys_hal_spi_select_clock(NAND_SPI, apll ? SPI_CLK_APLL : SPI_CLK_XTAL);
    nand_spi_fault = false;
    return apll ? apll_hz : xtal_hz;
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
static bool nand_spi_wait_ready(bool cleanup)
{
    uint32_t start = rtos_get_time();
    do {
        uint8_t byte = nand_spi_byte(0xFF);
        if (nand_spi_fault) return false;
        if (byte == 0xFF) return true;
    } while ((cleanup || !io_expired()) && rtos_get_time() - start < SD_WRITE_TIMEOUT_MS);
    return false;
}

/* Keep CS asserted for any following R2/R3/R7 or data response. */
static uint8_t nand_spi_cmd(uint8_t cmd, uint32_t arg)
{
    uint8_t frame[] = {0x40u | cmd, arg >> 24, arg >> 16, arg >> 8, arg, 0};
    frame[5] = sd_cmd_crc(frame, 5);
    /* CMD12 interrupts CMD18 with CS still low. Do not poll for idle:
     * the card may already be transmitting the next block. */
#ifdef ATOMCAM_NAND_READ_DIAG
    diag_align_rx = false;
    if (cmd == 0 || cmd == 17) {
        diag_r1_count = 0;
        memset(diag_r1_bytes, 0xff, sizeof(diag_r1_bytes));
    }
#endif
    if (cmd != 12) {
        nand_spi_fault = false;
        bk_gpio_set_output_low(NAND_CS);
        if (!nand_spi_wait_ready(false)) return 0xFF;
    }
    if (!nand_spi_transfer(frame, NULL, sizeof(frame))) return 0xFF;
#ifdef ATOMCAM_NAND_READ_DIAG
    /* Include CMD12's stuff byte. Keep carry through token, payload, CRC
     * and successive CMD18 blocks. Never modify MOSI or the ready poll. */
    diag_previous = 0xff;
    diag_align_rx = diag_early;
#endif
    if (cmd == 12) (void)nand_spi_byte(0xFF); /* SPI stuff byte before R1b */
    for (unsigned i = 0; i < 8; ++i) {
        uint8_t r1 = nand_spi_byte(0xFF);
#ifdef ATOMCAM_NAND_READ_DIAG
        if (cmd == 0 || cmd == 17) diag_r1_bytes[diag_r1_count++] = diag_align_rx ? diag_previous : r1;
#endif
        if (!(r1 & 0x80u)) return r1;
    }
    return 0xFF;
}

static void nand_spi_end(void)
{
#ifdef ATOMCAM_NAND_READ_DIAG
    diag_align_rx = false;
#endif
    bk_gpio_set_output_high(NAND_CS);
    (void)nand_spi_byte(0xFF);
}

static uint32_t nand_spi_read_u32(void)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) value = (value << 8) | nand_spi_byte(0xFF);
    return value;
}

static dma_id_t nand_tx = DMA_ID_MAX, nand_rx = DMA_ID_MAX;
static nand_diag_pending_t nand_pending;
static uint16_t nand_crc_table[256];
static unsigned nand_crc_errors;
static bool nand_pipe;
#ifdef ATOMCAM_NAND_READ_DIAG
#define DIAG_BLOCKS  4u
static uint8_t diag_buf[DIAG_BLOCKS * SECTOR_SIZE] __attribute__((aligned(32)));
#define DIAG_SEQ_BLOCKS 32u
static uint8_t diag_seq_buf[DIAG_SEQ_BLOCKS * SECTOR_SIZE] __attribute__((aligned(32)));
static uint8_t diag_seq_ref[DIAG_SEQ_BLOCKS * SECTOR_SIZE];
enum diag_path { DIAG_POLL, DIAG_DMA, DIAG_FAST, DIAG_BURST };
static enum diag_path diag_path;
static bool diag_timing;
static struct {
    unsigned blocks, count[3], idle_bytes[3], overlap, drained;
    uint64_t wait_us[3], token, payload, align, crc;
} diag_times;
#else
/* FatFs may supply unaligned or external memory. Only DMA to private SRAM;
 * alternate slots so the CPU can verify and copy the preceding sector. */
static uint8_t nand_slots[2][SECTOR_SIZE] __attribute__((aligned(32)));
#endif

static bool nand_finish_pending(void)
{
    if (nand_diag_verify_pending(&nand_pending, nand_crc_table)) return true;
    ++nand_crc_errors;
    BK_LOGW(TAG, "SD NAND DMA sector CRC mismatch\r\n");
    return false;
}

static void nand_dma_release(void)
{
    if (nand_rx != DMA_ID_MAX) {
        bk_dma_deinit(nand_rx);
        bk_dma_free(DMA_DEV_GSPI1_RX, nand_rx);
        nand_rx = DMA_ID_MAX;
    }
    if (nand_tx != DMA_ID_MAX) {
        bk_dma_deinit(nand_tx);
        bk_dma_free(DMA_DEV_GSPI1, nand_tx);
        nand_tx = DMA_ID_MAX;
    }
}

static bool nand_dma_init(uint8_t *first)
{
    const dma_config_t config = {
        .mode = DMA_WORK_MODE_SINGLE,
        .src = {.dev = DMA_DEV_GSPI1_RX, .width = DMA_DATA_WIDTH_8BITS,
                .addr_inc_en = DMA_ADDR_INC_DISABLE, .start_addr = SPI_R_DATA(NAND_SPI)},
        .dst = {.dev = DMA_DEV_DTCM, .width = DMA_DATA_WIDTH_32BITS,
                .addr_inc_en = DMA_ADDR_INC_ENABLE, .start_addr = (uint32_t)first,
                .end_addr = (uint32_t)first + SECTOR_SIZE},
    };
    nand_tx = nand_tx_dma_init();
    if (nand_tx == DMA_ID_MAX) return false;
    nand_rx = bk_dma_alloc(DMA_DEV_GSPI1_RX);
    if (nand_rx == DMA_ID_MAX) goto fail;
    if (bk_dma_init(nand_rx, &config) != BK_OK) {
        bk_dma_free(DMA_DEV_GSPI1_RX, nand_rx);
        nand_rx = DMA_ID_MAX;
        goto fail;
    }
#if CONFIG_SPE
    if (bk_dma_set_src_sec_attr(nand_rx, DMA_ATTR_SEC) != BK_OK ||
        bk_dma_set_dest_sec_attr(nand_rx, DMA_ATTR_SEC) != BK_OK) goto fail;
#endif
    BK_LOGI(TAG, "SD NAND duplex DMA TX=%u RX=%u sector=%u B\r\n",
            (unsigned)nand_tx, (unsigned)nand_rx, SECTOR_SIZE);
    return true;
fail:
    nand_dma_release();
    return false;
}

#ifdef ATOMCAM_NAND_READ_DIAG
/* Poll in batches, but stop decoding at the token. Complete the raw prefix
 * to a cache line so the remaining DMA destination stays aligned. */
static bool diag_raw_read(uint8_t *dst, unsigned count)
{
    bool align = diag_align_rx;
    diag_align_rx = false;
    bool ok = nand_spi_transfer(NULL, dst, count);
    diag_align_rx = align;
    return ok;
}

#define DIAG_TOKEN_BATCH 16u
_Static_assert(DIAG_TOKEN_BATCH <= NAND_SPI_BURST && NAND_SPI_BURST == 32, "DMA prefix alignment");

#endif

/* Arm RX before generating clocks; DMA TX completion alone is not wire idle. */
static bool nand_dma_sector(uint8_t *data, unsigned bytes, uint16_t *write_crc)
{
#ifdef NAND_DATA_TX_DMA
    const uint8_t *src = write_crc ? nand_slots[1] : nand_ff;
    if (bytes != SECTOR_SIZE || bk_dma_set_src_addr(nand_tx, (uint32_t)src,
                                                    (uint32_t)src + bytes) != BK_OK) {
        nand_spi_fault = true;
        return false;
    }
#else
    if (write_crc) return false;
#endif
    spi_ll_clear_tx_fifo(nand_hw);
    spi_ll_clear_rx_fifo(nand_hw);
    spi_ll_clear_tx_finish_int_status(nand_hw);
    spi_ll_clear_rx_finish_int_status(nand_hw);
    spi_ll_clear_rx_overflow_int_status(nand_hw);
    spi_ll_clear_tx_underflow_int_status(nand_hw);
    spi_ll_set_tx_trans_len(nand_hw, bytes);
    spi_ll_set_rx_trans_len(nand_hw, bytes);
#if CONFIG_CACHE_ENABLE
    flush_dcache(data, bytes);
#endif
    bool ok = !nand_spi_fault && !bk_gpio_get_output(NAND_CS) &&
              bk_dma_set_dest_start_addr(nand_rx, (uint32_t)data) == BK_OK &&
              bk_dma_set_transfer_len(nand_rx, bytes) == BK_OK &&
              bk_dma_set_transfer_len(nand_tx, bytes) == BK_OK &&
              bk_dma_start(nand_rx) == BK_OK && bk_dma_start(nand_tx) == BK_OK;
    uint32_t start = rtos_get_time();
    if (ok) spi_ll_enable_tx_rx(nand_hw);
#ifdef NAND_DATA_TX_DMA
    /* Both DMA and CPU only read the frozen TX slot. With NULL carry the
     * CRC routine never modifies it. Send the trailer only after wire idle. */
    if (ok && write_crc)
        *write_crc = nand_diag_finish_sector(nand_slots[1], NULL, nand_crc_table);
#endif
    if (ok && !write_crc && nand_pipe && nand_pending.data) {
        /* Previous and current sectors occupy separate cache lines. Even on
         * a bad CRC, finish the in-flight DMA and trailer before CMD12. */
        (void)nand_finish_pending();
#ifdef ATOMCAM_NAND_READ_DIAG
        ++diag_times.overlap;
#endif
    }
    while (ok) {
        bool expired = rtos_get_time() - start >= NAND_SPI_TIMEOUT_MS;
        uint32_t status = spi_ll_get_interrupt_status(nand_hw);
        if (spi_ll_is_rx_overflow_int_triggered(nand_hw, status) ||
            spi_ll_is_tx_underflow_int_triggered(nand_hw, status)) {
            ok = false;
            break;
        }
        if (spi_ll_is_tx_finish_int_triggered(nand_hw, status) &&
            !bk_dma_get_enable_status(nand_rx) && !bk_dma_get_enable_status(nand_tx)) break;
        if (expired) {
#ifdef ATOMCAM_NAND_READ_DIAG
            ++diag_timeouts;
#endif
            ok = false;
        }
    }
    spi_ll_disable_tx(nand_hw);
    spi_ll_disable_rx(nand_hw);
    if (!ok) BK_LOGE(TAG, "SD NAND DMA failed status=%08lx remaining TX=%lu RX=%lu\r\n",
                     (unsigned long)spi_ll_get_interrupt_status(nand_hw),
                     (unsigned long)bk_dma_get_remain_len(nand_tx),
                     (unsigned long)bk_dma_get_remain_len(nand_rx));
    if (bk_dma_stop(nand_tx) != BK_OK) ok = false;
    if (bk_dma_stop(nand_rx) != BK_OK) ok = false;
    if (!ok) {
        nand_spi_fault = true;
        return false;
    }
#if CONFIG_CACHE_ENABLE
    flush_dcache(data, bytes);
#endif
#ifdef ATOMCAM_NAND_READ_DIAG
    if (diag_path == DIAG_DMA && diag_align_rx) {
        uint64_t start_us = bk_aon_rtc_get_us();
        /* Preserve the token's carry and leave the last raw bit for CRC. */
        for (unsigned i = 0; i < bytes; ++i)
            data[i] = nand_diag_realign(&diag_previous, data[i]);
        diag_times.align += bk_aon_rtc_get_us() - start_us;
    }
#endif
    return true;
}

#ifndef ATOMCAM_NAND_READ_DIAG
static bool nand_ds_sector(uint8_t cmd, uint8_t *dst)
{
    uint8_t *slot = nand_slots[nand_pending.data == nand_slots[0]];
    uint8_t trailer[2];
    if (!nand_dma_sector(slot, SECTOR_SIZE, NULL) || !nand_spi_transfer(NULL, trailer, 2)) return false;
    if (nand_crc_errors) return false; /* Previous sector failed during DMA. */
    nand_diag_defer(&nand_pending, slot, NULL);
    nand_pending.wire = (uint16_t)((trailer[0] << 8) | trailer[1]);
    nand_pending.dst = dst;
    return cmd == 18 || nand_finish_pending();
}
#endif

/* Receive one token, payload and CRC without releasing CS. */
static bool nand_read_block(uint8_t cmd, uint8_t *data, unsigned len)
{
#ifdef ATOMCAM_NAND_READ_DIAG
    uint64_t t0 = diag_timing ? bk_aon_rtc_get_us() : 0;
    bool dma = diag_path != DIAG_POLL && len == SECTOR_SIZE && (cmd == 17 || cmd == 18);
    unsigned prefix = 0, idle = 0;
#endif
    uint8_t token;
    uint32_t start = rtos_get_time();
    do {
#ifdef ATOMCAM_NAND_READ_DIAG
        if (dma && diag_path == DIAG_BURST) {
            uint8_t raw[DIAG_TOKEN_BATCH];
            if (!diag_raw_read(raw, sizeof(raw))) return false;
            unsigned used = nand_diag_scan_token(raw, sizeof(raw), diag_align_rx ? &diag_previous : NULL, &token);
            idle += used - (token != 0xff);
            prefix = sizeof(raw) - used;
            if (token == SD_DATA_START && prefix) memcpy(data, raw + used, prefix);
        } else {
            token = nand_spi_byte(0xFF);
            idle += token == 0xff;
        }
#else
        token = nand_spi_byte(0xFF);
#endif
    } while (token == 0xFF && !nand_spi_fault && rtos_get_time() - start < 100u);
    if (token != SD_DATA_START) {
        BK_LOGW(TAG, "SD NAND CMD%u token=0x%02x\r\n", (unsigned)cmd, (unsigned)token);
        return false;
    }
    uint8_t trailer[2];
#ifdef ATOMCAM_NAND_READ_DIAG
    uint64_t t1 = diag_timing ? bk_aon_rtc_get_us() : 0;
    if (dma) {
        if (prefix) {
            if (!diag_raw_read(data + prefix, NAND_SPI_BURST - prefix)) return false;
            prefix = NAND_SPI_BURST;
        }
        if (!nand_dma_sector(data + prefix, len - prefix, NULL)) return false;
    } else if (!nand_spi_transfer(NULL, data, len)) return false;
#else
    if (nand_rx != DMA_ID_MAX && len == SECTOR_SIZE && (cmd == 17 || cmd == 18)) {
        if (cmd == 17) nand_crc_errors = 0;
        return nand_ds_sector(cmd, data);
    }
    if (!nand_spi_transfer(NULL, data, len)) return false;
#endif
    uint16_t crc = 0;
#ifdef ATOMCAM_NAND_READ_DIAG
    uint64_t t2 = diag_timing ? bk_aon_rtc_get_us() : 0;
    bool fused = dma && (diag_path == DIAG_FAST || diag_path == DIAG_BURST);
    if (nand_pipe) {
        nand_diag_defer(&nand_pending, data, diag_align_rx ? &diag_previous : NULL);
    } else if (fused) {
        /* Finish before reading the trailer: its MSB is in the DMA buffer. */
        crc = nand_diag_finish_sector(data, diag_align_rx ? &diag_previous : NULL, nand_crc_table);
    }
#endif
    if (!nand_spi_transfer(NULL, trailer, sizeof(trailer))) return false;
#ifdef ATOMCAM_NAND_READ_DIAG
    if (!fused)
#endif
    {
        for (unsigned i = 0; i < len; ++i) crc = sd_data_crc(crc, data[i]);
    }
#ifdef ATOMCAM_NAND_READ_DIAG
    if (diag_timing) {
        /* Timed CMD18 always starts at the base of its receive buffer. */
        unsigned k = cmd == 17 ? 0 : (data == diag_buf || data == diag_seq_buf ? 1 : 2);
        ++diag_times.count[k];
        diag_times.idle_bytes[k] += idle;
        diag_times.wait_us[k] += t1 - t0;
        ++diag_times.blocks;
        diag_times.token += t1 - t0;
        diag_times.payload += t2 - t1;
        diag_times.crc += bk_aon_rtc_get_us() - t2;
    }
#endif
    uint16_t wire_crc = (uint16_t)((trailer[0] << 8) | trailer[1]);
#ifdef ATOMCAM_NAND_READ_DIAG
    if (nand_pipe) {
        nand_pending.wire = wire_crc;
        return nand_crc_errors == 0;
    }
#endif
    if (crc != wire_crc) {
#ifdef ATOMCAM_NAND_READ_DIAG
        ++nand_crc_errors;
#endif
        BK_LOGW(TAG, "onboard SD NAND CMD%u data CRC mismatch\r\n", (unsigned)cmd);
        return false;
    }
    return true;
}

/* CMD9/10 return a 16-byte register; CMD17 returns a 512-byte sector. */
static bool nand_read_data(uint8_t cmd, uint32_t arg, uint8_t *data, unsigned len)
{
    uint8_t r1 = nand_spi_cmd(cmd, arg);
    bool ok = r1 == 0 && nand_read_block(cmd, data, len);
    nand_spi_end();
    if (r1) BK_LOGW(TAG, "SD NAND CMD%u R1=0x%02x\r\n", (unsigned)cmd, (unsigned)r1);
#ifdef ATOMCAM_NAND_READ_DIAG
    if (cmd == 17 && (!ok || nand_spi_fault)) {
        const uint8_t *p = diag_r1_bytes;
        BK_LOGW(TAG, "NAND-RO CMD17 arg=0x%08lx R1 poll (FF padded): %02x %02x %02x %02x %02x %02x %02x %02x\r\n",
                (unsigned long)arg, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
    }
#endif
    return ok && !nand_spi_fault;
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

static uint32_t init_onboard_nand(bool conservative)
{
    data_clock_hz[DISK_NAND] = 0;
#ifndef ATOMCAM_NAND_READ_DIAG
    nand_dma_release(); /* Always establish the reference with polling. */
    nand_pipe = false;
    nand_pending.data = NULL;
#endif
    bk_err_t ret = nand_spi_init();
    if (ret != BK_OK) {
        BK_LOGW(TAG, "onboard SD NAND SPI1 setup failed: %d\r\n", (int)ret);
        return 0;
    }
    (void)nand_spi_set_ceiling(NAND_SPI_INIT_HZ, false);
    bk_gpio_set_output_high(NAND_CS);
    rtos_delay_milliseconds(40);
    /* >=74 clocks with CS/MOSI high, under the 400 kHz identification limit. */
    if (!nand_spi_transfer(NULL, NULL, 10)) return 0;

    uint8_t r1;
    unsigned cmd = 0;
#ifdef ATOMCAM_NAND_READ_DIAG
    diag_early = false; /* Re-probe from raw bytes on every initialization. */
#endif
    for (unsigned i = 0; ; ++i) {
        r1 = nand_spi_cmd(0, 0);
        nand_spi_end();
#ifdef ATOMCAM_NAND_READ_DIAG
        BK_LOGI(TAG, "NAND-RO CMD0 try=%u R1=0x%02x SPI_fault=%u CS=%u SRC=%u DIV=%u\r\n",
                i + 1, (unsigned)r1, (unsigned)nand_spi_fault, (unsigned)bk_gpio_get_output(NAND_CS),
                (unsigned)sys_ll_get_cpu_26m_wdt_clk_div_clksel_spi1(), (unsigned)nand_hw->ctrl.clk_rate);
        if (diag_r1_count >= 2)
            BK_LOGI(TAG, "NAND-RO CMD0 raw tail=%02x %02x\r\n",
                    diag_r1_bytes[diag_r1_count - 2], diag_r1_bytes[diag_r1_count - 1]);
        if (nand_spi_fault) goto command_failed;
        bool signature = nand_diag_early_idle(diag_r1_bytes, diag_r1_count);
        if (diag_early) {
            /* A second CMD0 must independently produce the same raw frame
             * and decode as IDLE. Never reinterpret an ordinary FF 03. */
            if (!signature || r1 != SD_R1_IDLE) goto command_failed;
            BK_LOGI(TAG, "NAND-RO CMD0 repeated FE 03, corrected IDLE; verifying CMD8\r\n");
        } else if (signature && r1 == 0x03) {
            diag_early = true;
            BK_LOGI(TAG, "NAND-RO CMD0 FE 03 candidate; retry with 1 bit RX correction\r\n");
        }
#endif
        if (r1 == SD_R1_IDLE) break;
        if (i == 4) goto command_failed;
        rtos_delay_milliseconds(10);
    }

    cmd = 8;
    r1 = nand_spi_cmd(8, SD_IF_COND);
    bool v2 = r1 == SD_R1_IDLE;
    uint32_t r7 = v2 ? nand_spi_read_u32() : 0;
    nand_spi_end();
#ifdef ATOMCAM_NAND_READ_DIAG
    BK_LOGI(TAG, "NAND-RO CMD8 RX correction=%u R1=%02x R7=%08lx\r\n",
            (unsigned)diag_early, (unsigned)r1, (unsigned long)r7);
    if (nand_spi_fault || (diag_early && (!v2 || (r7 & 0xfffu) != SD_IF_COND)))
        goto command_failed;
#endif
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
    if (!nand_read_data(17, 0, probe_reference, SECTOR_SIZE)) return 0;

    /* The SDK initializes the ~98 MHz APLL when requested above 26 MHz.
     * Do not transfer at that request's rounded rate. With the stock clock
     * sources the fastest legal divider is ~24.5 MHz (also below the card's
     * default-speed limit). Do not retune the shared APLL. */
    /* A cold-start retry uses only the fixed crystal, not the shared APLL. */
    bool apll = !conservative && bk_spi_set_baud_rate(NAND_SPI, 40000000u) == BK_OK;
    unsigned selected = 0, last = 0;
    for (unsigned target = conservative ? 13000000u : NAND_SPI_DS_HZ; target >= 5000000u; target -= 5000000u) {
        unsigned hz = nand_spi_set_ceiling(target, apll);
        if (hz == last) continue; /* Adjacent targets can map to the same divider. */
        last = hz;
        BK_LOGI(TAG, "SPI1 probe %u Hz drive SCK/CS/MOSI/MISO=%u/%u/%u/%u\r\n",
                hz, storage_drive(GPIO_2), storage_drive(GPIO_3), storage_drive(GPIO_4), storage_drive(GPIO_5));
        unsigned i;
        for (i = 0; i < STORAGE_PROBE_READS; ++i) {
            if (!nand_read_data(17, 0, probe_readback, SECTOR_SIZE) ||
                memcmp(probe_reference, probe_readback, SECTOR_SIZE)) break;
        }
        if (i == STORAGE_PROBE_READS) {
            selected = hz;
            break;
        }
        BK_LOGW(TAG, "SD NAND SPI1 %u Hz read test failed; lowering clock\r\n", hz);
    }
    if (!selected) {
        selected = nand_spi_set_ceiling(NAND_SPI_INIT_HZ, false);
        if (!nand_read_data(17, 0, probe_readback, SECTOR_SIZE) ||
            memcmp(probe_reference, probe_readback, SECTOR_SIZE)) return 0;
    }
    BK_LOGI(TAG, "SD NAND SPI1 burst=%u bytes, poll timeout=%u ms\r\n",
            NAND_SPI_BURST, NAND_SPI_TIMEOUT_MS);
#ifndef ATOMCAM_NAND_READ_DIAG
    if (selected == NAND_SPI_DS_HZ && nand_dma_init(nand_slots[0])) {
        nand_diag_crc_table(nand_crc_table);
        if (!nand_read_data(17, 0, probe_readback, SECTOR_SIZE) ||
            memcmp(probe_reference, probe_readback, SECTOR_SIZE)) {
            BK_LOGW(TAG, "SD NAND DMA reference failed; aborting probe\r\n");
            nand_dma_release();
            return 0;
        }
        nand_pipe = true;
    }
    BK_LOGI(TAG, "SD NAND DS SCK=%u Hz read=%s write=%s\r\n",
            selected, nand_pipe ? "DMA+PIPE" : "POLL",
            nand_pipe ? "JPEG/MP4/F3 CMD25 DMA+CRC, other POLL" : "POLL");
#endif
    data_clock_hz[DISK_NAND] = selected;
    BK_LOGI(TAG, "onboard SD NAND detected (SPI1, MID=0x%02x, OCR=0x%08lx, %lu sectors, nominal SCK=%u Hz)\r\n",
            (unsigned)cid[0], (unsigned long)ocr, (unsigned long)sectors, selected);
    return sectors;

command_failed:
    BK_LOGW(TAG, "onboard SD NAND init failed at CMD%u (R1=0x%02x)\r\n", cmd, (unsigned)r1);
    return 0;
}

static uint32_t nand_address(LBA_t sector)
{
    return nand_block_addressed ? sector : sector * SECTOR_SIZE;
}

static DRESULT nand_read_batch(LBA_t sector, uint8_t *data, UINT count)
{
#ifndef ATOMCAM_NAND_READ_DIAG
    nand_crc_errors = 0;
#endif
    ++nand_stats.cmd18;
    uint8_t r1 = nand_spi_cmd(18, nand_address(sector));
    if (r1 != 0 && r1 != 0xFF) {
        nand_spi_end();
        if (r1 == SD_R1_ILLEGAL && !nand_spi_fault) {
            nand_multi_read_unsupported = true;
            BK_LOGW(TAG, "SD NAND CMD18 unsupported; reverting to CMD17\r\n");
            return RES_PARERR;
        }
        BK_LOGW(TAG, "SD NAND CMD18 rejected R1=0x%02x\r\n", (unsigned)r1);
        return RES_ERROR;
    }

    UINT done = 0;
    while (r1 == 0 && done < count && !io_expired() &&
           nand_read_block(18, data + done * SECTOR_SIZE, SECTOR_SIZE)) ++done;
    if (nand_pipe) {
        if (done == count) {
#ifdef ATOMCAM_NAND_READ_DIAG
            ++diag_times.drained;
#endif
            (void)nand_finish_pending();
        }
        /* Discard an incomplete sector on a token, trailer or DMA error. */
        nand_pending.data = NULL;
    }
    nand_stats.read_multi_blocks += done;
    /* A missing R1 may also mean the card entered streaming mode. Always
     * try to stop, even after CRC/token failure or a cooperative deadline. */
    uint8_t stop_r1 = nand_spi_fault ? 0xff : nand_spi_cmd(12, 0);
    bool stopped = stop_r1 == 0 && nand_spi_wait_ready(true);
    nand_spi_end();
    if (!stopped || nand_spi_fault) {
        nand_stream_unknown = true;
        BK_LOGW(TAG, "SD NAND CMD12 failed at LBA=%lu R1=0x%02x; reboot required\r\n",
                (unsigned long)sector, (unsigned)stop_r1);
        return RES_ERROR;
    }
    if (nand_pipe && nand_crc_errors) {
        BK_LOGW(TAG, "SD NAND PIPE CRC failure batch LBA=%lu completed=%u\r\n", (unsigned long)sector, done);
        return RES_ERROR;
    }
    if (done != count) {
        BK_LOGW(TAG, "SD NAND CMD18 incomplete LBA=%lu blocks=%u/%u R1=0x%02x\r\n",
                (unsigned long)sector, done, count, (unsigned)r1);
        return RES_ERROR;
    }
    return RES_OK;
}

#ifdef ATOMCAM_NAND_READ_DIAG
/* No diskio/FatFs: compare the same scattered windows against slow CMD17
 * reads on every pass. Never retry a failed CMD18 as a successful CMD17. */
#define DIAG_WINDOWS 8u
#define DIAG_ROUNDS  64u
static uint32_t diag_lba[DIAG_WINDOWS];
static uint8_t diag_ref[DIAG_WINDOWS][DIAG_BLOCKS * SECTOR_SIZE];

static bool diag_reference(uint32_t sectors)
{
    if (sectors < DIAG_WINDOWS * DIAG_BLOCKS || sectors < DIAG_SEQ_BLOCKS) return false;
    for (unsigned b = 0; b < DIAG_SEQ_BLOCKS; ++b) {
        if (!nand_read_data(17, nand_address(b), diag_seq_ref + b * SECTOR_SIZE, SECTOR_SIZE))
            return false;
    }
    for (unsigned w = 0; w < DIAG_WINDOWS; ++w) {
        diag_lba[w] = (uint64_t)(sectors - DIAG_BLOCKS) * w / (DIAG_WINDOWS - 1);
        for (unsigned b = 0; b < DIAG_BLOCKS; ++b) {
            if (!nand_read_data(17, nand_address(diag_lba[w] + b),
                                diag_ref[w] + b * SECTOR_SIZE, SECTOR_SIZE)) return false;
        }
    }
    return true;
}

/* Group 1: query first, then switch at XTAL speed. nand_read_data checks
 * the whole 64-byte status CRC and supplies eight trailing clocks. */
static bool diag_switch(bool high)
{
    uint8_t status[64];
    unsigned fn = high ? 1u : 0u;
    unsigned mask = 1u << fn;
    for (unsigned set = 0; set <= 1; ++set) {
        if (!nand_read_data(6, (set << 31) | 0x00fffff0u | fn, status, sizeof(status))) {
            BK_LOGW(TAG, "NAND-RO CMD6 %s fn=%u failed\r\n", set ? "switch" : "check", fn);
            return false;
        }
        BK_LOGI(TAG, "NAND-RO CMD6 %s fn=%u support=0x%02x selected=%u ver=%u busy=0x%02x\r\n",
                set ? "switch" : "check", fn, status[13], status[16] & 15u, status[17], status[29]);
        if (!(status[13] & mask) || (status[16] & 15u) != fn || status[17] > 1 ||
            (status[17] == 1 && (status[29] & mask))) return false;
    }
    rtos_delay_milliseconds(1);
    return true;
}

/* Keep CS asserted after the normal R1 poll, even for an unexpected R1.
 * Capture without compensation. Return bit phase, or -1 for invalid data. */
static int diag_capture(const char *mode, unsigned block)
{
    (void)nand_spi_cmd(17, nand_address(block));
    memcpy(diag_buf, diag_r1_bytes, diag_r1_count);
    bool got = diag_r1_count && nand_spi_transfer(NULL, diag_buf + diag_r1_count,
                                                 sizeof(diag_buf) - diag_r1_count);
    nand_spi_end();
    if (!got || nand_spi_fault) {
        BK_LOGE(TAG, "NAND-RO RAW %s capture failed\r\n", mode);
        return -1;
    }
    const uint8_t *p = diag_buf;
    BK_LOGI(TAG, "NAND-RO RAW %s 6500 kHz LBA=%u poll=%u head=%02x %02x %02x %02x %02x %02x %02x %02x\r\n",
            mode, block, diag_r1_count, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
    nand_diag_frame_t f;
    bool full = nand_diag_decode(p, sizeof(diag_buf), diag_ref[0] + block * SECTOR_SIZE, &f);
    bool valid = full && f.crc == f.wire_crc && f.match;
    BK_LOGI(TAG, "NAND-RO RAW %s R1_bit=%u R1=%02x token=%02x full=%u CRC=%04x wire=%04x match=%u %s\r\n",
            mode, f.r1_bit, f.r1, f.token, full, f.crc, f.wire_crc, f.match,
            !valid ? "INVALID" : f.r1_bit % 8 ? "SHIFTED" : "ALIGNED");
    return valid ? (int)(f.r1_bit % 8) : -1;
}

/* CMD6's function number is not a guarantee of receive alignment. Measure
 * both transitions with raw bytes, before applying any correction. */
static bool diag_calibrate_rx(const char *stage)
{
    diag_early = false;
    int phase = diag_capture(stage, 3);
    if ((phase != 0 && phase != 7) || diag_capture(stage, 0) != phase) {
        BK_LOGE(TAG, "NAND-RO %s inconsistent or invalid frames; power cycle required\r\n", stage);
        return false;
    }
    if (phase == 7 && !memcmp(diag_ref[0], diag_ref[0] + 1, SECTOR_SIZE - 1)) {
        BK_LOGE(TAG, "NAND-RO LBA 0 uniform; insufficient alignment evidence, power cycle required\r\n");
        return false;
    }
    diag_early = phase == 7;
    BK_LOGI(TAG, "NAND-RO %s RX correction=%u bit\r\n", stage, (unsigned)diag_early);
    return true;
}

/* Keep the first address identical to the first CMD17 in diag_pass. */
static bool diag_xtal_check(void)
{
    bool safe = !nand_stream_unknown && !nand_spi_fault;
    (void)nand_spi_set_ceiling(6500000u, false);
    if (!safe) {
        BK_LOGE(TAG, "NAND-RO unsafe stream or SPI fault; no recovery command, power cycle required\r\n");
        return false;
    }
    for (unsigned n = 0; n < 2; ++n) {
        unsigned lba = n ? 0 : 3;
        if (!nand_read_data(17, nand_address(lba), diag_buf, SECTOR_SIZE) ||
            memcmp(diag_buf, diag_ref[0] + lba * SECTOR_SIZE, SECTOR_SIZE)) {
            BK_LOGE(TAG, "NAND-RO HS XTAL 6500 kHz CMD17 LBA=%u FAIL; power cycle required\r\n", lba);
            return false;
        }
    }
    BK_LOGI(TAG, "NAND-RO HS XTAL 6500 kHz CMD17 LBA=3,0 PASS\r\n");
    return true;
}

static bool diag_pass(unsigned khz, unsigned div, uint32_t cal, enum diag_path path)
{
    scope_apll(cal, 0xC2A0AE86);
    spi_ll_set_clk_div(nand_hw, div);
    sys_hal_spi_select_clock(NAND_SPI, SPI_CLK_APLL);
    bool ok = sys_ll_get_cpu_26m_wdt_clk_div_clksel_spi1() == 1 &&
              nand_hw->ctrl.clk_rate == div && sys_ll_get_ana_reg26_value() == cal;
    BK_LOGI(TAG, "NAND-RO target=%u kHz CAL=0x%08lx DIV=%u regs=%s\r\n",
            khz, (unsigned long)cal, div, ok ? "OK" : "FAIL");
    nand_crc_errors = diag_timeouts = 0;
    unsigned singles = 0, multi = 0, mismatches = 0;
    memset(&diag_times, 0, sizeof(diag_times));
    diag_path = path;
    diag_timing = true;
    uint32_t rng = 0x72580001u;
    uint64_t started = bk_aon_rtc_get_us();
    for (unsigned r = 0; ok && r < DIAG_ROUNDS; ++r) {
        rng = rng * 1664525u + 1013904223u;
        unsigned w = (rng >> 16) % DIAG_WINDOWS;
        unsigned b = (rng >> 24) % DIAG_BLOCKS;
        uint32_t lba = diag_lba[w] + b;
        ok = nand_read_data(17, nand_address(lba), diag_buf, SECTOR_SIZE);
        if (ok && memcmp(diag_buf, diag_ref[w] + b * SECTOR_SIZE, SECTOR_SIZE)) {
            ++mismatches;
            ok = false;
        }
        if (ok) {
            ++singles;
            w = r % DIAG_WINDOWS;
            lba = diag_lba[w];
            ok = nand_read_batch(lba, diag_buf, DIAG_BLOCKS) == RES_OK;
            if (ok && memcmp(diag_buf, diag_ref[w], sizeof(diag_buf))) {
                ++mismatches;
                ok = false;
            }
            if (ok) multi += DIAG_BLOCKS;
        }
        if (!ok) BK_LOGW(TAG, "NAND-RO failed round=%u LBA=%lu\r\n", r + 1, (unsigned long)lba);
        if ((r & 15u) == 15u) rtos_delay_milliseconds(1);
    }
    uint64_t us = bk_aon_rtc_get_us() - started;
    unsigned kib_s = us ? (unsigned)((singles + multi) * 500000ull / us) : 0;
    diag_timing = false;
    diag_path = DIAG_POLL;
    static const char *const modes[] = {"POLL", "DMA", "FAST", "BURST"};
    const char *mode = modes[path];
    BK_LOGI(TAG, "NAND-RO %s %u kHz %s CMD17=%u CMD18_blocks=%u CRC=%u SPI_timeout=%u mismatch=%u %u KiB/s\r\n",
            mode, khz, ok ? "PASS" : "FAIL", singles, multi, nand_crc_errors, diag_timeouts, mismatches, kib_s);
    unsigned n = diag_times.blocks;
    if (n) BK_LOGI(TAG, "NAND-RO %s avg_us/block token=%u payload=%u dma_align=%u crc_rx_calc=%u total=%u\r\n",
                   mode, (unsigned)(diag_times.token / n), (unsigned)(diag_times.payload / n),
                   (unsigned)(diag_times.align / n), (unsigned)(diag_times.crc / n), (unsigned)(us / n));
    if (ok && (path == DIAG_FAST || path == DIAG_BURST)) {
        for (unsigned k = 0; k < 3; ++k) {
            unsigned count = diag_times.count[k];
            if (count) BK_LOGI(TAG, "NAND-RO %s %s token_us=%u idle_B=%u blocks=%u\r\n", mode,
                    k == 0 ? "CMD17" : k == 1 ? "CMD18-first" : "CMD18-next",
                    (unsigned)(diag_times.wait_us[k] / count), diag_times.idle_bytes[k] / count, count);
        }
    }
    return ok;
}

/* A separate sequential benchmark, not part of the mixed KiB/s. Same
 * 32-sector extent and byte count at every depth, including CMD12 and
 * reference comparisons. Keep the DMA granularity at one sector. */
static bool diag_sequential(unsigned khz, bool pipe)
{
    static const unsigned depths[] = {1, 4, 8, 16, 32};
    const char *mode = pipe ? "PIPE" : "SEQ";
    for (unsigned d = pipe ? 1 : 0; d < sizeof(depths) / sizeof(depths[0]); ++d) {
        unsigned depth = depths[d], done = 0, mismatch = 0;
        bool ok = true;
        nand_crc_errors = diag_timeouts = 0;
        memset(&diag_times, 0, sizeof(diag_times));
        diag_path = DIAG_FAST;
        nand_pipe = pipe;
        nand_pending.data = NULL;
        diag_timing = true;
        uint64_t started = bk_aon_rtc_get_us();
        for (unsigned pass = 0; ok && pass < 8; ++pass) {
            for (unsigned b = 0; b < DIAG_SEQ_BLOCKS; b += depth) {
                ok = depth == 1 ? nand_read_data(17, nand_address(b), diag_seq_buf, SECTOR_SIZE)
                                : nand_read_batch(b, diag_seq_buf, depth) == RES_OK;
                if (ok && memcmp(diag_seq_buf, diag_seq_ref + b * SECTOR_SIZE, depth * SECTOR_SIZE)) {
                    ++mismatch;
                    ok = false;
                }
                if (!ok) {
                    BK_LOGW(TAG, "NAND-RO %s failed pass=%u LBA=%u depth=%u\r\n", mode, pass + 1, b, depth);
                    break;
                }
                done += depth;
            }
        }
        uint64_t us = bk_aon_rtc_get_us() - started;
        diag_timing = nand_pipe = false;
        diag_path = DIAG_POLL;
        if (pipe) {
            BK_LOGI(TAG, "NAND-RO PIPE checks during_DMA=%u final=%u\r\n", diag_times.overlap, diag_times.drained);
            ok = ok && diag_times.drained == done / depth && diag_times.overlap == done - done / depth;
        }
        unsigned first = depth == 1 ? 0 : 1;
        unsigned n = diag_times.count[first], m = diag_times.count[2];
        BK_LOGI(TAG, "NAND-RO %s %u kHz depth=%u %s blocks=%u CRC=%u SPI_timeout=%u mismatch=%u %u KiB/s\r\n",
                mode, khz, depth, ok ? "PASS" : "FAIL", done, nand_crc_errors, diag_timeouts, mismatch,
                us ? (unsigned)(done * 500000ull / us) : 0);
        if (!ok) return false;
        BK_LOGI(TAG, "NAND-RO %s avg_us/block first_token=%u next_token=%u %s=%u %s=%u total=%u\r\n",
                mode, n ? (unsigned)(diag_times.wait_us[first] / n) : 0,
                m ? (unsigned)(diag_times.wait_us[2] / m) : 0,
                pipe ? "dma_and_prev_crc" : "payload", (unsigned)(diag_times.payload / done),
                pipe ? "trailer" : "crc_rx_calc", (unsigned)(diag_times.crc / done), (unsigned)(us / done));
        rtos_delay_milliseconds(1);
    }
    return true;
}

/* Same addresses, seed, CRC and reference checks; no fallback during DMA. */
static bool diag_compare(unsigned khz, unsigned div, uint32_t cal)
{
    if (!diag_pass(khz, div, cal, DIAG_POLL) || !diag_pass(khz, div, cal, DIAG_DMA) ||
        !diag_pass(khz, div, cal, DIAG_FAST) || !diag_pass(khz, div, cal, DIAG_BURST)) return false;
    return (khz != 24576 && khz != 40000) ||
           (diag_sequential(khz, false) && diag_sequential(khz, true));
}

void atomcam_nand_read_diag(void)
{
    BK_LOGI(TAG, "NAND-RO: no mount, no writes; preparing XTAL reference\r\n");
    /* The diagnostic skips the UI and starts much earlier than normal boot.
     * Preserve the early probe, then allow a cold card time to settle with CS high. */
    static const unsigned wait_ms[] = {0, 900, 500};
    uint32_t sectors = 0;
    for (unsigned i = 0; i < sizeof(wait_ms) / sizeof(wait_ms[0]); ++i) {
        if (wait_ms[i]) rtos_delay_milliseconds(wait_ms[i]);
        BK_LOGI(TAG, "NAND-RO init attempt=%u XTAL wait_ms=%u\r\n", i + 1, wait_ms[i]);
        sectors = init_onboard_nand(true);
        if (sectors || nand_spi_fault || !nand_spi_initialized || !bk_gpio_get_output(NAND_CS)) break;
    }
    if (!sectors) {
        BK_LOGE(TAG, "NAND-RO initialization failed; fully power off board and retry\r\n");
        return;
    }
    if (!diag_reference(sectors)) {
        BK_LOGE(TAG, "NAND-RO reference failed; stop\r\n");
        return;
    }
    uint32_t cfg = sys_ll_get_ana_reg25_value(), cal = sys_ll_get_ana_reg26_value();
    bool powered_down = sys_ll_get_ana_reg5_pwdaudpll();
    sys_hal_apll_en(1);
    static const struct { unsigned khz; uint32_t cal; } hs[] = {
        {30000, 0x85C4EC4E}, {32000, 0x86276276}, {36000, 0x86EC4EC4}, {40000, 0x87B13B13},
    };
    unsigned passed = 0;
    bool boot_early = diag_early;
    (void)nand_spi_set_ceiling(6500000u, false);
    if (!diag_calibrate_rx("BOOT") || diag_early != boot_early) {
        BK_LOGE(TAG, "NAND-RO boot alignment unconfirmed; power cycle required\r\n");
        goto restore;
    }
    if (!nand_dma_init(diag_buf)) {
        BK_LOGE(TAG, "NAND-RO DMA setup failed; stop\r\n");
        goto restore;
    }
    nand_diag_crc_table(nand_crc_table);
    bool baseline = diag_compare(24576, 2, 0x8973CA6F);
    bool safe = !nand_stream_unknown && !nand_spi_fault;
    (void)nand_spi_set_ceiling(6500000u, false);
    if (!safe || !baseline || !diag_switch(true)) {
        BK_LOGW(TAG, "NAND-RO HS skipped: baseline or CMD6 not confirmed; power cycle before reuse\r\n");
        goto restore;
    }
    /* Change one variable at a time: confirm HS at the CMD6 clock, then
     * repeat the exact DS baseline with HS active before increasing SCK. */
    if (!diag_calibrate_rx("HS") || !diag_xtal_check()) goto restore;
    BK_LOGI(TAG, "NAND-RO HS control at 24576 kHz\r\n");
    bool control = diag_compare(24576, 2, 0x8973CA6F);
    if (!diag_xtal_check()) goto restore;
    if (control) {
        for (unsigned i = 0; i < sizeof(hs) / sizeof(hs[0]); ++i) {
            if (diag_compare(hs[i].khz, 1, hs[i].cal)) ++passed;
            if (!diag_xtal_check()) goto restore;
        }
    } else {
        BK_LOGW(TAG, "NAND-RO HS control failed; skipping 30-40 MHz\r\n");
    }
    if (!diag_switch(false)) {
        BK_LOGE(TAG, "NAND-RO default mode unconfirmed; power cycle required\r\n");
        goto restore;
    }
    if (!diag_calibrate_rx("POST-DS")) goto restore;
    baseline = diag_compare(24576, 2, 0x8973CA6F);
    BK_LOGI(TAG, "NAND-RO done HS passed=%u/4 final reference=%s POST-DS phase=%s\r\n",
            passed, baseline ? "PASS" : "FAIL", diag_early ? "SHIFTED" : "ALIGNED");
    if (diag_early || !baseline)
        BK_LOGW(TAG, "NAND-RO original DS read state not restored; power cycle before reuse\r\n");
restore:
    nand_dma_release();
    diag_early = false;
    (void)nand_spi_set_ceiling(NAND_SPI_INIT_HZ, false);
    scope_apll(cal, cfg);
    if (powered_down) sys_hal_apll_en(0);
}
#endif

/* Measure post-response and stop-token ready waits, not command setup. */
static bool nand_program_ready(bool cleanup)
{
    uint32_t started = (uint32_t)bk_aon_rtc_get_us();
    bool ready = nand_spi_wait_ready(cleanup);
    uint32_t elapsed = (uint32_t)bk_aon_rtc_get_us() - started;
    if (cleanup) nand_stats.stop_busy_us += elapsed;
    else nand_stats.data_busy_us += elapsed;
    unsigned bucket = elapsed < 100 ? 0 : elapsed < 500 ? 1 : elapsed < 1000 ? 2 :
                      elapsed < 5000 ? 3 : elapsed < 20000 ? 4 : 5;
    ++nand_stats.waits[bucket];
    if (elapsed > nand_stats.max_busy_us) nand_stats.max_busy_us = elapsed;
    return ready;
}

static nand_write_window_t nand_window;

FRESULT atomcam_storage_write_data(FIL *file, const void *src, UINT bytes, UINT *written)
{
    return nand_window_write(&nand_window, &volumes[DISK_NAND], file, src, bytes, written);
}

/* Keep CS low through data response and card busy. */
static bool nand_write_block(uint8_t token, const uint8_t *data, uint8_t *response)
{
    uint16_t crc = 0;
    bool dma = false;
#ifdef NAND_DATA_TX_DMA
    dma = nand_pipe && !nand_pending.data &&
          nand_window_sector(&nand_window, data, token == SD_MULTI_WRITE_START);
    if (dma) {
        /* With storage locked and no read pending, reuse both read slots:
         * one immutable TX snapshot, one sink to drain the full RX FIFO. */
        memcpy(nand_slots[1], data, SECTOR_SIZE);
#if CONFIG_CACHE_ENABLE
        flush_dcache(nand_slots[1], SECTOR_SIZE);
#endif
    } else
#endif
    {
        for (unsigned i = 0; i < SECTOR_SIZE; ++i) crc = sd_data_crc(crc, data[i]);
    }
    const uint8_t prefix[] = {0xFF, token};
    *response = 0xFF;
    if (!nand_spi_transfer(prefix, NULL, sizeof(prefix))) return false;
#ifdef NAND_DATA_TX_DMA
    if (dma) {
        if (!nand_dma_sector(nand_slots[0], SECTOR_SIZE, &crc)) {
            nand_stream_unknown = true; /* Never replay a partial CMD24/25. */
            return false;
        }
    } else
#endif
    {
        if (!nand_spi_transfer(data, NULL, SECTOR_SIZE)) return false;
    }
    const uint8_t trailer[] = {crc >> 8, crc};
    if (!nand_spi_transfer(trailer, NULL, sizeof(trailer))) return false;
    for (unsigned i = 0; i < 8 && *response == 0xFF && !nand_spi_fault; ++i) {
        *response = nand_spi_byte(0xFF);
    }
    if (!nand_program_ready(false) || (*response & 0x1Fu) != 0x05u) return false;
    if (dma) ++nand_stats.dma_write_blocks;
    if (token == SD_MULTI_WRITE_START) ++nand_stats.multi_blocks;
    else ++nand_stats.single_blocks;
    return true;
}

static bool nand_check_program_status(void)
{
    /* The data response doesn't report errors detected during programming. */
    uint8_t r1 = nand_spi_cmd(13, 0);
    uint8_t status = nand_spi_byte(0xFF);
    nand_spi_end();
    if (r1 != 0 || status != 0 || nand_spi_fault) {
        BK_LOGW(TAG, "onboard SD NAND CMD13 write status: 0x%02x%02x\r\n",
                (unsigned)r1, (unsigned)status);
        return false;
    }
    return true;
}

static bool nand_write_sector(LBA_t sector, const uint8_t *data)
{
    ++nand_stats.cmd24;
    uint8_t r1 = nand_spi_cmd(24, nand_address(sector));
    uint8_t response = 0xFF;
    bool ok = r1 == 0 && nand_write_block(SD_DATA_START, data, &response);
    nand_spi_end();
    if (!ok || nand_spi_fault) {
        BK_LOGW(TAG, "onboard SD NAND CMD24 failed (LBA=%lu, R1=0x%02x, response=0x%02x)\r\n",
                (unsigned long)sector, (unsigned)r1, (unsigned)response);
        return false;
    }
    return nand_check_program_status();
}

/* Hint only the exact span of this CMD25, never the remainder of the file.
 * Only an explicit illegal-command response permits continuing without it. */
static bool nand_hint_preerase(UINT count)
{
    uint8_t cmd = 55;
    uint8_t r1 = nand_spi_cmd(cmd, 0);
    nand_spi_end();
    if (!nand_spi_fault && r1 == 0) {
        cmd = 23;
        r1 = nand_spi_cmd(cmd, count);
        nand_spi_end();
        if (!nand_spi_fault && r1 == 0) {
            ++nand_stats.acmd23;
            return true;
        }
    }
    if (!nand_spi_fault && r1 == SD_R1_ILLEGAL) {
        nand_preerase = false;
        BK_LOGW(TAG, "SD NAND CMD%u unsupported; disabling ACMD23\r\n", (unsigned)cmd);
        return true;
    }
    BK_LOGW(TAG, "SD NAND pre-erase CMD%u failed (R1=0x%02x)\r\n", (unsigned)cmd, (unsigned)r1);
    return false;
}

static DRESULT nand_write_batch(LBA_t sector, const uint8_t *data, UINT count)
{
    if (nand_preerase && !nand_hint_preerase(count)) return RES_ERROR;
    ++nand_stats.cmd25;
    uint8_t r1 = nand_spi_cmd(25, nand_address(sector));
    if (r1 != 0) {
        nand_spi_end();
        if (r1 == SD_R1_ILLEGAL && !nand_spi_fault) {
            /* No data sent: safe to switch to single-sector writes. */
            nand_multi_write_unsupported = true;
            BK_LOGW(TAG, "SD NAND does not support CMD25; using CMD24\r\n");
            return RES_PARERR;
        }
        if (r1 == 0xFF || nand_spi_fault) nand_stream_unknown = true;
        BK_LOGW(TAG, "SD NAND CMD25 rejected (LBA=%lu, R1=0x%02x)\r\n",
                (unsigned long)sector, (unsigned)r1);
        return RES_ERROR;
    }

    uint8_t response = 0xFF;
    UINT done = 0;
    while (done < count && !io_expired() &&
           nand_write_block(SD_MULTI_WRITE_START, data + done * SECTOR_SIZE, &response)) {
        ++done;
    }
    /* Try to close even after a deadline or data rejection. Cleanup still
     * has the card busy timeout, independent of the photo deadline. */
    /* A successful last block already waited for ready. On failure, wait
     * independently of the photo deadline before issuing the stop token. */
    bool stopped = !nand_spi_fault && (done == count || nand_program_ready(true));
    bool stop_attempted = stopped;
    if (stopped) {
        (void)nand_spi_byte(SD_MULTI_WRITE_STOP);
        (void)nand_spi_byte(0xFF);
        stopped = nand_program_ready(true);
    }
    nand_spi_end();
    if (!stopped || nand_spi_fault) {
        nand_stream_unknown = true;
        BK_LOGW(TAG, "SD NAND CMD25 unsafe: LBA=%lu blocks=%u/%u response=0x%02x stop_attempted=%u SPI_fault=%u; reboot required\r\n",
                (unsigned long)sector, done, count, (unsigned)response,
                (unsigned)stop_attempted, (unsigned)nand_spi_fault);
        return RES_ERROR;
    }
    if (done != count) {
        BK_LOGW(TAG, "SD NAND CMD25 incomplete (LBA=%lu, blocks=%u/%u, response=0x%02x)\r\n",
                (unsigned long)sector, done, count, (unsigned)response);
        return RES_ERROR; /* never replay a partially completed write */
    }
    return nand_check_program_status() ? RES_OK : RES_ERROR;
}

static bool tf_present(void)
{
    return !bk_gpio_get_input(TF_DET);
}

/* The SDK uses these v2 controller hooks for clearing prefetched data
 * before a new receive. CMD6 runs only during probe, before FatFs mounts. */
extern void bk_sdio_host_reset_sd_state(void);
extern void bk_sdio_host_discard_previous_receive_data_sema(void);

static bool tf_switch_status(uint32_t argument, uint8_t status[64])
{
    const sdio_host_cmd_cfg_t cmd = {
        .cmd_index = 6, .argument = argument, .response = SDIO_HOST_CMD_RSP_SHORT,
        .wait_rsp_timeout = 600000u, .crc_check = true,
    };
    const sdio_host_data_config_t data = {
        .data_timeout = 6000000u, .data_len = 64, .data_block_size = 64,
        .data_dir = SDIO_HOST_DATA_DIR_RD,
    };
    sdio_hw_t *const hw = (sdio_hw_t *)SDIO_LL_REG_BASE(0);
    bk_sdio_host_reset_sd_state();
    bk_sdio_host_discard_previous_receive_data_sema();
    if (bk_sdio_host_config_data(&data) != BK_OK) return false;
    /* The SDK helper arms a multi-block read. CMD6 sends one 64-byte block. */
    hw->sd_data_ctrl.sd_data_mul_blk = 0;
    bool ok = bk_sdio_host_send_command(&cmd) == BK_OK &&
              bk_sdio_host_wait_cmd_response(6) == BK_OK &&
              !(bk_sdio_host_get_cmd_rsp_argument(SDIO_HOST_RSP0) & 0xFDFFE008u) &&
              bk_sdio_host_wait_receive_data() == BK_OK;
    for (unsigned i = 0; ok && i < 64; i += 4) {
        uint32_t word;
        ok = bk_sdio_host_read_fifo(&word) == BK_OK;
        if (ok) {
            for (unsigned j = 0; j < 4; ++j) status[i + j] = (uint8_t)(word >> (8u * j));
        }
    }
    bk_sdio_host_reset_sd_state();
    bk_sdio_host_discard_previous_receive_data_sema();
    return ok;
}

/* BK7258: falling-edge sampling misreads HS write responses as 0x5.
 * Select by negotiated card mode, not by instantaneous host frequency. */
static unsigned tf_sample_edge(void)
{
    sdio_hw_t *hw = (sdio_hw_t *)SDIO_LL_REG_BASE(0);
    return hw->sd_fifo_threshold.samp_sel;
}

static bool tf_select_edge(unsigned edge)
{
    sdio_hw_t *hw = (sdio_hw_t *)SDIO_LL_REG_BASE(0);
    if (tf_sample_edge() != edge) hw->sd_fifo_threshold.samp_sel = edge;
    return tf_sample_edge() == edge;
}

static bool tf_switch_speed(bool high)
{
    uint8_t status[64];
    /* CMD6 group 1: Default Speed (0) or High Speed (1). */
    unsigned function = high ? 1u : 0u;
    unsigned mask = 1u << function;
    if (!tf_present() || !tf_switch_status(0x00FFFFF0u | function, status) ||
        !(status[13] & mask) || (status[17] == 1u && (status[29] & mask))) return false;
    if (!tf_present() || !tf_switch_status(0x80FFFFF0u | function, status) ||
        (status[16] & 0x0Fu) != function) return false;
    /* Supply at least eight clocks at the old rate after the switch status. */
    rtos_delay_milliseconds(1);
    return tf_present() && tf_select_edge(high ? 1u : 0u);
}

static bool tf_read_probe_sector(uint8_t data[SECTOR_SIZE])
{
    if (!tf_present()) return false;
    bk_err_t ret = bk_sd_card_read_blocks(data, 0, 1);
    /* Stop the SDK's CMD18 stream before any mode or clock change. */
    return tf_present() && bk_sd_card_rw_sync() == BK_OK && ret == BK_OK &&
           bk_sd_card_get_card_state() == SD_CARD_TRANSFER;
}

static bool tf_probe_clock(sdio_host_clock_freq_t clock)
{
    if (bk_sd_card_set_clock(clock) != BK_OK) return false;
    for (unsigned i = 0; i < STORAGE_PROBE_READS; ++i) {
        if (!tf_read_probe_sector(probe_readback) ||
            memcmp(probe_reference, probe_readback, SECTOR_SIZE)) return false;
    }
    return true;
}

static bk_err_t tf_bus_init(void)
{
    bk_err_t ret = bk_sd_card_init();
    if (ret != BK_OK) return ret;
    storage_set_drive(GPIO_14, GPIO_19);
    if (tf_select_edge(0)) return BK_OK;
    (void)bk_sd_card_deinit();
    return BK_FAIL;
}

static bk_err_t tf_bus_deinit(void)
{
    /* Leave the powered host ready for the next CMD0/Default Speed init. */
    (void)tf_select_edge(0);
    return bk_sd_card_deinit();
}

static bool tf_reinit(uint32_t sectors)
{
    if (tf_bus_deinit() != BK_OK || !tf_present()) return false;
    if (tf_bus_init() != BK_OK) return false;
    if (!tf_present() || bk_sd_card_get_card_size() != sectors) {
        (void)bk_sd_card_deinit();
        return false;
    }
    return true;
}

static const struct {
    sdio_host_clock_freq_t clock;
    uint32_t hz;
} rates[] = {
    {SDIO_HOST_CLK_40M, 40000000u},
    {SDIO_HOST_CLK_32M, 32000000u},
    {SDIO_HOST_CLK_27M, 320000000u / 12u},
    {SDIO_HOST_CLK_20M, 20000000u},
    {SDIO_HOST_CLK_13M, 13000000u},
};

#if ATOMCAM_TF_EDGE_DIAG
_Static_assert(sizeof(rates) / sizeof(rates[0]) == ATOMCAM_TF_RATES, "TF rate count");
uint32_t atomcam_tf_bench_rate(unsigned index)
{
    if (index >= ATOMCAM_TF_RATES || rates[index].hz > data_clock_hz[DISK_TF]) return 0;
    return rates[index].hz;
}

bool atomcam_tf_bench_set(uint32_t hz)
{
    /* Keep the negotiated card mode and mounted volume; only change host CLK. */
    for (unsigned i = 0; i < ATOMCAM_TF_RATES; ++i) {
        if (hz && atomcam_tf_bench_rate(i) == hz)
            return disk_ioctl(DISK_TF, CTRL_SYNC, NULL) == RES_OK &&
                   bk_sd_card_set_clock(rates[i].clock) == BK_OK;
    }
    return false;
}

unsigned atomcam_tf_bench_edge(void) { return tf_sample_edge(); }
bool atomcam_tf_bench_select(unsigned edge) { return tf_select_edge(edge); }

bool atomcam_tf_bench_probe(uint32_t hz, unsigned edge)
{
    /* Refresh the reference at the original edge: FatFs may have updated
     * sector zero, and NAND initialization also uses these buffers. */
    if (!atomcam_tf_bench_set(13000000u) || !tf_read_probe_sector(probe_reference) ||
        !atomcam_tf_bench_set(hz) || !atomcam_tf_bench_select(edge)) return false;
    for (unsigned i = 0; i < STORAGE_PROBE_READS; ++i) {
        if (!tf_read_probe_sector(probe_readback) ||
            memcmp(probe_reference, probe_readback, SECTOR_SIZE)) return false;
    }
    return atomcam_tf_bench_edge() == edge && disk_status(DISK_TF) == 0;
}

bool atomcam_tf_bench_mode(bool high)
{
    /* Only switch with a closed test file, idle card and safe host clock. */
    if (!atomcam_tf_bench_set(13000000u) || !tf_switch_speed(high)) return false;
    sdio_hw_t *hw = (sdio_hw_t *)SDIO_LL_REG_BASE(0);
    BK_LOGI(TAG, "TF CMD6 confirmed %s at 13 MHz, samp_sel=%u\r\n",
            high ? "HS" : "DS", (unsigned)hw->sd_fifo_threshold.samp_sel);
    return true;
}

bool atomcam_tf_bench_restore(uint32_t hz, bool restore_high, unsigned edge)
{
    if (tf_select_edge(restore_high ? 0u : edge) && (!restore_high || atomcam_tf_bench_mode(true)) &&
        atomcam_tf_bench_set(hz) && atomcam_tf_bench_edge() == edge) return true;
    /* Do not expose a volume whose mode or clock is uncertain. */
    tf_removed = true;
    if (tf_wake) (void)rtos_set_semaphore(&tf_wake);
    return false;
}

#endif /* ATOMCAM_TF_EDGE_DIAG */

static uint32_t init_tf_card(void)
{
    data_clock_hz[DISK_TF] = 0;
    bk_err_t ret = bk_sdio_host_driver_init();
    if (ret == BK_OK) ret = tf_bus_init();
    if (ret != BK_OK) {
        BK_LOGW(TAG, "TF card inserted but SDIO init failed: %d\r\n", (int)ret);
        return 0;
    }

    uint32_t sectors = bk_sd_card_get_card_size();
    if (!sectors || !tf_read_probe_sector(probe_reference)) goto fail;

    bool high_speed_available = true;
    for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); ++i) {
        uint32_t hz = rates[i].hz;
        if (hz > 13000000u && hz > ATOMCAM_TF_MAX_MHZ * 1000000u) continue;
        bool high = hz > 25000000u;
        if (high) {
            if (!high_speed_available) continue;
            if (!tf_switch_speed(true)) {
                BK_LOGW(TAG, "TF CMD6 failed; skipping High Speed rates\r\n");
                high_speed_available = false;
                if (!tf_reinit(sectors)) return 0;
                continue;
            }
        }
        BK_LOGI(TAG, "TF probing %lu Hz\r\n", (unsigned long)hz);
        if (tf_probe_clock(rates[i].clock) && tf_sample_edge() == (unsigned)high) {
            data_clock_hz[DISK_TF] = hz;
            BK_LOGI(TAG, "TF card detected (SDIO 4-bit, %s, %lu Hz, samp_sel=%u, %lu sectors, %lu MiB)\r\n",
                    high ? "HS" : "DS", (unsigned long)hz, tf_sample_edge(),
                    (unsigned long)sectors, (unsigned long)(sectors / 2048u));
            return sectors;
        }
        BK_LOGW(TAG, "TF %lu Hz read test failed\r\n", (unsigned long)hz);
        if (hz == 13000000u) break;
        /* CMD0 restores default speed; renegotiate CMD6 for the next fast rate. */
        if (!tf_reinit(sectors)) return 0;
    }

fail:
    BK_LOGW(TAG, "TF card capacity or SDIO read test failed\r\n");
    (void)tf_bus_deinit();
    return 0;
}

DSTATUS disk_status(BYTE drive)
{
    if (drive >= FF_VOLUMES) return STA_NOINIT;
    if (drive == DISK_TF) {
        if (tf_removed) return STA_NOINIT | STA_NODISK;
        if (!sector_counts[drive]) return STA_NOINIT | STA_NODISK;
        if (__atomic_load_n(&tf_irq_pending, __ATOMIC_ACQUIRE) || !tf_present()) {
            /* Do not let a new card inherit the previous card's filesystem. */
            tf_removed = true;
            (void)rtos_set_semaphore(&tf_wake);
            return STA_NOINIT | STA_NODISK;
        }
    }
    if (!sector_counts[drive] || (drive == DISK_NAND && nand_stream_unknown)) return STA_NOINIT;
    return drive == DISK_NAND && nand_write_protected ? STA_PROTECT : 0;
}

DSTATUS disk_initialize(BYTE drive)
{
    if (drive == DISK_NAND && !sector_counts[drive]) sector_counts[drive] = init_onboard_nand(false);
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
    while (count) {
        if (io_expired()) return RES_ERROR;
        UINT chunk = 1;
        if (count > 1 && !nand_multi_read_unsupported) {
            chunk = count > NAND_READ_BATCH ? NAND_READ_BATCH : count;
            ret = nand_read_batch(sector, data, chunk);
            if (ret == RES_PARERR && nand_multi_read_unsupported) continue;
            if (ret != RES_OK) return ret;
        } else {
            ++nand_stats.cmd17;
            if (!nand_read_data(17, nand_address(sector), data, SECTOR_SIZE)) return RES_ERROR;
        }
        sector += chunk;
        data += chunk * SECTOR_SIZE;
        count -= chunk;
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
    while (count) {
        if (io_expired()) return RES_ERROR;
        UINT chunk = 1;
        if (count > 1 && !nand_multi_write_unsupported) {
            chunk = count > NAND_WRITE_BATCH ? NAND_WRITE_BATCH : count;
            ret = nand_write_batch(sector, data, chunk);
            if (ret == RES_PARERR && nand_multi_write_unsupported) continue;
            if (ret != RES_OK) return ret;
        } else if (!nand_write_sector(sector, data)) {
            return RES_ERROR;
        }
        sector += chunk;
        data += chunk * SECTOR_SIZE;
        count -= chunk;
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
        bool ready = nand_spi_wait_ready(false);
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
        BK_LOGI(TAG, "%s mounted (FatFs) cluster=%u bytes\r\n", path,
                (unsigned)volumes[drive].csize * SECTOR_SIZE);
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
    if (!__atomic_compare_exchange_n(&tf_format_token, &token, queued, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return false;
    (void)rtos_set_semaphore(&tf_wake);
    return true;
}

static void tf_format_publish(atomcam_tf_format_state_t state, bool new_offer)
{
    uint32_t epoch = atomcam_tf_format_snapshot() & ~7u;
    if (new_offer) epoch += 8u;
    __atomic_store_n(&tf_format_token, epoch | (uint32_t)state, __ATOMIC_RELEASE);
}

static bool tf_stop(void)
{
    data_clock_hz[DISK_TF] = 0;
    if (!sector_counts[DISK_TF]) return true;
    sector_counts[DISK_TF] = 0;
    bk_err_t err = tf_bus_deinit();
    if (err != BK_OK) BK_LOGW(TAG, "TF SDIO deinit failed: %d\r\n", (int)err);
    return err == BK_OK;
}

static bool tf_unmount(void)
{
    tf_format_publish(ATOMCAM_TF_FORMAT_IDLE, false);
    if (!sector_counts[DISK_TF]) return true;
    /* The media may already be gone. Invalidate handles without syncing files. */
    (void)f_mount(NULL, ATOMCAM_STORAGE_EXTERNAL, 0);
    BK_LOGI(TAG, "1: unmounted (FatFs)\r\n");
    return tf_stop();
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

bool atomcam_storage_acquire_timeout(uint32_t timeout_ms)
{
    return storage_mutex && rtos_lock_mutex_timeout(&storage_mutex, timeout_ms) == BK_OK;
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

void atomcam_storage_log_status(void)
{
    /* Preserve the removal latch; this is a snapshot, not a mount attempt. */
    BK_LOGW(TAG, "Photo disks: NAND fs=%u sectors=%lu stream_unknown=%u wp=%u SPI_fault=%u\r\n",
            (unsigned)volumes[DISK_NAND].fs_type, (unsigned long)sector_counts[DISK_NAND],
            (unsigned)nand_stream_unknown, (unsigned)nand_write_protected, (unsigned)nand_spi_fault);
    BK_LOGW(TAG, "Photo disks: TF fs=%u sectors=%lu detect=%u present=%u removed=%u mount_id=%u\r\n",
            (unsigned)volumes[DISK_TF].fs_type, (unsigned long)sector_counts[DISK_TF],
            (unsigned)tf_detect_ready, (unsigned)(tf_detect_ready && tf_present()),
            (unsigned)tf_removed, (unsigned)volumes[DISK_TF].id);
}

bool atomcam_storage_sleep_begin(void)
{
    if (!atomcam_storage_try_acquire()) return false;
    /* Also sync an initialized but unmounted card (e.g. format offered). */
    if (disk_ioctl(DISK_NAND, CTRL_SYNC, NULL) != RES_OK ||
        (sector_counts[DISK_TF] && tf_present() && disk_ioctl(DISK_TF, CTRL_SYNC, NULL) != RES_OK)) {
        atomcam_storage_release();
        return false;
    }
    return true; /* Exclude the hotplug task through deep sleep. */
}

bool atomcam_storage_sleep_commit(void)
{
    if (tf_detect_ready) (void)bk_gpio_disable_interrupt(TF_DET);
    if (!tf_unmount() || f_mount(NULL, ATOMCAM_STORAGE_INTERNAL, 0) != FR_OK) return false;
    /* Both media are SD devices on an unswitched rail. Stop clocks with
     * U5 deselected; NOR deep-power-down opcodes are not SD commands. */
    return bk_spi_deinit(NAND_SPI) == BK_OK &&
           setup_gpio(NAND_CS, true, true) == BK_OK &&
           setup_gpio(GPIO_2, true, false) == BK_OK &&
           setup_gpio(GPIO_14, true, false) == BK_OK;
}

unsigned atomcam_storage_usb_begin(void)
{
    if (!atomcam_storage_acquire()) return 0;
    if (atomcam_storage_volume(DISK_NAND, NULL) != ATOMCAM_VOLUME_MOUNTED ||
        disk_ioctl(DISK_NAND, CTRL_SYNC, NULL) != RES_OK) {
        atomcam_storage_release();
        return 0;
    }
    bool tf = atomcam_storage_volume(DISK_TF, NULL) == ATOMCAM_VOLUME_MOUNTED &&
              disk_ioctl(DISK_TF, CTRL_SYNC, NULL) == RES_OK;
    if (tf) (void)f_mount(NULL, ATOMCAM_STORAGE_EXTERNAL, 0);
    (void)f_mount(NULL, ATOMCAM_STORAGE_INTERNAL, 0);
    /* Keep the physical devices alive; hotplug processing waits for release. */
    return tf ? 2 : 1;
}

atomcam_storage_boot_result_t atomcam_storage_usb_end(unsigned luns)
{
    atomcam_storage_boot_result_t result = {.internal_clock_hz = data_clock_hz[DISK_NAND]};
    result.internal_mounted = disk_ioctl(DISK_NAND, CTRL_SYNC, NULL) == RES_OK &&
                              mount_volume(DISK_NAND, ATOMCAM_STORAGE_INTERNAL) == FR_OK;
    if (luns == 2) {
        if (disk_ioctl(DISK_TF, CTRL_SYNC, NULL) != RES_OK)
            BK_LOGW(TAG, "USB TF sync failed or card removed\r\n");
        tf_unmount();
        /* A swap during export must be debounced by the monitor before probing. */
        if (!tf_present()) result.tf = ATOMCAM_TF_NOT_INSERTED;
        else if (tf_removed || __atomic_load_n(&tf_irq_pending, __ATOMIC_ACQUIRE))
            result.tf = ATOMCAM_TF_DETECT_UNSTABLE;
        else result.tf = tf_mount();
    } else if (atomcam_storage_volume(DISK_TF, NULL) == ATOMCAM_VOLUME_MOUNTED) {
        result.tf = ATOMCAM_TF_MOUNTED;
    } else {
        result.tf = tf_detect_ready && tf_present() ? ATOMCAM_TF_MOUNT_FAILED : ATOMCAM_TF_NOT_INSERTED;
    }
    result.tf_clock_hz = data_clock_hz[DISK_TF];
    atomcam_storage_release();
    return result;
}

/* BK7258 has one interrupt polarity per pin. Mask the active level until
 * the worker can arm the opposite level; a bounce back cannot get lost. */
static void tf_detect_isr(gpio_id_t pin)
{
    (void)bk_gpio_disable_interrupt(pin);
    __atomic_store_n(&tf_irq_pending, true, __ATOMIC_RELEASE);
    (void)rtos_set_semaphore(&tf_wake);
}

static bool tf_arm(bool inserted)
{
    gpio_int_type_t type = inserted ? GPIO_INT_TYPE_HIGH_LEVEL : GPIO_INT_TYPE_LOW_LEVEL;
    return bk_gpio_disable_interrupt(TF_DET) == BK_OK &&
           bk_gpio_set_interrupt_type(TF_DET, type) == BK_OK &&
           bk_gpio_clear_interrupt(TF_DET) == BK_OK &&
           bk_gpio_enable_interrupt(TF_DET) == BK_OK;
}

static void tf_monitor(void *arg)
{
    (void)arg;
    bool present = tf_boot_status == ATOMCAM_TF_MOUNTED || tf_boot_status == ATOMCAM_TF_MOUNT_FAILED ||
                   tf_boot_status == ATOMCAM_TF_NEEDS_FORMAT;
    bool known = present || tf_boot_status == ATOMCAM_TF_NOT_INSERTED;
    bool candidate = present;
    bool irq = true;
    bool first = true;
    bool debounce = true;
    for (;;) {
        /* USB may hold the lock for the entire export. Recheck the pin and
         * latched removal after acquiring it, not before waiting for it. */
        if (!atomcam_storage_acquire()) break;
        bool changed = __atomic_exchange_n(&tf_irq_pending, false, __ATOMIC_ACQ_REL);
        bool sample = tf_present();
        if (changed || sample != candidate || first) {
            if ((present || sector_counts[DISK_TF]) && (changed || !sample)) tf_removed = true;
            candidate = sample;
            debounce = true;
            if (first) irq = bk_gpio_register_isr(TF_DET, tf_detect_isr) == BK_OK;
            if (!irq || !tf_arm(candidate)) {
                if (first || irq) BK_LOGW(TAG, "TF interrupt unavailable; using polling\r\n");
                irq = false;
            }
            first = false;
        } else if (!debounce) {
            if (!known || candidate != present || tf_removed) {
                if (tf_removed || !candidate) tf_unmount();
                tf_removed = false;
                if (candidate) tf_mount();
                present = candidate;
                known = true;
            } else if (present && atomcam_tf_format_state(atomcam_tf_format_snapshot()) == ATOMCAM_TF_FORMAT_QUEUED) {
                tf_format_confirmed();
            }
        }
        atomcam_storage_release();
        uint32_t wait = debounce || !irq ? TF_DEBOUNCE_MS : BEKEN_WAIT_FOREVER;
        debounce = rtos_get_semaphore(&tf_wake, wait) == BK_OK;
    }
}

static atomcam_tf_boot_status_t tf_probe_at_boot(void)
{
    bool present = tf_present();
    uint32_t started = rtos_get_time();
    do {
        rtos_delay_milliseconds(TF_BOOT_SAMPLE_MS);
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

/* Boot screen only. Failed mount_volume calls unregister the FATFS object.
 * Never reset a mounted filesystem or a card with an uncertain write. */
static bool mount_internal_boot(bool retry_only, uint32_t *clock_hz)
{
    *clock_hz = 0;
    if (!atomcam_storage_acquire()) return false;
    FRESULT ret = FR_NOT_READY;
    if (volumes[DISK_NAND].fs_type) {
        if (atomcam_storage_volume(DISK_NAND, NULL) == ATOMCAM_VOLUME_MOUNTED) ret = FR_OK;
    } else if (!nand_stream_unknown) {
        for (unsigned attempt = 0; attempt < (retry_only ? 1u : 3u); ++attempt) {
            bool safe = retry_only || attempt != 0;
            if (attempt) rtos_delay_milliseconds(100u * attempt);
            /* Force fresh identification even if the last failure happened
             * after CMD58, e.g. during filesystem reads at the data clock. */
            sector_counts[DISK_NAND] = init_onboard_nand(safe);
            ret = sector_counts[DISK_NAND] ? mount_volume(DISK_NAND, ATOMCAM_STORAGE_INTERNAL) : FR_NOT_READY;
            BK_LOGI(TAG, "SD NAND boot attempt=%u clock=%s FatFs=%d\r\n",
                    attempt + 1, safe ? "XTAL" : "auto", (int)ret);
            if (ret == FR_OK || (ret != FR_NOT_READY && ret != FR_DISK_ERR)) break;
        }
    }
    if (ret == FR_OK) *clock_hz = data_clock_hz[DISK_NAND];
    atomcam_storage_release();
    return ret == FR_OK;
}

bool atomcam_storage_retry_internal(uint32_t *clock_hz)
{
    return clock_hz && mount_internal_boot(true, clock_hz);
}

atomcam_storage_boot_result_t atomcam_storage_boot(void)
{
    atomcam_storage_boot_result_t result = {.tf = ATOMCAM_TF_UNAVAILABLE};
    bk_err_t ret = rtos_init_mutex(&storage_mutex);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "storage mutex init failed: %d\r\n", (int)ret);
        return result;
    }
    result.internal_mounted = mount_internal_boot(false, &result.internal_clock_hz);
    ret = setup_gpio(TF_DET, false, false);
    if (ret != BK_OK) {
        BK_LOGW(TAG, "TF detect GPIO8 setup failed: %d\r\n", (int)ret);
        return result;
    }
    if (rtos_init_semaphore(&tf_wake, 1) != BK_OK) {
        BK_LOGW(TAG, "TF wake semaphore init failed\r\n");
        return result;
    }
    if (!atomcam_storage_acquire()) return result;
    tf_detect_ready = true;
    tf_boot_status = tf_probe_at_boot();
    uint32_t tf_clock_hz = data_clock_hz[DISK_TF];
    atomcam_storage_release();

    ret = rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "atomcam_tf",
                             tf_monitor, 6144, NULL);
    if (ret == BK_OK) {
        result.tf = tf_boot_status;
        result.tf_clock_hz = tf_clock_hz;
    } else {
        BK_LOGW(TAG, "TF detect task creation failed: %d\r\n", (int)ret);
        if (atomcam_storage_acquire()) {
            tf_unmount();
            atomcam_storage_release();
        }
    }
    return result;
}
