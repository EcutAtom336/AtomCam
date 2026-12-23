#include "bsp_system.h"
#include <SDL.h>

void bsp_system_home_back(void)
{
    /* Let the main loop unwind the application and its BSP resources. */
    SDL_Event event = { .type = SDL_QUIT };
    SDL_PushEvent(&event);
}
