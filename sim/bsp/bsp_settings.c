#include "bsp_settings.h"
#include "simulator_disk.h"

#include <stdio.h>
#include <time.h>

#define CONFIG_FILE SIM_INTERNAL_DISK "/app_config.txt"

int bsp_settings_read(char *buf, size_t cap)
{
    FILE *fp;
    size_t n;
    int failed;

    if(!buf || cap == 0) return -1;
    buf[0] = '\0';
    fp = fopen(CONFIG_FILE, "rb");
    if(!fp) return -1;
    n = fread(buf, 1, cap - 1, fp);
    failed = ferror(fp) || (n == cap - 1 && fgetc(fp) != EOF) || ferror(fp);
    if(fclose(fp) != 0) failed = 1;
    if(failed) {
        buf[0] = '\0';
        return -1;
    }
    buf[n] = '\0';
    return 0;
}

int bsp_settings_write(const char *data, size_t len)
{
    FILE *fp;
    int failed;

    if(!data) return -1;
    fp = fopen(CONFIG_FILE, "wb");
    if(!fp) return -1;
    failed = fwrite(data, 1, len, fp) != len;
    if(fclose(fp) != 0) failed = 1;
    return failed ? -1 : 0;
}

int bsp_clock_get_time(int *hour, int *minute)
{
    time_t now;
    struct tm *info;

    if(!hour || !minute) return -1;
    now = time(NULL);
    if(now == (time_t)-1) return -1;
    info = localtime(&now);
    if(!info) return -1;
    *hour = info->tm_hour;
    *minute = info->tm_min;
    return 0;
}
