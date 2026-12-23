#ifndef PLAYER_UI_H
#define PLAYER_UI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void player_ui_create(int32_t width, int32_t height);
void player_ui_destroy(void);
void player_ui_show(void);
void player_ui_set_track(const char *name, int volume, bool playing);
/* Times are in seconds; non-positive or non-finite duration is unknown. */
void player_ui_set_progress(double position, double duration);
void player_ui_show_list(const char *const *names, size_t count, size_t selected);
void player_ui_list_select(size_t selected);
void player_ui_show_player(void);

#ifdef __cplusplus
}
#endif

#endif /* PLAYER_UI_H */
