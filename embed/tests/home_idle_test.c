#include <assert.h>
#include <stdio.h>
#include "home_idle.h"

int main(void)
{
    home_idle_t idle = {0};
    uint32_t start = UINT32_MAX - 15000u; /* Cross the LVGL tick wrap. */
    assert(home_idle_update(&idle, start, true, false) == HOME_LIT);
    assert(home_idle_update(&idle, start + 29999u, true, false) == HOME_LIT);
    assert(home_idle_update(&idle, start + 30000u, true, false) == HOME_DARK);
    assert(home_idle_update(&idle, start + 119999u, true, false) == HOME_DARK);
    assert(home_idle_update(&idle, start + 120000u, true, false) == HOME_SLEEP);

    /* Input wins at the deadline. A held key keeps extending the interval. */
    assert(home_idle_update(&idle, 120000, true, true) == HOME_LIT);
    assert(home_idle_update(&idle, 240000, true, true) == HOME_LIT);
    assert(home_idle_update(&idle, 270000, true, false) == HOME_DARK);
    assert(home_idle_update(&idle, 360000, true, true) == HOME_LIT);
    assert(home_idle_update(&idle, 389999, true, false) == HOME_LIT);

    /* Other screens neither blank nor contribute time to the next Home visit. */
    assert(home_idle_update(&idle, 500000, false, false) == HOME_LIT);
    assert(home_idle_update(&idle, 800000, true, false) == HOME_LIT);
    assert(home_idle_update(&idle, 830000, true, false) == HOME_DARK);
    assert(home_idle_update(&idle, 830001, true, true) == HOME_LIT);
    /* Diagnostics never sleep, even without a host. */
    assert(screen_idle_update(&idle, 0, false, true, false, true) == HOME_LIT);
    assert(screen_idle_update(&idle, 30000, false, true, false, false) == HOME_DARK);
    assert(screen_idle_update(&idle, 150000, false, true, false, false) == HOME_DARK);
    assert(screen_idle_update(&idle, 151000, false, true, false, true) == HOME_LIT);
    assert(screen_idle_update(&idle, 181000, true, false, true, false) == HOME_DARK);
    assert(screen_idle_update(&idle, 271000, true, false, true, false) == HOME_DARK);
    assert(screen_idle_update(&idle, 272000, true, false, false, false) == HOME_SLEEP);
    assert(screen_idle_update(&idle, 273000, false, false, true, false) == HOME_LIT);
    puts("Home idle tests passed");
}
