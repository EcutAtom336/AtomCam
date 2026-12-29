#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <lvgl.h>

#include "app.h"
#include "app_config.h"
#include "font_bench.h"
#include "bsp_storage.h"
#include "hw_keys.h"
#include "main_ui.h"

static SDL_Renderer *renderer;
static SDL_Texture *texture;
static int width = 320, height = 240;
static bool presented, present_failed;

static void flush_display(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    LV_UNUSED(area);
    if (lv_display_flush_is_last(display)) {
        if (SDL_UpdateTexture(texture, NULL, pixels, width * sizeof(uint16_t)) < 0 ||
            SDL_RenderCopy(renderer, texture, NULL, NULL) < 0) {
            fprintf(stderr, "SDL display update failed: %s\n", SDL_GetError());
            present_failed = true;
        } else {
            SDL_RenderPresent(renderer);
            presented = true;
        }
    }
    lv_display_flush_ready(display);
}

static void read_pointer(lv_indev_t *indev, lv_indev_data_t *data)
{
    LV_UNUSED(indev);
    int x, y;
    Uint32 buttons = SDL_GetMouseState(&x, &y);
    data->point.x = x;
    data->point.y = y;
    data->state = (buttons & SDL_BUTTON_LMASK) ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void keyboard_event(const SDL_KeyboardEvent *event)
{
    if (event->repeat) return;
    hw_key_id_t key;
    switch (event->keysym.sym) {
        case SDLK_UP: case SDLK_w: key = HW_KEY_ID_UP; break;
        case SDLK_DOWN: case SDLK_s: key = HW_KEY_ID_DOWN; break;
        case SDLK_LEFT: case SDLK_a: key = HW_KEY_ID_LEFT; break;
        case SDLK_RIGHT: case SDLK_d: key = HW_KEY_ID_RIGHT; break;
        case SDLK_RETURN: case SDLK_KP_ENTER: key = HW_KEY_ID_ENTER; break;
        case SDLK_SPACE: case SDLK_KP_PLUS: key = HW_KEY_ID_SHUTTER; break;
        default: return;
    }
    hw_keys_send_event(key, event->type == SDL_KEYDOWN);
}

static bool nonuniform_frame(const uint16_t *pixels)
{
    for (size_t i = 1; i < (size_t)width * height; ++i) {
        if (pixels[i] != pixels[0]) return true;
    }
    return false;
}

static void press_key(hw_key_id_t key)
{
    hw_keys_send_event(key, true);
    hw_keys_send_event(key, false);
}

/* Check the actual label style, including inherited fonts and icon fallback. */
static bool has_glyph(lv_obj_t *obj, const char *label, uint32_t codepoint)
{
    if (lv_obj_check_type(obj, &lv_label_class) && !strcmp(lv_label_get_text(obj), label)) {
        const lv_font_t *font = lv_obj_get_style_text_font(obj, LV_PART_MAIN);
        lv_font_glyph_dsc_t glyph;
        return lv_font_get_glyph_dsc(font, &glyph, codepoint, 0) && !glyph.is_placeholder && glyph.box_w;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i) {
        if (has_glyph(lv_obj_get_child(obj, i), label, codepoint)) return true;
    }
    return false;
}

static bool smoke_test(lv_display_t *display, const uint16_t *pixels, bool lcd_only)
{
    lv_refr_now(display);
    if (present_failed || !presented || !main_ui_is_visible() || !nonuniform_frame(pixels)) {
        fprintf(stderr, "Home did not render\n");
        return false;
    }
    if (!has_glyph(lv_screen_active(), "相机", 0x76F8)) {
        fprintf(stderr, "Missing Chinese Home label or glyph\n");
        return false;
    }
    if (lcd_only) return true;

    /* Exercise simulator input -> BSP -> app navigation -> another LVGL flush. */
    press_key(HW_KEY_ID_RIGHT);
    press_key(HW_KEY_ID_ENTER);
    presented = false;
    lv_refr_now(display);
    if (main_ui_is_visible() || !presented || present_failed) {
        fprintf(stderr, "Could not open Settings from Home\n");
        return false;
    }
    if (!has_glyph(lv_screen_active(), "存储位置", 0x5B58) ||
        !has_glyph(lv_screen_active(), "JPEG Quality", 'Q') ||
        !has_glyph(lv_screen_active(), LV_SYMBOL_IMAGE, 0xF03E)) {
        fprintf(stderr, "Missing Settings text or icon glyph\n");
        return false;
    }
    /* Brightness -> volume -> storage -> JPEG. Exercise both directions
     * without changing a user's saved preference when --smoke runs. */
    for (int i = 0; i < 3; ++i) press_key(HW_KEY_ID_DOWN);
    int quality = app_config.jpeg_quality;
    press_key(HW_KEY_ID_RIGHT);
    if (app_config.jpeg_quality != (quality + 1) % JPEG_QUALITY_COUNT) {
        fprintf(stderr, "Could not adjust JPEG quality\n");
        return false;
    }
    press_key(HW_KEY_ID_LEFT);
    if (app_config.jpeg_quality != quality) return false;
    press_key(HW_KEY_ID_SHUTTER);
    presented = false;
    lv_refr_now(display);
    if (!main_ui_is_visible() || !presented || present_failed) {
        fprintf(stderr, "Could not return to Home from Settings\n");
        return false;
    }
    return true;
}

static int resolution(const char *arg)
{
    char *end;
    long value = strtol(arg, &end, 10);
    return *end || value < 160 || value > 2048 ? 0 : (int)value;
}

int main(int argc, char **argv)
{
    bool lcd_only = false, smoke = false;
    if (argc == 2 && !strcmp(argv[1], "--font-bench")) {
        lv_init();
        bool ok = font_bench_run();
        lv_deinit();
        return ok ? 0 : 1;
    }
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--lcd-only") == 0) lcd_only = true;
        else if (strcmp(argv[i], "--smoke") == 0) smoke = true;
        else if (strcmp(argv[i], "-W") == 0 && i + 1 < argc) width = resolution(argv[++i]);
        else if (strcmp(argv[i], "-H") == 0 && i + 1 < argc) height = resolution(argv[++i]);
        else {
            fprintf(stderr, "Usage: %s [--lcd-only] [-W width] [-H height] [--smoke] | --font-bench\n", argv[0]);
            return strcmp(argv[i], "--help") != 0;
        }
    }
    if (!width || !height) {
        fprintf(stderr, "Window dimensions must be between 160 and 2048\n");
        return EXIT_FAILURE;
    }

    if (!lcd_only && bsp_storage_init() != 0) {
        perror("Simulator storage initialization");
        return EXIT_FAILURE;
    }
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) < 0) {
        fprintf(stderr, "SDL initialization failed: %s\n", SDL_GetError());
        return EXIT_FAILURE;
    }

    int result = EXIT_FAILURE;
    SDL_Window *window = SDL_CreateWindow("AtomCam", SDL_WINDOWPOS_CENTERED,
                                          SDL_WINDOWPOS_CENTERED, width, height, 0);
    if (window) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    if (renderer) texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565,
                                               SDL_TEXTUREACCESS_STREAMING, width, height);
    if (!texture) {
        fprintf(stderr, "SDL display initialization failed: %s\n", SDL_GetError());
        goto out_sdl;
    }
    uint32_t bytes = (uint32_t)width * height * sizeof(uint16_t);
    uint16_t *pixels = calloc(1, bytes);
    if (!pixels) goto out_sdl;

    lv_init();
    lv_tick_set_cb(SDL_GetTicks);
    lv_display_t *display = lv_display_create(width, height);
    if (!display) goto out_lvgl;
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, pixels, NULL, bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(display, flush_display);

    if (lcd_only) {
        app_init_lcd_only(width, height);
    } else {
        hw_keys_init();
        lv_indev_t *pointer = lv_indev_create();
        if (!pointer) goto out_lvgl;
        lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(pointer, read_pointer);
        app_init(width, height);
    }

    if (smoke) {
        result = smoke_test(display, pixels, lcd_only) ? EXIT_SUCCESS : EXIT_FAILURE;
    } else {
        bool running = true;
        while (running && !present_failed) {
            SDL_Event event;
            while (SDL_PollEvent(&event)) {
                if (event.type == SDL_QUIT) running = false;
                if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_EXPOSED)
                    lv_obj_invalidate(lv_screen_active());
                if (!lcd_only && (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP))
                    keyboard_event(&event.key);
            }
            uint32_t delay = lv_timer_handler();
            SDL_Delay(delay > 10 ? 10 : delay ? delay : 1);
        }
        result = present_failed ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    app_deinit();
    if (!lcd_only) hw_keys_deinit();

out_lvgl:
    lv_deinit();
    free(pixels);
out_sdl:
    if (texture) SDL_DestroyTexture(texture);
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
