/**
 * @file camera.h
 *
 * Camera interface for V4L2 capture
 */

#ifndef CAMERA_H
#define CAMERA_H

#ifdef __cplusplus
extern "C" {
#endif

/*********************
 *      INCLUDES
 *********************/
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/*********************
 *      DEFINES
 *********************/

/**********************
 *      TYPEDEFS
 **********************/
typedef struct {
    int width;
    int height;
    uint8_t * data;
    size_t size;
} camera_frame_t;

typedef void (*camera_frame_cb_t)(camera_frame_t * frame, void * user_data);

/**********************
 * GLOBAL PROTOTYPES
 **********************/

/**
 * Initialize camera
 * @param device path to video device (e.g., /dev/video0)
 * @param width desired width, or 0 with height 0 for maximum decodable size
 * @param height desired height, or 0 for maximum decodable size
 * @return 0 on success, -1 on error
 */
int camera_init(const char * device, int width, int height);

/**
 * Deinitialize camera
 */
void camera_deinit(void);

/**
 * Start capturing frames
 * @param cb callback for each frame
 * @param user_data user data passed to callback
 * @return 0 on success, -1 on error
 */
int camera_start(camera_frame_cb_t cb, void * user_data);

/**
 * Stop capturing
 */
void camera_stop(void);

/**
 * Capture a single frame
 * @param frame output frame structure
 * @return 0 on success, -1 on error
 */
int camera_capture_frame(camera_frame_t * frame);

/**
 * Free frame data
 * @param frame the frame to free
 */
void camera_free_frame(camera_frame_t * frame);

/**
 * Check if camera is initialized
 * @return true if initialized
 */
bool camera_is_ready(void);

/**
 * Get the actual camera width after format negotiation
 * @return width in pixels, or 0 if not initialized
 */
int camera_get_width(void);

/**
 * Get the actual camera height after format negotiation
 * @return height in pixels, or 0 if not initialized
 */
int camera_get_height(void);

#ifdef __cplusplus
}
#endif

#endif /*CAMERA_H*/
