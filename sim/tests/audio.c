#define _POSIX_C_SOURCE 200809L
#include "bsp_audio.h"
#include "simulator_disk.h"
#include <stdio.h>
#include <time.h>

int simulator_external_available(void) { return 0; }

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (0)

int main(void)
{
    char paths[8][BSP_AUDIO_PATH_SIZE];
    const char *names[] = {"1.Mp3", "2.OGG", "3.wav", "4.FlAc"};
    CHECK(bsp_audio_list(paths, 8) == 4);
    for (int i = 0; i < 4; ++i) {
        CHECK(strcmp(strrchr(paths[i], '/') + 1, names[i]) == 0);
        CHECK(bsp_audio_play(paths[i], 25) == 0);
        double pos = 0, dur = 0;
        for (int j = 0; j < 100 && (dur == 0 || pos < 0.4); ++j) {
            nanosleep(&(struct timespec){.tv_nsec = 50000000}, NULL);
            CHECK(bsp_audio_get_progress(&pos, &dur));
        }
        CHECK(dur > 2.9 && dur < 3.2);
        CHECK(bsp_audio_pause(true) == 0);
        CHECK(bsp_audio_seek(1) == 0);
        CHECK(bsp_audio_get_progress(&pos, &dur) && pos >= 1);
        CHECK(bsp_audio_pause(false) == 0);
        bsp_audio_stop();
        CHECK(!bsp_audio_is_playing());
    }
    return 0;
}
