#ifndef FILE_BROWSER_UI_H
#define FILE_BROWSER_UI_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void file_browser_ui_create(int32_t width, int32_t height);
void file_browser_ui_destroy(void);
void file_browser_ui_show(void);
/* Negative selects up; positive selects down; zero does nothing. */
void file_browser_ui_navigate(int direction);
void file_browser_ui_activate(void);
/* Returns true when already at the top level and the browser should exit. */
bool file_browser_ui_back(void);

#ifdef __cplusplus
}
#endif
#endif
