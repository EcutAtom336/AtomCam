#ifndef NAV_UTIL_H
#define NAV_UTIL_H

#ifdef __cplusplus
extern "C" {
#endif

#include <lvgl.h>

static inline int nav_get_object_x(lv_obj_t * obj)
{
    lv_coord_t x = 0;
    lv_obj_t * cur = obj;
    while(cur) {
        x += lv_obj_get_x(cur);
        cur = lv_obj_get_parent(cur);
        if(cur && lv_obj_get_parent(cur) == NULL) break;
    }
    return x;
}

static inline int nav_get_object_y(lv_obj_t * obj)
{
    lv_coord_t y = 0;
    lv_obj_t * cur = obj;
    while(cur) {
        y += lv_obj_get_y(cur);
        cur = lv_obj_get_parent(cur);
        if(cur && lv_obj_get_parent(cur) == NULL) break;
    }
    return y;
}

typedef enum {
    NAV_DIR_UP,
    NAV_DIR_DOWN,
    NAV_DIR_LEFT,
    NAV_DIR_RIGHT,
} nav_dir_t;

static inline lv_obj_t * nav_find_nearest(lv_obj_t * focused, nav_dir_t dir,
                                            lv_obj_t ** candidates, int count)
{
    if(!focused || count == 0) return NULL;

    int cur_x = nav_get_object_x(focused);
    int cur_y = nav_get_object_y(focused);
    lv_obj_t * best = NULL;
    int best_dist = 10000;

    for(int i = 0; i < count; i++) {
        if(!candidates[i] || candidates[i] == focused) continue;
        int cand_x = nav_get_object_x(candidates[i]);
        int cand_y = nav_get_object_y(candidates[i]);

        int dx = cand_x - cur_x;
        int dy = cand_y - cur_y;
        int dist;

        switch(dir) {
            case NAV_DIR_UP:    dist = (dy < 0) ? -dy : -1; break;
            case NAV_DIR_DOWN:  dist = (dy > 0) ?  dy : -1; break;
            case NAV_DIR_LEFT:  dist = (dx < 0) ? -dx : -1; break;
            case NAV_DIR_RIGHT: dist = (dx > 0) ?  dx : -1; break;
            default: dist = -1; break;
        }

        if(dist > 0 && dist < best_dist) {
            best_dist = dist;
            best = candidates[i];
        }
    }
    return best;
}

#ifdef __cplusplus
}
#endif

#endif /*NAV_UTIL_H*/
