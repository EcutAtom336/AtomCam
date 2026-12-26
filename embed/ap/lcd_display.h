#ifndef ATOMCAM_LCD_DISPLAY_H
#define ATOMCAM_LCD_DISPLAY_H

#include <components/bk_display.h>
#include <components/media_types.h>

/* BK7258 selects the order of the two RGB565 pixels in each 32-bit
 * framebuffer word with this format. This is not a per-pixel byte swap. */
#define ATOMCAM_LCD_FRAME_FORMAT PIXEL_FMT_RGB565

void atomcam_lcd_replacement_done(void);
bk_err_t atomcam_lcd_backlight(bool on);

bk_err_t atomcam_lcd_open(bk_display_ctlr_handle_t *display,
                          uint16_t *width, uint16_t *height);

#endif
