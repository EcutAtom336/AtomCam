/* Compile the SDK device port with HS negotiation enabled for this AP only. */
#define CONFIG_USB_HS 1
#include "usb_speed.h"

static void atomcam_usb_setup(uint8_t *setup);
#define usbd_event_ep0_setup_complete_handler atomcam_usb_setup
#include "usb_dc_beken_musb_mhdrc.c"
#undef usbd_event_ep0_setup_complete_handler

static uint8_t *active_descriptors;

void atomcam_usb_register(uint8_t *descriptors)
{
    active_descriptors = descriptors;
    usbd_desc_register(descriptors);
}

bool atomcam_usb_high_speed(void)
{
    /* HSMODE reflects negotiation, unlike HSENAB. Sample after reset/chirp. */
    return (HWREGB(USB_BASE + MUSB_POWER_OFFSET) & USB_POWER_HSMODE) != 0;
}

static void atomcam_usb_setup(uint8_t *setup)
{
    if (active_descriptors) atomcam_usb_select_speed(active_descriptors, setup, atomcam_usb_high_speed());
    usbd_event_ep0_setup_complete_handler(setup);
}
