/* Exercise the real HID class handler, persistence and reboot path without USB hardware. */
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "usb_control.h"
#include "storage.h"
#include "diskio.h"
#define ATOMCAM_USB_HOST_TEST
#define CHERRYUSB_CONFIG_H
#define USB_LOG_H
#define ATOMCAM_BUILD_ID "7a469e1_20261226-203000"
#define NEXT "7a469e1-dirty_20261226-203100"
#define BK_OK 0
#define USB_DEVICE_MODE 1
#define EF_NO_ERR 0
#define BK_LOGI(...) ((void)0)
#define BK_LOGE(...) ((void)0)
static jmp_buf reset;
static bool locked, synced, stored, sync_failure;
static usb_session_t saved;
static void bk_reboot(void) { assert(locked && synced && stored); longjmp(reset, 1); }
static int bk_usb_open(int mode) { assert(mode == 1); return 0; }
static int bk_usb_close(void) { return 0; }
static void rtos_delay_milliseconds(unsigned ms) { (void)ms; }
bool atomcam_storage_acquire(void) { assert(!locked); return locked = true; }
void atomcam_storage_release(void) { assert(locked); locked = false; }
atomcam_storage_volume_status_t atomcam_storage_volume(unsigned d, const FATFS **fs)
{ assert(locked && d == 1 && !fs); return ATOMCAM_VOLUME_MOUNTED; }
DRESULT disk_ioctl(BYTE d, BYTE cmd, void *arg)
{
    assert(locked && cmd == CTRL_SYNC && !arg);
    if (sync_failure) return RES_ERROR;
    if (d == 1) synced = true;
    return RES_OK;
}
static int easyflash_init(void) { return 0; }
static int ef_set_env_blob(const char *key, const void *src, size_t n)
{
    assert(key && n == sizeof(saved) && synced);
    memcpy(&saved, src, n);
    stored = true;
    return 0;
}
static size_t ef_get_env_blob(const char *key, void *dst, size_t n, size_t *len)
{
    assert(key && n == sizeof(saved));
    if (!stored) return 0;
    memcpy(dst, &saved, n);
    return *len = n;
}
static int ef_del_env(const char *key) { assert(key && stored); stored = false; return 0; }
#include "../ap/usb_control.c"
#include "../log_ring.h"
static log_ring_t ring;
static unsigned now, requests;
#define MB_CHNL_UART1 10
#define MB_CHNL_SET_TX_CMPL_ISR 3
typedef struct { unsigned unused; } mb_chnl_cmd_t;
typedef struct { struct { int state; } hdr; uintptr_t ack_data1, ack_data2; } mb_chnl_ack_t;
static void (*reply)(void *, mb_chnl_ack_t *);
static uint32_t rtos_get_time(void) { return now; }
static int mb_chnl_open(int id, void *arg) { assert(id == 10 && !arg && !reply); return 0; }
static int mb_chnl_ctrl(int id, int cmd, void (*cb)(void *, mb_chnl_ack_t *))
{
    assert(id == 10 && cmd == 3);
    reply = cb;
    return 0;
}
static void mb_chnl_close(int id) { assert(id == 10); }
static int mb_chnl_write(int id, mb_chnl_cmd_t *cmd)
{
    assert(id == 10 && cmd && reply);
    mb_chnl_ack_t ack = {{0}, (uintptr_t)&ring, sizeof(ring)};
    if (++requests > 1) reply(NULL, &ack);
    return 0;
}
#include "../ap/usb_log.c"
#include "usb_speed_test.h"
static struct usbd_interface *interfaces[3];
static struct usbd_endpoint *endpoints[4];
static unsigned n_interfaces, n_endpoints, writes, reads;
static uint32_t pending;
static bool busy;
void atomcam_usb_try_poll(void (*poll)(void)) { poll(); }
void atomcam_usb_register(uint8_t *d)
{
    check_usb_speeds(d, true);
    unsigned pos = 0;
    while (pos < sizeof(descriptors) && d[pos]) pos += d[pos];
    assert(pos == sizeof(descriptors) - 1 && d[20] == 100 && d[22] == 3);
    assert(d[4] == 0xef && d[5] == 2 && d[6] == 1);
    assert(!memcmp(d + 18 + 34, (uint8_t[]){8, 11, 1, 2, 2, 2, 1, 0}, 8));
    assert(d[18 + 72] == LOG_NOTIFY && d[18 + 88] == LOG_OUT && d[18 + 95] == LOG_IN);
    n_interfaces = n_endpoints = 0;
}
void usbd_add_endpoint(struct usbd_endpoint *ep)
{
    assert(n_endpoints < 4);
    endpoints[n_endpoints++] = ep;
}
void usbd_add_interface(struct usbd_interface *iface)
{
    assert(n_interfaces < 3);
    interfaces[n_interfaces++] = iface;
}
int usbd_ep_start_read(uint8_t ep, uint8_t *buf, uint32_t n)
{
    assert(ep == LOG_OUT && buf && n == 512);
    ++reads;
    return 0;
}
int usbd_ep_start_write(uint8_t ep, const uint8_t *buf, uint32_t n)
{
    assert(ep == LOG_IN && buf == tx && n && n <= 512 && n % 64);
    assert(!pending);
    if (busy) return -3;
    pending = n;
    ++writes;
    return 0;
}
static void finish_tx(void)
{
    assert(pending);
    endpoints[3]->ep_cb(LOG_IN, pending);
    pending = 0;
}
static void check_log(void)
{
    assert(n_interfaces == 3 && interfaces[0] == &intf && interfaces[2] != interfaces[1]);
    assert(n_endpoints == 4 && endpoints[0] == &input && endpoints[1]->ep_addr == LOG_NOTIFY);
    assert(endpoints[2]->ep_addr == LOG_OUT && endpoints[3]->ep_addr == LOG_IN);
    struct usbd_interface *comm = interfaces[1];
    uint8_t coding[7] = {0}, *buf = coding;
    uint32_t len = 7;
    struct usb_setup_packet setup = {0xa1, 0x21, 0, 1, 7};
    assert(!comm->class_interface_handler(&setup, &buf, &len) && len == 7 && coding[1] == 0xc2);
    coding[1] = 0x96;
    setup = (struct usb_setup_packet){0x21, 0x20, 0, 1, 6};
    assert(comm->class_interface_handler(&setup, &buf, &len) < 0);
    setup.wLength = 7;
    assert(!comm->class_interface_handler(&setup, &buf, &len) && !len);
    setup = (struct usb_setup_packet){0xa1, 0x21, 0, 1, 7};
    coding[1] = 0;
    assert(!comm->class_interface_handler(&setup, &buf, &len) && coding[1] == 0x96);

    uint8_t sample[512];
    for (unsigned i = 0; i < sizeof(sample); ++i) sample[i] = i;
    log_ring_append(&ring, sample, sizeof(sample));
    usb_control_poll(false);
    usb_control_poll(false);
    assert(requests == 1 && !log_source);
    now = 1000;
    usb_control_poll(false);
    assert(requests == 2 && log_source == &ring);
    comm->notify_handler(USBD_EVENT_CONFIGURED, NULL);
    endpoints[2]->ep_cb(LOG_OUT, 12);
    usb_control_poll(false);
    assert(reads == 2 && !writes); /* not open yet */
    setup = (struct usb_setup_packet){0x21, 0x22, 3, 1, 0};
    assert(!comm->class_interface_handler(&setup, &buf, &len));
    busy = true;
    usb_control_poll(false);
    assert(!writes && !cursor);
    busy = false;
    usb_control_poll(false);
    assert(pending == 511 && !memcmp(tx, sample, pending));
    log_ring_append(&ring, sample, 63);
    usb_control_poll(false);
    assert(writes == 1 && !memcmp(tx, sample, pending));
    finish_tx();
    comm->notify_handler(USBD_EVENT_SUSPEND, NULL);
    usb_control_poll(false);
    assert(!pending);
    comm->notify_handler(USBD_EVENT_RESUME, NULL);
    usb_control_poll(false);
    assert(pending == 63 && tx[0] == 255 && !memcmp(tx + 1, sample, 62));
    comm->notify_handler(USBD_EVENT_RESET, NULL);
    pending = 0;
    comm->notify_handler(USBD_EVENT_CONFIGURED, NULL);
    usb_control_poll(false);
    assert(!pending);
    assert(!comm->class_interface_handler(&setup, &buf, &len));
    usb_control_poll(false);
    assert(pending == 63 && tx[0] == 255); /* retry aborted IN */
    finish_tx();
    usb_control_poll(false);
    assert(pending == 1 && tx[0] == 62);
    finish_tx();
    setup.wValue = 0;
    assert(!comm->class_interface_handler(&setup, &buf, &len));
    log_ring_append(&ring, sample, 1);
    usb_control_poll(false);
    assert(!pending);
}

static void check_ring(void)
{
    log_ring_t r = {0};
    uint8_t src[sizeof(r.bytes) + 7], dst[sizeof(r.bytes)];
    for (unsigned i = 0; i < sizeof(src); ++i) src[i] = i;
    uint32_t pos = 0;
    log_ring_append(&r, src, sizeof(src));
    uint32_t n = log_ring_peek(&r, &pos, dst, sizeof(dst));
    assert(pos == 7 && n == sizeof(dst) - 7);
    pos += n;
    assert(log_ring_peek(&r, &pos, dst + n, 7) == 7);
    assert(!memcmp(dst, src + 7, sizeof(dst)));
    pos = 7;
    r.reserved++; /* writer started overwriting our oldest byte */
    assert(!log_ring_peek(&r, &pos, dst, sizeof(dst)));
    pos = r.reserved = r.published = UINT32_MAX - 1;
    log_ring_append(&r, src, 5);
    assert(log_ring_peek(&r, &pos, dst, sizeof(dst)) == 2);
    pos += 2;
    assert(log_ring_peek(&r, &pos, dst + 2, 3) == 3 && !memcmp(src, dst, 5));
}
static int send(unsigned cmd, const char *target)
{
    struct usb_setup_packet setup = {0x21, 9, 0x300, 0, 48};
    uint8_t payload[48] = "ACM2", *buf = payload;
    uint32_t len = 48;
    payload[4] = cmd;
    strcpy((char *)payload + 5, target);
    return control(&setup, &buf, &len);
}
int main(void)
{
    check_ring();
    assert(!usb_control_boot().mode && usb_control_open());
    check_log();
    assert(!usb_control_connected());
    intf.notify_handler(USBD_EVENT_CONFIGURED, NULL);
    assert(usb_control_connected());
    intf.notify_handler(USBD_EVENT_SUSPEND, NULL);
    assert(!usb_control_connected());
    intf.notify_handler(USBD_EVENT_RESUME, NULL);
    assert(usb_control_connected());
    intf.notify_handler(USBD_EVENT_DISCONNECTED, NULL);
    assert(!usb_control_connected());
    assert(send(1, NEXT) < 0);
    usb_control_poll(true);
    uint8_t payload[49], *buf = payload;
    uint32_t len = 49;
    struct usb_setup_packet setup = {0xa1, 1, 0x300, 0, 49};
    assert(!control(&setup, &buf, &len) && len == 48 && !memcmp(buf, "ACM2\1" ATOMCAM_BUILD_ID, 6 + strlen(ATOMCAM_BUILD_ID)));
    assert(send(1, "bad") < 0 && send(1, ATOMCAM_BUILD_ID) < 0 && send(3, NEXT) < 0);
    assert(usb_control_sleep_close() && !opened && send(1, NEXT) < 0);
    assert(usb_control_open());
    usb_control_poll(true);
    assert(!send(1, NEXT) && !stored && send(2, "") < 0);
    assert(!usb_control_sleep_close() && opened);
    if (!setjmp(reset)) { usb_control_poll(true); assert(0); }
    locked = false;
    usb_session_t s = usb_control_boot();
    assert(s.mode == USB_REMOTE_OTA && !strcmp(s.target, NEXT) && !usb_control_boot().mode);
    assert(usb_control_open());
    usb_control_poll(true);
    assert(!send(2, ""));
    sync_failure = true;
    usb_control_poll(true);
    assert(!locked && !stored && state == ERROR_STATE);
    puts("USB HID + CDC ACM log tests passed");
}
