#ifndef VIDEO_STATUS_FORMAT_H
#define VIDEO_STATUS_FORMAT_H
#include <stdio.h>
#include <math.h>

static inline void video_format_time(char *out, size_t size, double seconds)
{
    if(!isfinite(seconds) || seconds < 0 || seconds > 359999999.0) {
        snprintf(out, size, "--:--");
        return;
    }
    unsigned long s = (unsigned long)seconds;
    if(s >= 3600) snprintf(out, size, "%02lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, size, "%02lu:%02lu", s / 60, s % 60);
}
#endif
