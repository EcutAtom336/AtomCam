#include "text_input_ui.h"
#include <lvgl.h>

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define COLS 10
#define ROWS 4
#define KEY_COUNT (COLS * ROWS)

static const char keys[] = "1234567890abcdefghijklmnopqrstuvwxyz";
static lv_obj_t *screen, *previous_screen, *value_label;
static lv_obj_t *buttons[KEY_COUNT], *key_labels[KEY_COUNT];
static char *value;
static size_t length, capacity;
static unsigned selected;
static bool uppercase;
static text_input_ui_callback_t done_cb;
static void *done_data;

static void update_value(void)
{
    lv_label_set_text(value_label, value);
}

static void update_keys(void)
{
    for(unsigned i = 0; i < KEY_COUNT; i++) {
        char text[2] = {0, 0};
        const char *label;
        if(i < 36) {
            text[0] = uppercase ? (char)toupper((unsigned char)keys[i]) : keys[i];
            label = text;
        } else {
            static const char *const special[] = {"Aa", "Del", "Spc", "OK"};
            label = special[i - 36];
        }
        lv_label_set_text(key_labels[i], label);
        lv_obj_set_style_bg_color(buttons[i], lv_color_hex(i == selected ? 0x927800 : 0x363636), 0);
        lv_obj_set_style_outline_width(buttons[i], i == selected ? 2 : 0, 0);
    }
}

bool text_input_ui_show(int32_t width, int32_t height, const char *title,
                        const char *initial, size_t max_len,
                        text_input_ui_callback_t callback, void *user_data)
{
    if(screen || width < 100 || height < 120 || max_len == SIZE_MAX || !lv_display_get_default()) return false;
    char *new_value = malloc(max_len + 1);
    if(!new_value) return false;
    if(!initial) initial = "";
    if(!title) title = "Text input";
    size_t n = 0;
    while(n < max_len && initial[n]) n++;
    /* If the limit falls inside a UTF-8 sequence, omit that entire sequence. */
    if(initial[n] && ((unsigned char)initial[n] & 0xc0) == 0x80) {
        while(n && ((unsigned char)initial[n] & 0xc0) == 0x80) n--;
    }
    memcpy(new_value, initial, n);
    new_value[n] = '\0';
    value = new_value;
    length = n;
    capacity = max_len;
    selected = 0;
    uppercase = false;
    done_cb = callback;
    done_data = user_data;
    previous_screen = lv_screen_active();
    screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x181818), 0);
    lv_obj_set_style_text_color(screen, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *heading = lv_label_create(screen);
    lv_label_set_text(heading, title);
    lv_label_set_long_mode(heading, LV_LABEL_LONG_DOT);
    lv_obj_set_width(heading, width - 12);
    lv_obj_set_pos(heading, 6, 3);
    value_label = lv_label_create(screen);
    lv_label_set_long_mode(value_label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(value_label, width - 12);
    lv_obj_set_pos(value_label, 6, 25);
    update_value();

    lv_obj_t *help = lv_label_create(screen);
    lv_label_set_text(help, "Enter: select  Hold: done  Shutter: clear");
    lv_obj_set_style_text_font(help, &lv_font_montserrat_12, 0);
    lv_label_set_long_mode(help, LV_LABEL_LONG_DOT);
    lv_obj_set_width(help, width - 12);
    lv_obj_set_pos(help, 6, height - 17);

    int32_t top = 48, bottom = height - 21;
    int32_t cell_w = (width - 8) / COLS;
    int32_t cell_h = (bottom - top) / ROWS;
    for(unsigned i = 0; i < KEY_COUNT; i++) {
        lv_obj_t *button = lv_obj_create(screen);
        buttons[i] = button;
        lv_obj_set_pos(button, 4 + (int32_t)(i % COLS) * cell_w, top + (int32_t)(i / COLS) * cell_h);
        lv_obj_set_size(button, cell_w - 2, cell_h - 3);
        lv_obj_set_style_pad_all(button, 0, 0);
        lv_obj_set_style_border_width(button, 0, 0);
        lv_obj_set_style_radius(button, 3, 0);
        lv_obj_set_style_outline_color(button, lv_color_hex(0xffdd00), 0);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        key_labels[i] = lv_label_create(button);
        lv_obj_set_style_text_font(key_labels[i], &lv_font_montserrat_12, 0);
        lv_obj_center(key_labels[i]);
    }
    update_keys();
    lv_screen_load(screen);
    return true;
}

bool text_input_ui_is_visible(void)
{
    return screen != NULL;
}

void text_input_ui_navigate(bsp_key_t key)
{
    if(!screen) return;
    unsigned row = selected / COLS, col = selected % COLS;
    switch(key) {
    case BSP_KEY_UP: row = (row + ROWS - 1) % ROWS; break;
    case BSP_KEY_DOWN: row = (row + 1) % ROWS; break;
    case BSP_KEY_LEFT: col = (col + COLS - 1) % COLS; break;
    case BSP_KEY_RIGHT: col = (col + 1) % COLS; break;
    default: return;
    }
    selected = row * COLS + col;
    update_keys();
}

void text_input_ui_confirm(void)
{
    if(!screen) return;
    if(selected == 39) {
        text_input_ui_finish(true);
        return;
    }
    if(selected == 36) {
        uppercase = !uppercase;
        update_keys();
    } else if(selected == 37) {
        if(length) {
            length--;
            while(length && ((unsigned char)value[length] & 0xc0) == 0x80) length--;
            value[length] = '\0';
        }
    } else if(length < capacity) {
        char c = selected == 38 ? ' ' : keys[selected];
        value[length++] = uppercase ? (char)toupper((unsigned char)c) : c;
        value[length] = '\0';
    }
    update_value();
}

void text_input_ui_finish(bool accept)
{
    if(!screen) return;
    lv_obj_t *old_screen = screen;
    lv_obj_t *restore = previous_screen;
    char *result = value;
    text_input_ui_callback_t callback = done_cb;
    void *user_data = done_data;
    screen = NULL;
    previous_screen = NULL;
    value = NULL;
    value_label = NULL;
    done_cb = NULL;
    done_data = NULL;
    lv_screen_load(restore);
    /* May be called from an LVGL event on this screen. */
    lv_obj_delete_async(old_screen);
    if(callback) callback(accept ? result : "", user_data);
    free(result);
}
