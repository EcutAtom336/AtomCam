/* Compile the SDK device port with HS negotiation enabled for this AP only. */
#define CONFIG_USB_HS 1
#include "usb_speed.h"
#include <driver/int.h>
#include <os/os.h>
#include "spinlock.h"

static void atomcam_usb_setup(uint8_t *setup);
static void atomcam_usb_irq(void);
#define bk_int_isr_register(src, isr, arg) bk_int_isr_register(src, atomcam_usb_irq, arg)
#define usbd_event_ep0_setup_complete_handler atomcam_usb_setup
#include "usb_dc_beken_musb_mhdrc.c"
#undef usbd_event_ep0_setup_complete_handler
#undef bk_int_isr_register

/* MUSB uses a shared endpoint index register. The UI task can run on
 * either AP core; masking its local IRQ alone cannot exclude the USB ISR. */
static SPINLOCK_SECTION volatile spinlock_t port_lock = SPIN_LOCK_INIT;

static void atomcam_usb_irq(void)
{
    spin_lock(&port_lock);
    USBD_IRQHandler();
    spin_unlock(&port_lock);
}

void atomcam_usb_try_poll(void (*poll)(void))
{
    uint32_t flags = rtos_disable_int();
    if (spin_trylock(&port_lock)) {
        poll(); /* bounded, no OS calls */
        spin_unlock(&port_lock);
    }
    rtos_enable_int(flags);
}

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
