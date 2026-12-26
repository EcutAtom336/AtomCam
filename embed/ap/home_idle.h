#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t last_input;
    bool active;
} home_idle_t;

typedef enum { HOME_LIT, HOME_DARK, HOME_SLEEP } home_idle_action_t;

/* Both deadlines start at the last input, not at the backlight transition. */
static inline home_idle_action_t home_idle_update(home_idle_t *idle, uint32_t now,
                                                 bool home, bool input)
{
    if (!home || !idle->active || input) {
        idle->active = home;
        idle->last_input = now;
        return HOME_LIT;
    }
    uint32_t elapsed = now - idle->last_input;
    if (elapsed >= 120000u) return HOME_SLEEP;
    return elapsed >= 30000u ? HOME_DARK : HOME_LIT;
}
