/* RAM-only USB bulk source/sink. No storage, filesystem or OTA commands. */
#include "usb_bench.h"
#include "usb_speed.h"
#ifndef ATOMCAM_USB_HOST_TEST
#include <os/os.h>
#include <components/usb.h>
#endif

#define EP_IN  0x81
#define EP_OUT 0x02
static uint8_t descriptors[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0, 0, 0, 0x1209, 0x0003, 0x0100, 1),
    USB_CONFIG_DESCRIPTOR_INIT(32, 1, 1, USB_CONFIG_BUS_POWERED, 500),
    9,4,0,0,2,0xff,0,0,0,
    7,5,EP_OUT,2,64,0,0,
    7,5,EP_IN,2,64,0,0,
    ATOMCAM_USB_QUALIFIER,
    USB_LANGID_INIT(1033),
    16,3,'A',0,'t',0,'o',0,'m',0,'C',0,'a',0,'m',0,
    18,3,'H',0,'S',0,' ',0,'B',0,'e',0,'n',0,'c',0,'h',0,
    26,3,'7',0,'2',0,'5',0,'8',0,'0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'1',0,
    0
};

static uint8_t source[2048] __attribute__((aligned(4)));
static uint8_t sink[2048] __attribute__((aligned(4)));
static enum { WAITING, FS, HS, FAILED } link_state;
static uint32_t sent, received, last_sent, last_received, last_ms;
static bool registered;

/* Rearm from the endpoint callback, not the LVGL polling loop. Only the
 * USB ISR writes the counters while the port is open. */
static void complete(uint8_t ep, uint32_t bytes)
{
    int state = __atomic_load_n(&link_state, __ATOMIC_RELAXED);
    if (state != FS && state != HS) return;
    int rc;
    if (ep == EP_IN) {
        __atomic_fetch_add(&sent, bytes, __ATOMIC_RELAXED);
        rc = usbd_ep_start_write(ep, source, sizeof(source));
    } else {
        __atomic_fetch_add(&received, bytes, __ATOMIC_RELAXED);
        rc = usbd_ep_start_read(ep, sink, sizeof(sink));
    }
    if (rc) __atomic_store_n(&link_state, FAILED, __ATOMIC_RELAXED);
}

static void notify(uint8_t event, void *arg)
{
    (void)arg;
    if (event == USBD_EVENT_CONFIGURED) {
        __atomic_store_n(&link_state, atomcam_usb_high_speed() ? HS : FS, __ATOMIC_RELAXED);
        complete(EP_OUT, 0);
        complete(EP_IN, 0);
    } else if (event == USBD_EVENT_RESET || event == USBD_EVENT_DISCONNECTED || event == USBD_EVENT_ERROR) {
        __atomic_store_n(&link_state, event == USBD_EVENT_ERROR ? FAILED : WAITING, __ATOMIC_RELAXED);
    }
}

static struct usbd_interface intf = {.notify_handler = notify};
static struct usbd_endpoint in = {.ep_addr = EP_IN, .ep_cb = complete};
static struct usbd_endpoint out = {.ep_addr = EP_OUT, .ep_cb = complete};

bool usb_bench_open(void)
{
    if (!registered) {
        for (unsigned i = 0; i < sizeof(source); ++i) source[i] = (uint8_t)i;
        atomcam_usb_register(descriptors);
        usbd_add_interface(&intf);
        usbd_add_endpoint(&in);
        usbd_add_endpoint(&out);
        registered = true;
    }
    sent = received = last_sent = last_received = 0;
    last_ms = rtos_get_time();
    link_state = WAITING;
    return bk_usb_open(USB_DEVICE_MODE) == BK_OK;
}

bool usb_bench_close(void)
{
    if (bk_usb_close() != BK_OK) return false;
    registered = false;
    rtos_delay_milliseconds(200);
    return true;
}

static unsigned rate(uint32_t bytes, uint32_t ms)
{
    return (uint64_t)bytes * 10000 / ms / (1024 * 1024);
}

bool usb_bench_sample(uint32_t now, usb_bench_sample_t *sample)
{
    uint32_t ms = now - last_ms;
    if (ms < 500) return false;
    static const char *const names[] = {"Wait", "FS", "HS", "Error"};
    sample->link = names[__atomic_load_n(&link_state, __ATOMIC_RELAXED)];
    uint32_t tx = __atomic_load_n(&sent, __ATOMIC_RELAXED);
    uint32_t rx = __atomic_load_n(&received, __ATOMIC_RELAXED);
    sample->in_tenths = rate(tx - last_sent, ms);
    sample->out_tenths = rate(rx - last_received, ms);
    last_sent = tx;
    last_received = rx;
    last_ms = now;
    return true;
}
