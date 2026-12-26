#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Run on the boot UI task while it owns the raw disks. */
bool atomcam_usb_start(unsigned luns);
void atomcam_usb_service(uint32_t wait_ms);
bool atomcam_usb_ejected(void);
bool atomcam_usb_return_to_hid(void);
bool atomcam_usb_stop(void);
