#ifndef BSP_SYSTEM_H
#define BSP_SYSTEM_H

#ifdef __cplusplus
extern "C" {
#endif

#ifdef ATOMCAM_EMBEDDED
/* Called on the UI task after the long Home shutter press is released. */
void bsp_system_request_sleep(void);
void bsp_system_request_reboot(void);
#else
void bsp_system_home_back(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
