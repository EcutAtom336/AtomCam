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
#include "usb_speed_test.h"
void atomcam_usb_register(uint8_t *d)
{
    check_usb_speeds(d, true);
    unsigned pos = 0;
    while (pos < sizeof(descriptors) && d[pos]) pos += d[pos];
    assert(pos == sizeof(descriptors) - 1 && d[20] == 34);
}
void usbd_add_endpoint(struct usbd_endpoint *ep) { assert(ep->ep_addr == 0x81); }
void usbd_add_interface(struct usbd_interface *iface) { assert(iface == &intf); }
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
    assert(!usb_control_boot().mode && usb_control_open());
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
    puts("USB HID control tests passed");
}
