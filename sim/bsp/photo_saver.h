/**
 * @file photo_saver.h
 *
 * Photo saving interface with callback support
 */

#ifndef PHOTO_SAVER_H
#define PHOTO_SAVER_H

#ifdef __cplusplus
extern "C" {
#endif

/*********************
 *      INCLUDES
 *********************/
#include <stdint.h>
#include <stdbool.h>
#include "camera.h"

/*********************
 *      DEFINES
 *********************/

/**********************
 *      TYPEDEFS
 **********************/
typedef struct {
    const char * filename;
    camera_frame_t * frame;
    bool success;
} photo_save_event_t;

typedef void (*photo_save_cb_t)(photo_save_event_t * event, void * user_data);

/**********************
 * GLOBAL PROTOTYPES
 **********************/

/**
 * Initialize photo saver
 * @param output_dir directory to save photos (default: ./photo/)
 * @return 0 on success, -1 on error
 */
int photo_saver_init(const char * output_dir);

/**
 * Deinitialize photo saver
 */
void photo_saver_deinit(void);

/**
 * Set save callback
 * @param cb callback function
 * @param user_data user data passed to callback
 */
void photo_saver_set_callback(photo_save_cb_t cb, void * user_data);

/**
 * Save a frame as JPEG
 * @param frame the frame to save
 * @return 0 on success, -1 on error
 */
int photo_save_frame(camera_frame_t * frame);

/**
 * Save a frame as JPEG with custom filename
 * @param frame the frame to save
 * @param filename custom filename (NULL for auto-generated)
 * @return 0 on success, -1 on error
 */
int photo_save_frame_with_name(camera_frame_t * frame, const char * filename);

/**
 * Get current output directory
 * @return output directory path
 */
const char * photo_saver_get_output_dir(void);

#ifdef __cplusplus
}
#endif

#endif /*PHOTO_SAVER_H*/
