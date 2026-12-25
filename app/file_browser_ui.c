#include "file_browser_ui.h"
#include "bsp_storage.h"
#include <lvgl.h>
#include <stdio.h>
#include <string.h>

static lv_obj_t *screen, *previous, *title, *list, *message;
#ifdef ATOMCAM_EMBEDDED
#define BROWSER_ENTRIES 48
#else
#define BROWSER_ENTRIES BSP_STORAGE_BROWSER_MAX_ENTRIES
#endif
static lv_obj_t *rows[BROWSER_ENTRIES];
static bsp_storage_entry_t entries[BROWSER_ENTRIES];
static bsp_storage_entry_t next_entries[BROWSER_ENTRIES];
static char path[BSP_STORAGE_BROWSER_PATH_SIZE];
static bsp_storage_disk_t disk;
static int count, selected;
static bool at_top = true;

static void render(void)
{
    lv_obj_clean(list);
    memset(rows, 0, sizeof(rows));
    if(at_top) lv_label_set_text(title, "Storage");
    else {
        char caption[BSP_STORAGE_BROWSER_PATH_SIZE + 16];
        snprintf(caption, sizeof(caption), "%s%s%s",
                 disk == BSP_STORAGE_DISK_INTERNAL ? "int-disk" : "ext-disk",
                 *path ? "/" : "", path);
        lv_label_set_text(title, caption);
    }
    for(int i = 0; i < count; ++i) {
        const char *name = at_top ? (i ? "ext-disk" : "int-disk") : entries[i].name;
        bool directory = at_top || entries[i].is_directory;
        rows[i] = lv_label_create(list);
        lv_obj_set_width(rows[i], lv_pct(100));
        lv_label_set_long_mode(rows[i], LV_LABEL_LONG_DOT);
        lv_label_set_text_fmt(rows[i], "%s %s", directory ? "[DIR]" : "[FILE]", name);
        lv_obj_set_style_text_color(rows[i], lv_color_hex(i == selected ? 0xffdd00 : 0xffffff), 0);
    }
    if(count) lv_obj_scroll_to_view(rows[selected], LV_ANIM_OFF);
    else lv_label_set_text(message, "Empty directory");
#ifdef ATOMCAM_EMBEDDED
    if(count == BROWSER_ENTRIES) lv_label_set_text(message, "Listing limited to 48 entries");
#endif
}

static void top(void)
{
    at_top = true;
    path[0] = '\0';
    count = 2;
    selected = 0;
    lv_label_set_text(message, "");
    render();
}

void file_browser_ui_create(int32_t width, int32_t height)
{
    if(screen || width <= 0 || height <= 0) return;
    screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x1a1a1a), 0);
    lv_obj_set_style_pad_all(screen, 4, 0);
    title = lv_label_create(screen);
    lv_obj_set_width(title, width - 8);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(title, lv_color_hex(0xffffff), 0);
    list = lv_obj_create(screen);
    lv_obj_set_pos(list, 0, 25);
    lv_obj_set_size(list, width - 8, height > 55 ? height - 55 : 1);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_style_bg_color(list, lv_color_hex(0x222222), 0);
    message = lv_label_create(screen);
    lv_obj_align(message, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_width(message, width - 8);
    lv_label_set_long_mode(message, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(message, lv_color_hex(0xffaa55), 0);
    top();
}

void file_browser_ui_destroy(void)
{
    if(!screen) return;
    if(lv_scr_act() == screen && previous && previous != screen) lv_scr_load(previous);
    lv_obj_delete(screen);
    screen = previous = title = list = message = NULL;
    count = selected = 0;
}

void file_browser_ui_show(void)
{
    if(!screen) return;
    if(lv_scr_act() != screen) previous = lv_scr_act();
    top();
    lv_scr_load(screen);
}

void file_browser_ui_navigate(int direction)
{
    if(!screen || lv_scr_act() != screen || !count || !direction) return;
    int next = selected + (direction < 0 ? -1 : 1);
    if(next < 0 || next >= count) return;
    lv_obj_set_style_text_color(rows[selected], lv_color_hex(0xffffff), 0);
    selected = next;
    lv_obj_set_style_text_color(rows[selected], lv_color_hex(0xffdd00), 0);
    lv_obj_scroll_to_view(rows[selected], LV_ANIM_ON);
}

void file_browser_ui_activate(void)
{
    char candidate[BSP_STORAGE_BROWSER_PATH_SIZE];
    bsp_storage_disk_t target;
    int n, result;
    if(!screen || lv_scr_act() != screen || !count) return;
    if(!at_top && !entries[selected].is_directory) return;
    target = at_top ? (selected ? BSP_STORAGE_DISK_EXTERNAL : BSP_STORAGE_DISK_INTERNAL) : disk;
    if(at_top) candidate[0] = '\0';
    else {
        n = snprintf(candidate, sizeof(candidate), "%s%s%s", path, *path ? "/" : "", entries[selected].name);
        if(n < 0 || (size_t)n >= sizeof(candidate)) {
            lv_label_set_text(message, "Path too long");
            return;
        }
    }
    /* Keep the current listing intact if the target cannot be opened. */
    result = bsp_storage_list_directory(target, candidate, next_entries, BROWSER_ENTRIES);
    if(result < 0) { lv_label_set_text(message, "Cannot open directory"); return; }
    memcpy(entries, next_entries, (size_t)result * sizeof(*entries));
    disk = target;
    strcpy(path, candidate);
    at_top = false;
    count = result;
    selected = 0;
    lv_label_set_text(message, "");
    render();
}

bool file_browser_ui_back(void)
{
    if(!screen || lv_scr_act() != screen) return false;
    if(at_top) return true;
    if(!*path) { top(); return false; }
    char parent[BSP_STORAGE_BROWSER_PATH_SIZE];
    strcpy(parent, path);
    char *slash = strrchr(parent, '/');
    if(slash) *slash = '\0'; else parent[0] = '\0';
    int result = bsp_storage_list_directory(disk, parent, next_entries, BROWSER_ENTRIES);
    if(result < 0) {
        top();
        lv_label_set_text(message, "Disk or parent directory unavailable");
        return false;
    }
    memcpy(entries, next_entries, (size_t)result * sizeof(*entries));
    strcpy(path, parent);
    count = result;
    selected = 0;
    lv_label_set_text(message, "");
    render();
    return false;
}
