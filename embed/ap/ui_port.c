#include <string.h>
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
#include "usb_control.h"
#include "update.h"
#include "lcd_display.h"
#include "storage.h"
#include "storage_bench.h"

#define BOOT_TOOLS "F3: NAND test  F4: TF test  F5: USB"
#include "ui_port.h"

#define TAG "AtomCam UI"
#define LCD_BUFFER_COUNT 2
#define UI_POLL_MS 10

static bk_display_ctlr_handle_t lcd;
static bool sleep_requested;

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

static void enter_sleep(void)
{
    sleep_requested = false;
    atomcam_photo_drain();
    if (!configure_sleep_pins()) {
        status_bar_set_title("Sleep failed - GPIO setup");
        return;
    }
    if (!atomcam_storage_sleep_begin()) {
        status_bar_set_title("Sleep failed - check storage");
        return;
    }
    if (!usb_control_sleep_close()) {
        atomcam_storage_release();
        status_bar_set_title("USB busy - retry sleep");
        return;
    }

    /* No further LVGL or filesystem calls after teardown. Wake is a reset. */
    bsp_camera_deinit();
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
    if (percent == 100) lv_label_set_text(prompt, "100% Rebooting. Keep power on!");
    else lv_label_set_text_fmt(prompt, "OTA %u%%. Keep power on!", percent);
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
    case ATOMCAM_TF_NOT_INSERTED:     return "Not inserted";
    case ATOMCAM_TF_MOUNTED:          return "Mounted";
    case ATOMCAM_TF_MOUNT_FAILED:     return "Mount failed";
    case ATOMCAM_TF_NEEDS_FORMAT:     return "Needs format";
    case ATOMCAM_TF_DETECT_UNSTABLE:  return "Detect unstable";
    default:                        return "Unavailable";
    }
}

static void boot_key_event(lv_event_t *event)
{
    uint32_t key = lv_event_get_key(event);
    if (frame_dirty || (key != ATOMCAM_LV_KEY_SHUTTER && key != LV_KEY_RIGHT && key != LV_KEY_LEFT &&
                        key != LV_KEY_UP && key != LV_KEY_DOWN)) return;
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
    lv_display_set_flush_cb(display, lvgl_flush);

    lv_obj_t *boot = lv_display_get_screen_active(display);
    lv_obj_remove_flag(boot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(boot, lv_color_hex(0x1a1a1a), 0);
    boot_label(boot, "AtomCam | Hardware check", 16);
    boot_result(boot_label(boot, "", 48), "LCD", "OK", true);
    lv_obj_t *camera = boot_label(boot, "GC2145: Checking...", 72);
    lv_obj_t *nand = boot_label(boot, "SD NAND: Checking...", 96);
    lv_obj_t *tf = boot_label(boot, "TF card: Checking...", 120);
    lv_obj_t *keys = boot_label(boot, "Keypad: Checking...", 144);
    lv_obj_t *prompt = boot_label(boot, "Checking hardware...", 190);
    lv_obj_t *build = boot_label(boot, ATOMCAM_BUILD_ID, 0);
    lv_obj_set_style_text_color(build, lv_color_hex(0xaab4c0), 0);
    lv_obj_align(build, LV_ALIGN_BOTTOM_MID, 0, -5);
    BK_LOGI(TAG, "Build: %s\r\n", ATOMCAM_BUILD_ID);
    lv_refr_now(display);
    present_frame();

    bool camera_ok = atomcam_gc2145_boot() == BK_OK;
    atomcam_gc2145_shutdown(); /* The viewfinder worker powers it back up on demand. */
    boot_result(camera, "GC2145", camera_ok ? "OK" : "Init failed", camera_ok);
    lv_refr_now(display);
    present_frame();
    atomcam_storage_boot_result_t storage = atomcam_storage_boot();
    boot_storage_result(nand, "SD NAND", storage.internal_mounted ? "Mounted" : "Mount failed",
                        storage.internal_mounted, storage.internal_clock_hz);
    boot_storage_result(tf, "TF card", tf_result_text(storage.tf), storage.tf == ATOMCAM_TF_MOUNTED,
                        storage.tf_clock_hz);

    bool app_ready = bsp_storage_init() == 0;
    uint32_t pending = 0;
    unsigned usb_luns = 0;
    int bench_drive = -1, bench_pass = 0;
    home_idle_t idle = {0};
    bool dark = false;
    lv_indev_t *keypad = atomcam_keypad_create();
    lv_group_t *boot_group = keypad ? lv_group_create() : NULL;
    lv_obj_t *usb_hint = boot_label(boot, app_ready && boot_group ? BOOT_TOOLS : "", 166);
    boot_result(keys, "Keypad", boot_group ? "Ready" : "Unavailable", boot_group != NULL);
    if (boot_group) {
        lv_obj_remove_flag(boot, LV_OBJ_FLAG_SCROLL_WITH_ARROW);
        lv_obj_add_event_cb(boot, boot_key_event, LV_EVENT_KEY, &pending);
        lv_group_add_obj(boot_group, boot);
        lv_indev_set_group(keypad, boot_group);
        lv_label_set_text(prompt, app_ready ? "Press shutter to enter Home" : "Press shutter to retry SD NAND");
    } else {
        if (keypad) lv_indev_delete(keypad);
        keypad = NULL;
        lv_label_set_text(prompt, "Cannot continue: shutter unavailable");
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
        uint32_t key = pending;
        pending = 0;
        bool remote = session.mode != USB_LOCAL;
        if (remote && !usb_luns) key = LV_KEY_RIGHT;
        if (!usb_luns && !remote) usb_control_poll(app_ready && bench_drive < 0 && !bench_pass);
        bool handoff = usb_luns && atomcam_usb_return_to_hid();
        bool ejected = handoff || (remote && usb_luns && atomcam_usb_ejected());
        if (bench_pass) {
            if (key == LV_KEY_LEFT) storage_bench_cancel();
            int current = storage_bench_status();
            if (current != bench_pass) {
                if (current > 0) {
                    lv_label_set_text_fmt(usb_hint, "%s I/O test %d/%d", bench_drive ? "TF" : "NAND",
                                          current, BENCH_PASSES);
                    bench_pass = current;
                } else {
                    lv_label_set_text(usb_hint, BOOT_TOOLS);
                    lv_label_set_text(prompt, current == BENCH_DONE ? "Done. See UART. Shutter: Home" :
                        current == BENCH_CANCELLED ? "Cancelled. Shutter: Home" : "Failed. See UART. Shutter: Home");
                    bench_drive = -1;
                    bench_pass = 0;
                }
            }
        } else if (bench_drive >= 0) {
            if (key == LV_KEY_LEFT) {
                bench_drive = -1;
                lv_label_set_text(usb_hint, BOOT_TOOLS);
                lv_label_set_text(prompt, "Press shutter to enter Home");
            } else if (key == ATOMCAM_LV_KEY_SHUTTER) {
                storage_bench_start((unsigned)bench_drive);
                bench_pass = BENCH_PASSES + 1; /* Force first status refresh, even on start failure. */
                lv_label_set_text(usb_hint, "Starting I/O test...");
                lv_label_set_text(prompt, "F2: Stop. Do not remove card");
            }
        } else if (!usb_luns && app_ready && (key == LV_KEY_UP || key == LV_KEY_DOWN)) {
            bench_drive = key == LV_KEY_DOWN;
            lv_label_set_text(usb_hint, bench_drive ? "Write 32 MiB to TF card?" : "Write 32 MiB to SD NAND?");
            lv_label_set_text(prompt, "Shutter: Start   F2: Cancel");
        } else if (usb_luns && (key == LV_KEY_LEFT || ejected)) {
            if (atomcam_usb_stop()) {
                storage = atomcam_storage_usb_end(usb_luns);
                usb_luns = 0;
                app_ready = storage.internal_mounted && bsp_storage_init() == 0;
                boot_storage_result(nand, "SD NAND", app_ready ? "Mounted" : "Mount failed",
                                    app_ready, storage.internal_clock_hz);
                boot_storage_result(tf, "TF card", tf_result_text(storage.tf),
                                    storage.tf == ATOMCAM_TF_MOUNTED, storage.tf_clock_hz);
                lv_label_set_text(usb_hint, app_ready ? BOOT_TOOLS : "");
                lv_label_set_text(prompt, app_ready ? "Press shutter to enter Home" : "Press shutter to retry SD NAND");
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
                    lv_label_set_text(prompt, "Checking OTA. Keep power on!");
                    lv_refr_now(display);
                    present_frame();
                    if (update_install(target, ota_progress, prompt)) {
                        rtos_delay_milliseconds(500);
                        bk_reboot();
                        for (;;) rtos_delay_milliseconds(1000);
                    }
                    lv_label_set_text(usb_hint, BOOT_TOOLS);
                    lv_label_set_text(prompt, "Update failed. See UART");
                } else if (status == UPDATE_SAME) {
                    lv_label_set_text(prompt, "Already installed. Shutter: Home");
                } else if (status == UPDATE_ERROR) {
                    lv_label_set_text(prompt, "Check update files. See UART");
                }
                usb_control_open();
            } else if (!ejected) {
                lv_label_set_text(prompt, "USB busy. Wait, then retry F2");
            }
        } else if (!usb_luns && app_ready && key == LV_KEY_RIGHT) {
            usb_luns = usb_control_close() ? atomcam_storage_usb_begin() : 0;
            /* Keep both volumes locked; never expose the TF in remote mode. */
            unsigned exported = remote ? 1u : usb_luns;
            if (usb_luns && atomcam_usb_start(exported)) {
                BK_LOGI(TAG, "USB storage started: %u LUN(s), mode=%u\r\n", exported, session.mode);
                lv_label_set_text(nand, "SD NAND: USB storage");
                lv_label_set_text(tf, exported == 2 ? "TF card: USB storage" : "TF card: Not shared");
                lv_label_set_text(usb_hint, remote ? "Remote USB: eject on PC" : "Eject disks on PC, then unplug");
                lv_label_set_text(prompt, !remote ? "F2: Exit & auto-update" :
                                  session.mode == USB_REMOTE_OTA ? "OTA: keep power on!" : "Storage only");
            } else {
                if (usb_luns) {
                    storage = atomcam_storage_usb_end(usb_luns);
                    app_ready = storage.internal_mounted && bsp_storage_init() == 0;
                    usb_luns = 0;
                }
                session.mode = USB_LOCAL;
                lv_label_set_text(usb_hint, app_ready ? "USB failed. F5: retry" : "");
                if (!app_ready) {
                    boot_result(nand, "SD NAND", "Mount failed", false);
                    lv_label_set_text(prompt, "Press shutter to retry SD NAND");
                }
            }
        } else if (!usb_luns && key == ATOMCAM_LV_KEY_SHUTTER) {
            if (!app_ready) {
                lv_label_set_text(prompt, "Retrying SD NAND...");
                lv_refr_now(display);
                present_frame();
                app_ready = atomcam_storage_retry_internal(&storage.internal_clock_hz) &&
                            bsp_storage_init() == 0;
                boot_storage_result(nand, "SD NAND", app_ready ? "Mounted" : "Mount failed",
                                    app_ready, storage.internal_clock_hz);
                lv_label_set_text(prompt, app_ready ? "Press shutter to enter Home" : "Press shutter to retry SD NAND");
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
        home_idle_action_t action = home_idle_update(&idle, lv_tick_get(), main_ui_is_visible(), input);
        if (sleep_requested || (action == HOME_SLEEP && !atomcam_photo_busy())) {
            enter_sleep();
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
