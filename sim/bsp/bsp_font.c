#include "bsp_font.h"
#include "simulator_disk.h"
#include <stdio.h>
#include <pthread.h>

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
bool bsp_font_lock(void) { return pthread_mutex_lock(&mutex) == 0; }
void bsp_font_unlock(void) { pthread_mutex_unlock(&mutex); }

static FILE *pack;

uint32_t bsp_font_open(bool ttf, bool fast_seek)
{
    (void)fast_seek; /* FatFs CLMT is device-only. */
    pack = fopen(ttf ? SIM_INTERNAL_DISK BSP_TTF_PATH : SIM_INTERNAL_DISK BSP_FONT_PATH, "rb");
    if(!pack) return 0;
    if(fseek(pack, 0, SEEK_END) == 0) {
        long size = ftell(pack);
        if(size > 0 && size <= UINT32_MAX) return (uint32_t)size;
    }
    bsp_font_close();
    return 0;
}

bool bsp_font_read(uint32_t offset, void *buffer, uint32_t bytes)
{
    return pack && fseek(pack, offset, SEEK_SET) == 0 && fread(buffer, 1, bytes, pack) == bytes;
}

void bsp_font_close(void)
{
    if(pack) fclose(pack);
    pack = NULL;
}
