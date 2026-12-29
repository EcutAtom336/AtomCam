#include <string.h>
#include "app_font.h"
#include "font_bench.h"
#include <components/system.h>
#include <components/avdk_utils/avdk_error.h>
#include <os/mem.h>
#include <os/os.h>
#include <frame_buffer.h>
#if CONFIG_CACHE_ENABLE
#include "cache.h"
#endif
#include <lvgl.h>

#include <driver/gpio.h>
#include <driver/pwr_clk.h>
#include "app.h"
#include "bsp_system.h"
#include "bsp_camera.h"
#include "photo_job.h"
#include "status_bar.h"
#include "atomcam_build_id.h"
#include "bsp_storage.h"
#include "atomcam_gc2145.h"
#include "keypad.h"
#include "main_ui.h"
#include "home_idle.h"
#include "usb_storage.h"
#include "usb_bench.h"
#include "usb_control.h"
#include "update.h"
#include "lcd_display.h"
#include "storage.h"
#include "storage_bench.h"

#define BOOT_PROMPT "F2: HS Bench   快门进入主页"
#define BOOT_TOOLS "F1: Font  F3: NAND  F4: TF  F5: USB"
#include "ui_port.h"
#include "ui_dma2d.h"

#define TAG "AtomCam UI"
#define LCD_BUFFER_COUNT 2
#define UI_POLL_MS 10

static bk_display_ctlr_handle_t lcd;
static bool sleep_requested, reboot_requested;

void bsp_system_request_reboot(void)
{
    reboot_requested = true;
}

void bsp_system_request_sleep(void)
{
    sleep_requested = true;
}

static bool configure_sleep_pins(void)
{
    /* CP applies these four levels when it parks the other GPIOs. RESETB
     * and the backlight gate have board pull-downs; PWDN needs active high. */
    const gpio_config_t high = {.io_mode = GPIO_OUTPUT_ENABLE, .pull_mode = GPIO_PULL_UP_EN};
    const gpio_config_t low = {.io_mode = GPIO_OUTPUT_ENABLE, .pull_mode = GPIO_PULL_DOWN_EN};
    /* The wake pin itself is in the CP GPIO_STATIC_WAKEUP_SOURCE_MAP. */
    return bk_gpio_register_lowpower_keep_status(GPIO_54, &high) == BK_OK &&
           bk_gpio_register_lowpower_keep_status(GPIO_3, &high) == BK_OK &&
           bk_gpio_register_lowpower_keep_status(GPIO_2, &low) == BK_OK &&
           bk_gpio_register_lowpower_keep_status(GPIO_14, &low) == BK_OK;
}

static void shutdown_device(bool reboot)
{
    sleep_requested = reboot_requested = false;
    if (!reboot && usb_control_connected()) {
        status_bar_set_title("USB：不休眠");
        return;
    }
    atomcam_photo_drain();
    if (!reboot && !configure_sleep_pins()) {
        status_bar_set_title("休眠失败：GPIO");
        return;
    }
    if (!atomcam_storage_sleep_begin()) {
        status_bar_set_title("请检查存储设备");
        return;
    }
    if (!usb_control_sleep_close()) {
        atomcam_storage_release();
        status_bar_set_title("USB 忙，稍后重试");
        return;
    }

    /* No further LVGL or filesystem calls after teardown. Wake is a reset. */
    bsp_camera_deinit();
    if (reboot) {
        bk_reboot();
        for (;;) rtos_delay_milliseconds(1000);
    }
    if (atomcam_storage_sleep_commit() && bk_display_close(lcd) == AVDK_ERR_OK &&
        bk_display_delete(lcd) == AVDK_ERR_OK) {
        BK_LOGI(TAG, "Deep sleep, wake on shutter GPIO51\r\n");
        if (bk_pm_ap_sleep_mode_set(PM_MODE_DEEP_SLEEP) == BK_OK)
            rtos_delay_milliseconds(5000); /* Mailbox ACK precedes actual sleep. */
    }
    BK_LOGE(TAG, "Deep sleep failed after shutdown; rebooting\r\n");
    bk_reboot();
    for (;;) rtos_delay_milliseconds(1000);
}

static uint8_t *draw_pixels;
static uint32_t frame_bytes;
static bool frame_dirty;
static struct {
    frame_buffer_t *frame;
    beken_semaphore_t available;
} slots[LCD_BUFFER_COUNT];

/* The MCU controller retains the current frame until its replacement is
 * displayed. Its release callback can run in the LCD interrupt. */
static bk_err_t release_frame(void *frame)
{
    atomcam_lcd_replacement_done();
    for (unsigned i = 0; i < LCD_BUFFER_COUNT; ++i) {
        if (slots[i].frame == frame) {
            return rtos_set_semaphore(&slots[i].available);
        }
    }
    return BK_FAIL;
}

static void lvgl_flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    LV_UNUSED(area);
    LV_UNUSED(pixels);
    if (lv_display_flush_is_last(display)) {
        frame_dirty = true;
    }
    /* LVGL owns its own draw buffer; LCD DMA never reads it. */
    lv_display_flush_ready(display);
}

/* Reproduce MADCTL=0xA0 (MY|MV) in RAM: landscape (x,y) becomes
 * native (y,319-x). Tile the transpose for locality on both PSRAM buffers. */
static void copy_native(uint16_t *dst, const uint16_t *src)
{
    enum { W = 320, H = 240, TILE = 16 };
    for (unsigned y = 0; y < H; y += TILE) {
        for (unsigned x = 0; x < W; x += TILE) {
            for (unsigned i = 0; i < TILE; ++i) {
                uint16_t *row = dst + (W - 1 - x - i) * H + y;
                for (unsigned j = 0; j < TILE; ++j)
                    row[j] = src[(y + j) * W + x + i];
            }
        }
    }
}

static void present_frame(void)
{
    if (!frame_dirty) return;

    for (unsigned i = 0; i < LCD_BUFFER_COUNT; ++i) {
        if (rtos_get_semaphore(&slots[i].available, BEKEN_NO_WAIT) != BK_OK) continue;
        frame_buffer_t *frame = slots[i].frame;
        copy_native((uint16_t *)frame->frame, (const uint16_t *)draw_pixels);
#if CONFIG_CACHE_ENABLE
        flush_dcache(frame->frame, frame_bytes);
#endif
        bk_err_t ret = bk_display_flush(lcd, frame, release_frame);
        if (ret == AVDK_ERR_OK) {
            frame_dirty = false;
        } else {
            rtos_set_semaphore(&slots[i].available);
            BK_LOGE(TAG, "LCD frame submit failed: %d\r\n", ret);
        }
        return;
    }
    /* Both frames are in use: keep only the latest update and retry. */
}

static void ota_progress(void *ctx, unsigned percent)
{
    lv_obj_t *prompt = ctx;
    if (percent == 100) lv_label_set_text(prompt, "100% 正在重启，请勿断电");
    else lv_label_set_text_fmt(prompt, "OTA %u%% 请勿断电", percent);
    lv_refr_now(lv_obj_get_display(prompt));
    present_frame();
}

static lv_obj_t *boot_label(lv_obj_t *screen, const char *text, int32_t y)
{
    lv_obj_t *label = lv_label_create(screen);
    lv_obj_set_pos(label, 16, y);
    lv_obj_set_style_text_color(label, lv_color_hex(0xffffff), 0);
    lv_label_set_text(label, text);
    return label;
}

static void boot_result(lv_obj_t *label, const char *device, const char *result, bool ok)
{
    lv_label_set_text_fmt(label, "%s: %s", device, result);
    lv_obj_set_style_text_color(label, lv_color_hex(ok ? 0x8ce99a : 0xffd580), 0);
}

static void boot_storage_result(lv_obj_t *label, const char *device, const char *result,
                                bool ok, uint32_t clock_hz)
{
    if (!clock_hz) {
        boot_result(label, device, result, ok);
        return;
    }
    if (clock_hz < 1000000u) {
        lv_label_set_text_fmt(label, "%s: %s (%lu kHz)", device, result,
                              (unsigned long)((clock_hz + 500u) / 1000u));
    } else {
        unsigned long tenths = (clock_hz + 50000u) / 100000u;
        if (tenths % 10u) {
            lv_label_set_text_fmt(label, "%s: %s (%lu.%lu MHz)", device, result,
                                  tenths / 10u, tenths % 10u);
        } else {
            lv_label_set_text_fmt(label, "%s: %s (%lu MHz)", device, result, tenths / 10u);
        }
    }
    lv_obj_set_style_text_color(label, lv_color_hex(ok ? 0x8ce99a : 0xffd580), 0);
}

static const char *tf_result_text(atomcam_tf_boot_status_t status)
{
    switch (status) {
    case ATOMCAM_TF_NOT_INSERTED:     return "未插入";
    case ATOMCAM_TF_MOUNTED:          return "已挂载";
    case ATOMCAM_TF_MOUNT_FAILED:     return "挂载失败";
    case ATOMCAM_TF_NEEDS_FORMAT:     return "需要格式化";
    case ATOMCAM_TF_DETECT_UNSTABLE:  return "检测不稳定";
    default:                        return "不可用";
    }
}

static void boot_key_event(lv_event_t *event)
{
    uint32_t key = lv_event_get_key(event);
    if (frame_dirty || (key != ATOMCAM_LV_KEY_SHUTTER && key != LV_KEY_RIGHT && key != LV_KEY_LEFT &&
                        key != LV_KEY_UP && key != LV_KEY_DOWN && key != LV_KEY_ENTER)) return;
    uint32_t *pending = lv_event_get_user_data(event);
    *pending = key;
    /* The press that dismisses diagnostics must not also act on Home. */
    lv_indev_wait_release(lv_indev_active());
}

static void ui_task(beken_thread_arg_t arg)
{
    LV_UNUSED(arg);
    uint16_t width, height;
    if (atomcam_lcd_open(&lcd, &width, &height) != BK_OK) goto exit;

    frame_bytes = (uint32_t)width * height * sizeof(uint16_t);
    draw_pixels = psram_zalloc(frame_bytes);
    if (draw_pixels == NULL) goto fail_lcd;

    for (unsigned i = 0; i < LCD_BUFFER_COUNT; ++i) {
        slots[i].frame = frame_buffer_display_malloc(frame_bytes);
        if (slots[i].frame == NULL) goto fail_lcd;
        slots[i].frame->width = height;
        slots[i].frame->height = width;
        slots[i].frame->fmt = ATOMCAM_LCD_FRAME_FORMAT;
        if (rtos_init_semaphore_ex(&slots[i].available, 1, 1) != BK_OK) goto fail_lcd;
    }

    lv_init();
    lv_tick_set_cb(rtos_get_time);
    lv_display_t *display = lv_display_create(width, height);
    if (display == NULL) goto fail_lcd;
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, draw_pixels, NULL, frame_bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
    atomcam_ui_dma2d_init(draw_pixels, width, height);
    lv_display_set_flush_cb(display, lvgl_flush);

    lv_obj_t *boot = lv_display_get_screen_active(display);
    lv_obj_set_style_text_font(boot, APP_FONT_SMALL, 0);
    lv_obj_remove_flag(boot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(boot, lv_color_hex(0x1a1a1a), 0);
    boot_label(boot, "AtomCam | 硬件检测", 16);
    lv_obj_t *font_credit = boot_label(boot, "Font: Xiaomi MiSans", 16);
    lv_obj_set_style_text_color(font_credit, lv_color_hex(0xaab4c0), 0);
    lv_obj_align(font_credit, LV_ALIGN_TOP_RIGHT, -16, 16);
    boot_result(boot_label(boot, "", 48), "LCD", "OK", true);
    lv_obj_t *camera = boot_label(boot, "GC2145: 检测中...", 72);
    lv_obj_t *nand = boot_label(boot, "SD NAND: 检测中...", 96);
    lv_obj_t *tf = boot_label(boot, "TF 卡: 检测中...", 120);
    lv_obj_t *keys = boot_label(boot, "按键: 检测中...", 144);
    lv_obj_t *prompt = boot_label(boot, "正在检测硬件...", 190);
    lv_obj_t *build = boot_label(boot, ATOMCAM_BUILD_ID, 0);
    lv_obj_set_style_text_color(build, lv_color_hex(0xaab4c0), 0);
    lv_obj_align(build, LV_ALIGN_BOTTOM_MID, 0, -5);
    BK_LOGI(TAG, "Build: %s\r\n", ATOMCAM_BUILD_ID);
    lv_refr_now(display);
    present_frame();

    bool camera_ok = atomcam_gc2145_boot() == BK_OK;
    atomcam_gc2145_shutdown(); /* The viewfinder worker powers it back up on demand. */
    boot_result(camera, "GC2145", camera_ok ? "OK" : "初始化失败", camera_ok);
    lv_refr_now(display);
    present_frame();
    atomcam_storage_boot_result_t storage = atomcam_storage_boot();
    boot_storage_result(nand, "SD NAND", storage.internal_mounted ? "已挂载" : "挂载失败",
                        storage.internal_mounted, storage.internal_clock_hz);
    boot_storage_result(tf, "TF 卡", tf_result_text(storage.tf), storage.tf == ATOMCAM_TF_MOUNTED,
                        storage.tf_clock_hz);

    bool app_ready = bsp_storage_init() == 0;
    uint32_t pending = 0;
    unsigned usb_luns = 0;
    enum { BENCH_OFF, BENCH_ACTIVE, BENCH_RETRY } usb_test = BENCH_OFF;
    int bench_drive = -1, bench_pass = 0;
    home_idle_t idle = {0};
    bool dark = false;
    lv_indev_t *keypad = atomcam_keypad_create();
    lv_group_t *boot_group = keypad ? lv_group_create() : NULL;
    lv_obj_t *usb_hint = boot_label(boot, app_ready && boot_group ? BOOT_TOOLS : "", 166);
    boot_result(keys, "按键", boot_group ? "就绪" : "不可用", boot_group != NULL);
    if (boot_group) {
        lv_obj_remove_flag(boot, LV_OBJ_FLAG_SCROLL_WITH_ARROW);
        lv_obj_add_event_cb(boot, boot_key_event, LV_EVENT_KEY, &pending);
        lv_group_add_obj(boot_group, boot);
        lv_indev_set_group(keypad, boot_group);
        lv_label_set_text(prompt, app_ready ? BOOT_PROMPT : "按快门重试 SD NAND");
    } else {
        if (keypad) lv_indev_delete(keypad);
        keypad = NULL;
        lv_label_set_text(prompt, "快门不可用，无法继续");
        BK_LOGW(TAG, "Boot confirmation requires keypad input\r\n");
    }
    lv_refr_now(display);
    present_frame();
    BK_LOGI(TAG, "Hardware checks complete\r\n");
    usb_session_t session = usb_control_boot();
    if (!app_ready) session.mode = USB_LOCAL;
    if (session.mode == USB_LOCAL) {
        usb_control_open();
        if (app_ready && boot_group && bk_pm_deep_sleep_wakeup_source_get() == PM_WAKEUP_SOURCE_INT_GPIO)
            pending = ATOMCAM_LV_KEY_SHUTTER;
    }

    for (;;) {
        uint32_t delay = lv_timer_handler();
        bool boot_input = pending != 0;
        uint32_t key = dark ? 0 : pending; /* First press only restores the backlight. */
        pending = 0;
        bool remote = session.mode != USB_LOCAL;
        if (remote && !usb_luns) key = LV_KEY_RIGHT;
        if (!usb_luns && !remote && usb_test == BENCH_OFF) usb_control_poll(app_ready && bench_drive < 0 && !bench_pass);
        bool handoff = usb_luns && atomcam_usb_return_to_hid();
        bool ejected = handoff || (remote && usb_luns && atomcam_usb_ejected());
        if (usb_test == BENCH_ACTIVE) {
            usb_bench_sample_t sample;
            if (key == LV_KEY_LEFT) {
                if (usb_bench_close()) {
                    usb_test = BENCH_OFF;
                    lv_label_set_text(usb_hint, BOOT_TOOLS);
                    lv_label_set_text(prompt, usb_control_open() ? BOOT_PROMPT : "HID failed - reboot");
                } else {
                    lv_label_set_text(prompt, "USB busy - F2: retry");
                }
            } else if (usb_bench_sample(rtos_get_time(), &sample)) {
                lv_label_set_text_fmt(usb_hint, "%s  IN %u.%u  OUT %u.%u MiB/s", sample.link,
                                      sample.in_tenths / 10, sample.in_tenths % 10,
                                      sample.out_tenths / 10, sample.out_tenths % 10);
            }
        } else if (usb_test == BENCH_RETRY || (!usb_luns && !remote && app_ready &&
                   bench_drive < 0 && !bench_pass && key == LV_KEY_LEFT)) {
            if (key == LV_KEY_LEFT && (usb_test == BENCH_RETRY ||
                (usb_control_open() && usb_control_sleep_close()))) {
                if (usb_bench_open()) {
                    usb_test = BENCH_ACTIVE;
                    lv_label_set_text(usb_hint, "USB HS Bench");
                    lv_label_set_text(prompt, "PC: hs_bench.py   F2: Exit");
                } else {
                    usb_test = BENCH_RETRY;
                    lv_label_set_text(usb_hint, "HS Bench failed");
                    lv_label_set_text(prompt, "F2: retry / reboot");
                }
            }
        } else if (bench_pass) {
            if (key == LV_KEY_LEFT) storage_bench_cancel();
            int current = storage_bench_status();
            if (current != bench_pass) {
                if (current > 0) {
                    lv_label_set_text_fmt(usb_hint, "%s 读写测试 %d/%d", bench_drive ? "TF" : "NAND",
                                          current, bench_drive ? ATOMCAM_TF_PASSES : BENCH_PASSES);
                    bench_pass = current;
                } else {
                    lv_label_set_text(usb_hint, BOOT_TOOLS);
                    lv_label_set_text(prompt, current == BENCH_DONE ? "完成，查看串口，快门返回主页" :
                        current == BENCH_CANCELLED ? "已取消，快门返回主页" : "失败，查看串口，快门返回主页");
                    bench_drive = -1;
                    bench_pass = 0;
                }
            }
        } else if (bench_drive >= 0) {
            if (key == LV_KEY_LEFT) {
                bench_drive = -1;
                lv_label_set_text(usb_hint, BOOT_TOOLS);
                lv_label_set_text(prompt, BOOT_PROMPT);
            } else if (key == ATOMCAM_LV_KEY_SHUTTER) {
                storage_bench_start((unsigned)bench_drive);
                bench_pass = (bench_drive ? ATOMCAM_TF_PASSES : BENCH_PASSES) + 1; /* Force first status refresh, even on start failure. */
                lv_label_set_text(usb_hint, "正在启动读写测试...");
                lv_label_set_text(prompt, "F2: 停止，请勿拔卡");
            }
        } else if (!usb_luns && !remote && app_ready && key == LV_KEY_ENTER) {
            lv_label_set_text(prompt, "Font benchmark...");
            lv_refr_now(display);
            present_frame();
            bool ok = font_bench_run();
            lv_label_set_text(prompt, ok ? "Font OK - UART / 快门进入主页" : "Font incomplete - UART / 快门进入主页");
        } else if (!usb_luns && app_ready && (key == LV_KEY_UP || key == LV_KEY_DOWN)) {
            bench_drive = key == LV_KEY_DOWN;
            lv_label_set_text_fmt(usb_hint, "向 %s 写入 %d MiB？", bench_drive ? "TF 卡" : "SD NAND",
                                  4 * (bench_drive ? ATOMCAM_TF_PASSES : BENCH_PASSES));
            lv_label_set_text(prompt, "快门: 开始   F2: 取消");
        } else if (usb_luns && (key == LV_KEY_LEFT || ejected)) {
            if (atomcam_usb_stop()) {
                storage = atomcam_storage_usb_end(usb_luns);
                usb_luns = 0;
                app_ready = storage.internal_mounted && bsp_storage_init() == 0;
                boot_storage_result(nand, "SD NAND", app_ready ? "已挂载" : "挂载失败",
                                    app_ready, storage.internal_clock_hz);
                boot_storage_result(tf, "TF 卡", tf_result_text(storage.tf),
                                    storage.tf == ATOMCAM_TF_MOUNTED, storage.tf_clock_hz);
                lv_label_set_text(usb_hint, app_ready ? BOOT_TOOLS : "");
                lv_label_set_text(prompt, app_ready ? BOOT_PROMPT : "按快门重试 SD NAND");
                BK_LOGI(TAG, "USB storage stopped\r\n");
                char target[UPDATE_ID_SIZE];
                bool scan = !handoff && (!remote || (session.mode == USB_REMOTE_OTA && ejected));
                update_status_t status = app_ready && scan ? update_find(target) : UPDATE_NONE;
                if (remote && scan && (status != UPDATE_READY || strcmp(session.target, target))) {
                    BK_LOGW(TAG, "Remote OTA missing or mismatched target %s\r\n", session.target);
                    status = UPDATE_ERROR;
                }
                session.mode = USB_LOCAL;
                if (status == UPDATE_READY) {
                    lv_label_set_text_fmt(usb_hint, "To: %s", target);
                    lv_label_set_text(prompt, "正在检查更新，请勿断电");
                    lv_refr_now(display);
                    present_frame();
                    if (update_install(target, ota_progress, prompt)) {
                        rtos_delay_milliseconds(500);
                        bk_reboot();
                        for (;;) rtos_delay_milliseconds(1000);
                    }
                    lv_label_set_text(usb_hint, BOOT_TOOLS);
                    lv_label_set_text(prompt, "更新失败，请查看串口");
                } else if (status == UPDATE_SAME) {
                    lv_label_set_text(prompt, "已安装，按快门进入主页");
                } else if (status == UPDATE_ERROR) {
                    lv_label_set_text(prompt, "请检查更新文件和串口日志");
                }
                usb_control_open();
            } else if (!ejected) {
                lv_label_set_text(prompt, "USB 忙，稍后按 F2 重试");
            }
        } else if (!usb_luns && app_ready && key == LV_KEY_RIGHT) {
            usb_luns = usb_control_close() ? atomcam_storage_usb_begin() : 0;
            /* Keep both volumes locked; never expose the TF in remote mode. */
            unsigned exported = remote ? 1u : usb_luns;
            if (usb_luns && atomcam_usb_start(exported)) {
                BK_LOGI(TAG, "USB storage started: %u LUN(s), mode=%u\r\n", exported, session.mode);
                lv_label_set_text(nand, "SD NAND: USB 存储");
                lv_label_set_text(tf, exported == 2 ? "TF 卡: USB 存储" : "TF 卡: 未共享");
                lv_label_set_text(usb_hint, remote ? "远程 USB：请在电脑上弹出" : "请在电脑上弹出磁盘后拔线");
                lv_label_set_text(prompt, !remote ? "F2: 退出并自动更新" :
                                  session.mode == USB_REMOTE_OTA ? "OTA: 请勿断电" : "仅存储");
            } else {
                if (usb_luns) {
                    storage = atomcam_storage_usb_end(usb_luns);
                    app_ready = storage.internal_mounted && bsp_storage_init() == 0;
                    usb_luns = 0;
                }
                session.mode = USB_LOCAL;
                lv_label_set_text(usb_hint, app_ready ? "USB 失败，按 F5 重试" : "");
                if (!app_ready) {
                    boot_result(nand, "SD NAND", "挂载失败", false);
                    lv_label_set_text(prompt, "按快门重试 SD NAND");
                }
            }
        } else if (!usb_luns && key == ATOMCAM_LV_KEY_SHUTTER) {
            if (!app_ready) {
                lv_label_set_text(prompt, "正在重试 SD NAND...");
                lv_refr_now(display);
                present_frame();
                app_ready = atomcam_storage_retry_internal(&storage.internal_clock_hz) &&
                            bsp_storage_init() == 0;
                boot_storage_result(nand, "SD NAND", app_ready ? "已挂载" : "挂载失败",
                                    app_ready, storage.internal_clock_hz);
                lv_label_set_text(prompt, app_ready ? BOOT_PROMPT : "按快门重试 SD NAND");
                lv_label_set_text(usb_hint, app_ready ? BOOT_TOOLS : "");
                continue; /* Require a new key press to dismiss the check. */
            }
            lv_indev_set_group(keypad, NULL);
            lv_indev_delete(keypad);
            lv_group_delete(boot_group);
            lv_obj_remove_event_cb(boot, boot_key_event);
            app_init(width, height);
            lv_obj_clean(boot);
            BK_LOGI(TAG, "LVGL Home started (GPIO keypad)\r\n");
        }
        bool input = atomcam_keypad_poll(dark);
        home_idle_action_t action = screen_idle_update(&idle, lv_tick_get(), main_ui_is_visible(),
            lv_scr_act() == boot, usb_control_connected(), input || boot_input);
        if (reboot_requested || sleep_requested || (action == HOME_SLEEP && !atomcam_photo_busy())) {
            shutdown_device(reboot_requested);
            /* Only a rejected request returns. Show the reason and allow a
             * fresh idle interval instead of retrying on every UI tick. */
            idle.active = false;
            action = HOME_LIT;
        }
        bool blank = action != HOME_LIT;
        if (blank != dark && atomcam_lcd_backlight(!blank) == BK_OK) dark = blank;
        present_frame();
        if (delay > UI_POLL_MS) delay = UI_POLL_MS;
        if (usb_luns) atomcam_usb_service(delay);
        else rtos_delay_milliseconds(delay ? delay : 1);
    }

fail_lcd:
    BK_LOGE(TAG, "LVGL display setup failed\r\n");
    for (unsigned i = 0; i < LCD_BUFFER_COUNT; ++i) {
        if (slots[i].available) rtos_deinit_semaphore(&slots[i].available);
        if (slots[i].frame) frame_buffer_display_free(slots[i].frame);
    }
    if (draw_pixels) os_free(draw_pixels);
    bk_display_close(lcd);
    bk_display_delete(lcd);
exit:
    rtos_delete_thread(NULL);
}

bk_err_t atomcam_ui_start(void)
{
    return rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "atomcam_ui",
                              ui_task, 12288, 0);
}
