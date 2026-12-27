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
                                                 bool enabled, bool input)
{
    if (!enabled || !idle->active || input) {
        idle->active = enabled;
        idle->last_input = now;
        return HOME_LIT;
    }
    uint32_t elapsed = now - idle->last_input;
    if (elapsed >= 120000u) return HOME_SLEEP;
    return elapsed >= 30000u ? HOME_DARK : HOME_LIT;
}

static inline home_idle_action_t screen_idle_update(home_idle_t *idle, uint32_t now,
                                                    bool home, bool boot, bool usb, bool input)
{
    home_idle_action_t action = home_idle_update(idle, now, home || boot, input);
    if (action == HOME_SLEEP && (boot || usb)) return HOME_DARK;
    return action;
}
