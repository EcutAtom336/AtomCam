#pragma once
#include <components/cherryusb/usbd_core.h>

/* Standalone MSC and HS Bench use per-interface classes. */
#define ATOMCAM_USB_QUALIFIER \
    10, USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER, 0, 2, 0, 0, 0, 64, 1, 0

bool atomcam_usb_high_speed(void);
void atomcam_usb_register(uint8_t *descriptors);
void atomcam_usb_try_poll(void (*poll)(void));

/* CherryUSB walks the entire registered list when opening endpoints, so a
 * second configuration tree would open the other speed's endpoints too.
 * Present one view for the lifetime of each EP0 transfer. A new SETUP ends
 * the previous transfer and restores the live view for SET_CONFIGURATION. */
static inline void atomcam_usb_select_speed(uint8_t *descriptors, const uint8_t *setup, bool high)
{
    bool other = setup[0] == 0x80 && setup[1] == USB_REQUEST_GET_DESCRIPTOR &&
                 setup[3] == USB_DESCRIPTOR_TYPE_OTHER_SPEED;
    uint8_t *cfg = descriptors + USB_SIZEOF_DEVICE_DESC;
    cfg[1] = other ? USB_DESCRIPTOR_TYPE_OTHER_SPEED : USB_DESCRIPTOR_TYPE_CONFIGURATION;
    if (other) high = !high;
    uint8_t *end = cfg + (cfg[2] | (cfg[3] << 8));
    for (uint8_t *p = cfg; p < end; p += p[0]) {
        if (p[1] != USB_DESCRIPTOR_TYPE_ENDPOINT) continue;
        if (p[3] == USB_ENDPOINT_TYPE_BULK) {
            p[4] = high ? 0 : 64;
            p[5] = high ? 2 : 0;
        } else if (p[3] == USB_ENDPOINT_TYPE_INTERRUPT) {
            p[6] = high ? 7 : 8; /* 2^(7-1) microframes = 8 ms */
        }
    }
}
