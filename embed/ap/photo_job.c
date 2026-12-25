#include "photo_job.h"

#include <os/os.h>
#include "app_config.h"

static enum { IDLE, WRITING, SAVED, FAILED } state;
static bsp_camera_frame_t pending;
static int pending_preference;

static void save_worker(beken_thread_arg_t arg)
{
    (void)arg;
    /* Pairs with submit's publication of the owned frame. */
    int result = -1;
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) == WRITING) {
        result = atomcam_photo_save_on(&pending, pending_preference);
        bsp_camera_free(&pending);
    }
    __atomic_store_n(&state, result == 0 ? SAVED : FAILED, __ATOMIC_RELEASE);
    rtos_delete_thread(NULL);
}

bool atomcam_photo_submit(bsp_camera_frame_t *frame)
{
    if (!frame || !frame->data || __atomic_load_n(&state, __ATOMIC_ACQUIRE) != IDLE) return false;
    pending = *frame;
    pending_preference = app_config.media_storage;
    __atomic_store_n(&state, WRITING, __ATOMIC_RELEASE);
    if (rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "atomcam_photo",
                           save_worker, 6144, NULL) != BK_OK) {
        pending = (bsp_camera_frame_t){0};
        __atomic_store_n(&state, IDLE, __ATOMIC_RELAXED);
        return false;
    }
    *frame = (bsp_camera_frame_t){0};
    return true;
}

int atomcam_photo_poll(void)
{
    unsigned result = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
    if (result == WRITING) return 0;
    __atomic_store_n(&state, IDLE, __ATOMIC_RELAXED);
    return result == SAVED ? 1 : -1;
}

void atomcam_photo_drain(void)
{
    while (atomcam_photo_poll() == 0) rtos_delay_milliseconds(10);
}
