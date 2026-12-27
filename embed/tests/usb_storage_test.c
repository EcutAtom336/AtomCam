/* Host-side transport test with real CherryUSB protocol definitions and
 * fake endpoint completions, RTOS queue and two independent RAM disks. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#define ATOMCAM_USB_HOST_TEST
#define CHERRYUSB_CONFIG_H
#define USB_LOG_H
#define BK_OK 0
#define BEKEN_NO_WAIT 0
#define USB_DEVICE_MODE 1
typedef void *beken_queue_t;
static int rtos_init_queue(void **q, const char *name, unsigned size, unsigned depth);
static void rtos_reset_queue(void **q);
static int rtos_push_to_queue(void **q, void *item, unsigned wait);
static int rtos_pop_from_queue(void **q, void *item, unsigned wait);
static int bk_usb_open(int mode) { assert(mode == USB_DEVICE_MODE); return 0; }
static int bk_usb_close(void) { return 0; }
static uint32_t now;
static uint32_t rtos_get_time(void) { return now; }
#include "../ap/usb_storage.c"

static usb_event_t queue[8];
static unsigned head, tail, stalls, writes, syncs;
static uint8_t ram[2][16 * BLOCK];
static bool removed, write_error, sync_error;
static int rtos_init_queue(void **q, const char *name, unsigned size, unsigned depth)
{
    assert(name && size == sizeof(queue[0]) && depth == 8);
    *q = queue;
    return 0;
}
static void rtos_reset_queue(void **q) { assert(*q); head = tail = 0; }
static int rtos_push_to_queue(void **q, void *item, unsigned wait)
{
    assert(*q && !wait && tail - head < 8);
    queue[tail++ % 8] = *(usb_event_t *)item;
    return 0;
}
static int rtos_pop_from_queue(void **q, void *item, unsigned wait)
{
    assert(*q && !wait);
    if (head == tail) return -1;
    *(usb_event_t *)item = queue[head++ % 8];
    return 0;
}
#include "usb_speed_test.h"
void atomcam_usb_register(uint8_t *d)
{
    check_usb_speeds(d, false);
    unsigned i = 0;
    while (i < sizeof(descriptors) && d[i]) i += d[i];
    assert(i == sizeof(descriptors) - 1);
}
void usbd_add_endpoint(struct usbd_endpoint *ep) { assert(ep->ep_cb == complete); }
void usbd_add_interface(struct usbd_interface *iface) { assert(iface == &intf); }
int usbd_ep_set_stall(uint8_t ep) { assert(ep == EP_IN || ep == EP_OUT); stalls++; return 0; }
int usbd_ep_start_read(uint8_t ep, uint8_t *buf, uint32_t size)
{
    assert(ep == EP_OUT && buf == data && size <= sizeof(data));
    return 0;
}
int usbd_ep_start_write(uint8_t ep, const uint8_t *buf, uint32_t size)
{
    assert(ep == EP_IN && size == chunk && (buf == data || buf == (uint8_t *)&csw));
    return 0;
}
DSTATUS disk_status(BYTE d) { return d && removed ? STA_NOINIT : 0; }
DRESULT disk_ioctl(BYTE d, BYTE cmd, void *p)
{
    if (disk_status(d)) return RES_NOTRDY;
    if (cmd == GET_SECTOR_COUNT) *(LBA_t *)p = 16 - d;
    else { assert(cmd == CTRL_SYNC); syncs++; if (sync_error) return RES_ERROR; }
    return RES_OK;
}
DRESULT disk_read(BYTE d, BYTE *p, LBA_t lba, UINT n)
{
    assert(d < 2 && lba + n <= 16u - d);
    memcpy(p, ram[d] + lba * BLOCK, n * BLOCK);
    return RES_OK;
}
DRESULT disk_write(BYTE d, const BYTE *p, LBA_t lba, UINT n)
{
    assert(d < 2 && lba + n <= 16u - d);
    if (write_error) return RES_ERROR;
    writes++;
    memcpy(ram[d] + lba * BLOCK, p, n * BLOCK);
    return RES_OK;
}
static void done(uint8_t ep) { complete(ep, chunk); atomcam_usb_service(0); }
static void issue(unsigned lun, unsigned op, uint32_t lba, unsigned n)
{
    assert(phase == COMMAND);
    struct CBW cmd = {MSC_CBW_Signature, 123, n * BLOCK, op == SCSI_CMD_READ10 ? 128 : 0, lun, 10, {op}};
    SET_BE32(cmd.CB + 2, lba);
    SET_BE16(cmd.CB + 7, n);
    memcpy(data, &cmd, sizeof(cmd));
    done(EP_OUT);
}
static void status(unsigned code)
{
    assert(phase == STATUS && csw.bStatus == code && csw.dTag == 123);
    done(EP_IN);
}
int main(void)
{
    for (unsigned luns = 1; luns <= 2; luns++) {
        assert(atomcam_usb_start(luns));
        uint8_t *p = NULL;
        uint32_t len = 0;
        struct usb_setup_packet setup = {.bmRequestType = 0xa1, .bRequest = MSC_REQUEST_GET_MAX_LUN, .wLength = 1};
        assert(!control(&setup, &p, &len) && len == 1 && *p == luns - 1);
        notify(USBD_EVENT_CONFIGURED, NULL);
        atomcam_usb_service(0);
        if (luns == 1) assert(atomcam_usb_stop());
    }
    for (unsigned lun = 0; lun < 2; lun++) {
        struct CBW cmd = {MSC_CBW_Signature, 123, 8, 128, lun, 10, {SCSI_CMD_READCAPACITY10}};
        memcpy(data, &cmd, sizeof(cmd)); done(EP_OUT);
        assert(phase == REPLY && GET_BE32(data) == 15u - lun && GET_BE32(data + 4) == BLOCK);
        done(EP_IN); status(0);
    }
    issue(1, SCSI_CMD_WRITE10, 2, 9);
    assert(phase == WRITE_BLOCKS && chunk == 8 * BLOCK);
    memset(data, 42, chunk); done(EP_OUT);
    assert(chunk == BLOCK);
    memset(data, 43, chunk); done(EP_OUT); status(0);
    assert(writes == 2 && syncs == 1 && ram[0][2 * BLOCK] == 0);
    issue(1, SCSI_CMD_READ10, 2, 9);
    assert(phase == READ_BLOCKS && data[0] == 42); done(EP_IN);
    assert(data[0] == 43); done(EP_IN); status(0);
    issue(1, SCSI_CMD_WRITE10, 14, 2); status(1);
    issue(0, SCSI_CMD_WRITE10, UINT32_MAX, 2); status(1);
    assert(stalls == 2 && writes == 2);
    write_error = true;
    issue(0, SCSI_CMD_WRITE10, 1, 1); done(EP_OUT); status(1);
    write_error = false;
    removed = true;
    issue(1, SCSI_CMD_TESTUNITREADY, 0, 0); status(1);
    issue(0, SCSI_CMD_TESTUNITREADY, 0, 0); status(0);
    removed = false;
    issue(1, SCSI_CMD_STARTSTOPUNIT, 2 << 8, 0); status(0);
    issue(1, SCSI_CMD_TESTUNITREADY, 0, 0); status(1);
    issue(0, SCSI_CMD_WRITE10, 1, 1);
    complete(EP_OUT, BLOCK);
    notify(USBD_EVENT_RESET, NULL);
    notify(USBD_EVENT_CONFIGURED, NULL);
    atomcam_usb_service(0); atomcam_usb_service(0);
    assert(phase == COMMAND && writes == 2);
    assert(!atomcam_usb_ejected()); /* TF ejection cannot finish an OTA session. */
    sync_error = true;
    issue(0, SCSI_CMD_STARTSTOPUNIT, 2 << 8, 0); status(1);
    assert(!atomcam_usb_ejected());
    sync_error = false;
    issue(0, SCSI_CMD_SYNCHCACHE10, 0, 0); status(0);
    assert(!atomcam_usb_ejected());
    issue(0, SCSI_CMD_STARTSTOPUNIT, 2 << 8, 0);
    assert(!atomcam_usb_ejected());
    status(0);
    assert(atomcam_usb_ejected());
    assert(!atomcam_usb_stop());
    now += 1000;
    assert(atomcam_usb_stop());
    assert(!atomcam_usb_return_to_hid());
    assert(atomcam_usb_start(1));
    notify(USBD_EVENT_CONFIGURED, NULL);
    atomcam_usb_service(0);
    assert(!atomcam_usb_ejected() && !atomcam_usb_return_to_hid());
    issue(0, SCSI_CMD_STARTSTOPUNIT, (2 << 8) | 0x80, 0);
    assert(!atomcam_usb_return_to_hid());
    status(0);
    assert(atomcam_usb_return_to_hid() && atomcam_usb_ejected());
    assert(atomcam_usb_stop());
    puts("USB MSC tests passed");
}
