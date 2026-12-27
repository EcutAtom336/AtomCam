#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#define ATOMCAM_USB_HOST_TEST
#define CHERRYUSB_CONFIG_H
#define USB_LOG_H
#define BK_OK 0
#define USB_DEVICE_MODE 1
static unsigned opens, registrations, reads, writes;
static bool high = true, fail;
static int bk_usb_open(int mode) { assert(mode == USB_DEVICE_MODE); return opens++ ? 0 : -1; }
static int bk_usb_close(void) { return 0; }
static uint32_t rtos_get_time(void) { return 0; }
static void rtos_delay_milliseconds(unsigned ms) { assert(ms == 200); }
#include "../ap/usb_bench.c"
#include "usb_speed_test.h"

bool atomcam_usb_high_speed(void) { return high; }
void atomcam_usb_register(uint8_t *d)
{
    registrations++;
    check_usb_speeds(d, false);
    unsigned pos = 0;
    while (pos < sizeof(descriptors) && d[pos]) pos += d[pos];
    assert(pos == sizeof(descriptors) - 1);
}
void usbd_add_interface(struct usbd_interface *i) { assert(i == &intf); }
void usbd_add_endpoint(struct usbd_endpoint *e) { assert(e == &in || e == &out); }
int usbd_ep_start_write(uint8_t ep, const uint8_t *buf, uint32_t n)
{
    assert(ep == EP_IN && buf == source && n == sizeof(source));
    writes++;
    return 0;
}
int usbd_ep_start_read(uint8_t ep, uint8_t *buf, uint32_t n)
{
    assert(ep == EP_OUT && buf == sink && n == sizeof(sink));
    reads++;
    return fail ? -1 : 0;
}
int main(void)
{
    usb_bench_sample_t s;
    assert(!usb_bench_open() && usb_bench_open() && registrations == 1);
    for (unsigned i = 0; i < sizeof(source); ++i) assert(source[i] == (uint8_t)i);
    notify(USBD_EVENT_CONFIGURED, NULL);
    assert(reads == 1 && writes == 1);
    for (unsigned i = 0; i < 512; ++i) {
        complete(EP_IN, sizeof(source));
        if (i < 256) complete(EP_OUT, sizeof(sink));
    }
    assert(reads == 257 && writes == 513);
    assert(!usb_bench_sample(499, &s) && usb_bench_sample(500, &s));
    assert(!strcmp(s.link, "HS") && s.in_tenths == 20 && s.out_tenths == 10);
    notify(USBD_EVENT_RESET, NULL);
    complete(EP_IN, sizeof(source));
    assert(usb_bench_sample(1000, &s) && !strcmp(s.link, "Wait") && !s.in_tenths && !s.out_tenths);
    high = false;
    notify(USBD_EVENT_CONFIGURED, NULL);
    assert(usb_bench_sample(1500, &s) && !strcmp(s.link, "FS"));
    fail = true;
    complete(EP_OUT, sizeof(sink));
    assert(usb_bench_sample(2000, &s) && !strcmp(s.link, "Error"));
    assert(usb_bench_close() && usb_bench_open() && registrations == 2 && usb_bench_close());
    puts("USB benchmark tests passed");
}
