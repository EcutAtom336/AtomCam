#ifndef TEXT_INPUT_UI_H
#define TEXT_INPUT_UI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bsp_input.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The result is valid only during the callback. Cancellation returns "";
 * an accepted empty input also returns "". Copy the result to retain it. */
typedef void (*text_input_ui_callback_t)(const char *result, void *user_data);

/* Open one full-screen editor. Returns false if already open, dimensions are
 * invalid, or memory allocation fails. initial/title may be NULL. max_len is
 * the maximum number of UTF-8 bytes, excluding the terminator; initial is
 * truncated at a character boundary. Input is displayed without masking.
 *
 * Call from the LVGL event-loop thread. Feed directional key presses to
 * navigate and a short confirm press to confirm. The grid includes Shift,
 * Backspace, Space and Done; call finish(false) for a cancel gesture. The
 * previous screen is restored before the callback, which may open a new editor.
 * The previous screen must remain alive while the editor is open. */
bool text_input_ui_show(int32_t width, int32_t height, const char *title,
                        const char *initial, size_t max_len,
                        text_input_ui_callback_t callback, void *user_data);
bool text_input_ui_is_visible(void);
void text_input_ui_navigate(bsp_key_t key);
void text_input_ui_confirm(void);
void text_input_ui_finish(bool accept);

#ifdef __cplusplus
}
#endif
#endif
