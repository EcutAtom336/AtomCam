/* USB mass storage, Bulk-Only Transport. The SDK MSC demo owns SDIO and
 * assumes one disk. Use its CherryUSB device core, not that demo class. */
#include "usb_storage.h"
#include "storage.h"
#include "diskio.h"
#ifndef ATOMCAM_USB_HOST_TEST
#include <os/os.h>
#include <components/usb.h>
#endif
#include "usb_speed.h"
#include <components/cherryusb/usb_msc.h>
#include <components/cherryusb/usb_scsi.h>

#define EP_IN  0x81
#define EP_OUT 0x02
#define BLOCK 512u

/* Development IDs only. Replace with assigned IDs before distribution. */
static uint8_t descriptors[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0, 0, 0, 0x1209, 0x0001, 0x0100, 1),
    USB_CONFIG_DESCRIPTOR_INIT((9 + MSC_DESCRIPTOR_LEN), 1, 1, USB_CONFIG_BUS_POWERED, 500),
    MSC_DESCRIPTOR_INIT(0, EP_OUT, EP_IN, 0),
    ATOMCAM_USB_QUALIFIER,
    USB_LANGID_INIT(1033),
    16, 3, 'A',0,'t',0,'o',0,'m',0,'C',0,'a',0,'m',0,
    16, 3, 'S',0,'t',0,'o',0,'r',0,'a',0,'g',0,'e',0,
    26, 3, '7',0,'2',0,'5',0,'8',0,'0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'1',0,
    0
};

/* ISR callbacks only post events. There is one outstanding bulk transfer;
 * reset invalidates queued completions and in-progress disk operations. */
typedef struct { uint32_t epoch, bytes; uint8_t ep; } usb_event_t;
static beken_queue_t events;
static uint32_t epoch, active_epoch;
static uint8_t max_lun;
static bool registered;
static struct { uint8_t key, asc; bool ejected; } media[2];
static enum { COMMAND, REPLY, READ_BLOCKS, WRITE_BLOCKS, STATUS } phase;
static struct CBW cbw;
static struct CSW csw __attribute__((aligned(4)));
/* MUSB reads a whole packet before checking for a short OUT transfer. */
static uint8_t data[8 * BLOCK] __attribute__((aligned(4)));
static uint32_t sector, chunk, last_io_ms;
static bool recent_io, eject_ack, return_to_hid;

bool atomcam_usb_return_to_hid(void)
{
    return return_to_hid;
}

bool atomcam_usb_ejected(void)
{
    return eject_ack;
}

static uint32_t generation(void)
{
    return __atomic_load_n(&epoch, __ATOMIC_ACQUIRE);
}

static void complete(uint8_t ep, uint32_t bytes)
{
    usb_event_t event = {generation(), bytes, ep};
    (void)rtos_push_to_queue(&events, &event, BEKEN_NO_WAIT);
}

static void reset_transport(bool configured)
{
    __atomic_add_fetch(&epoch, 1, __ATOMIC_ACQ_REL);
    if (configured) complete(0, 0);
}

static void notify(uint8_t event, void *arg)
{
    (void)arg;
    if (event == USBD_EVENT_CONFIGURED) reset_transport(true);
    if (event == USBD_EVENT_RESET || event == USBD_EVENT_ERROR || event == USBD_EVENT_DISCONNECTED)
        reset_transport(false);
}

static int control(struct usb_setup_packet *setup, uint8_t **buf, uint32_t *len)
{
    if (setup->wValue || setup->wIndex) return -1;
    if (setup->bRequest == MSC_REQUEST_GET_MAX_LUN && setup->bmRequestType == 0xa1 && setup->wLength == 1) {
        *buf = &max_lun;
        *len = 1;
        return 0;
    }
    if (setup->bRequest == MSC_REQUEST_RESET && setup->bmRequestType == 0x21 && !setup->wLength) {
        reset_transport(true);
        *len = 0;
        return 0;
    }
    return -1;
}

static struct usbd_interface intf = {.class_interface_handler = control, .notify_handler = notify};
static struct usbd_endpoint in = {.ep_addr = EP_IN, .ep_cb = complete};
static struct usbd_endpoint out = {.ep_addr = EP_OUT, .ep_cb = complete};

static void halt(void)
{
    usbd_ep_set_stall(EP_OUT);
    usbd_ep_set_stall(EP_IN);
}

static void transfer(int next, uint32_t bytes)
{
    if (active_epoch != generation()) return;
    phase = next;
    chunk = bytes;
    int rc;
    if (phase == COMMAND || phase == WRITE_BLOCKS)
        rc = usbd_ep_start_read(EP_OUT, data, phase == COMMAND ? BLOCK : bytes);
    else
        rc = usbd_ep_start_write(EP_IN, phase == STATUS ? (uint8_t *)&csw : data, bytes);
    if (rc) halt();
}

static void finish(void)
{
    transfer(STATUS, USB_SIZEOF_MSC_CSW);
}

static void fail(uint8_t key, uint8_t asc)
{
    media[cbw.bLUN].key = key;
    media[cbw.bLUN].asc = asc;
    csw.bStatus = 1;
    if (active_epoch != generation()) return;
    if (csw.dDataResidue) usbd_ep_set_stall(cbw.bmFlags & 0x80 ? EP_IN : EP_OUT);
    finish();
}

static void reply(uint32_t size, uint32_t allocation)
{
    if (!(cbw.bmFlags & 0x80) && csw.dDataResidue) return fail(5, 0x24);
    size = MIN(size, MIN(allocation, csw.dDataResidue));
    if (!size) return finish();
    csw.dDataResidue -= size;
    transfer(REPLY, size);
}

static void blocks(bool write)
{
    uint32_t bytes = MIN(csw.dDataResidue, sizeof(data));
    if (!bytes) {
        if (write && disk_ioctl(cbw.bLUN, CTRL_SYNC, NULL) != RES_OK) return fail(3, 0x0c);
        return finish();
    }
    recent_io = true;
    last_io_ms = rtos_get_time();
    if (!write && disk_read(cbw.bLUN, data, sector, bytes / BLOCK) != RES_OK) return fail(3, 0x11);
    transfer(write ? WRITE_BLOCKS : READ_BLOCKS, bytes);
}

static void command(uint32_t bytes)
{
    if (bytes != USB_SIZEOF_MSC_CBW) return halt();
    memcpy(&cbw, data, USB_SIZEOF_MSC_CBW);
    uint8_t lun = cbw.bLUN;
    uint8_t *c = cbw.CB;
    if (cbw.dSignature != MSC_CBW_Signature || lun > max_lun || !cbw.bCBLength ||
        cbw.bCBLength > 16 || (cbw.bmFlags & 0x7f)) return halt();
    csw = (struct CSW){MSC_CSW_Signature, cbw.dTag, cbw.dDataLength, 0};
    memset(data, 0, 64);
    if (c[0] == SCSI_CMD_INQUIRY) {
        if (c[1] & 1) {
            if (c[2]) return fail(5, 0x24);
            data[3] = 1; /* supported VPD pages: page zero only */
            return reply(5, c[4]);
        }
        data[1] = 0x80; data[2] = 4; data[3] = 2; data[4] = 31;
        memcpy(data + 8, lun ? "AtomCam External SD     1.00" : "AtomCam Internal NAND   1.00", 28);
        return reply(36, c[4]);
    }
    if (c[0] == SCSI_CMD_REQUESTSENSE) {
        data[0] = 0x70; data[2] = media[lun].key; data[7] = 10; data[12] = media[lun].asc;
        media[lun].key = media[lun].asc = 0;
        return reply(18, c[4]);
    }
    LBA_t count;
    if (media[lun].ejected || disk_ioctl(lun, GET_SECTOR_COUNT, &count) != RES_OK || !count)
        return fail(2, 0x3a); /* medium not present */
    bool protected = (disk_status(lun) & STA_PROTECT) != 0;
    switch (c[0]) {
    case SCSI_CMD_TESTUNITREADY:
    case SCSI_CMD_PREVENTMEDIAREMOVAL:
        if (cbw.dDataLength) return fail(5, 0x24);
        return finish();
    case SCSI_CMD_SYNCHCACHE10:
    case SCSI_CMD_STARTSTOPUNIT:
        if (cbw.dDataLength) return fail(5, 0x24);
        if (disk_ioctl(lun, CTRL_SYNC, NULL) != RES_OK) return fail(3, 0x0c);
        if (c[0] == SCSI_CMD_STARTSTOPUNIT && (c[4] & 3) == 2) media[lun].ejected = true;
        return finish();
    case SCSI_CMD_MODESENSE6:
        data[0] = 3; data[2] = protected ? 0x80 : 0;
        return reply(4, c[4]);
    case SCSI_CMD_MODESENSE10:
        data[1] = 6; data[3] = protected ? 0x80 : 0;
        return reply(8, GET_BE16(c + 7));
    case SCSI_CMD_READFORMATCAPACITIES:
        data[3] = 8;
        SET_BE32(data + 4, count);
        data[8] = 2; data[10] = 2;
        return reply(12, GET_BE16(c + 7));
    case SCSI_CMD_READCAPACITY10:
        SET_BE32(data, count - 1);
        SET_BE32(data + 4, BLOCK);
        return reply(8, 8);
    case SCSI_CMD_READ10:
    case SCSI_CMD_WRITE10:
    case SCSI_CMD_READ12:
    case SCSI_CMD_WRITE12: {
        bool write = c[0] == SCSI_CMD_WRITE10 || c[0] == SCSI_CMD_WRITE12;
        bool long_cdb = c[0] == SCSI_CMD_READ12 || c[0] == SCSI_CMD_WRITE12;
        uint32_t n = long_cdb ? GET_BE32(c + 6) : GET_BE16(c + 7);
        sector = GET_BE32(c + 2);
        if (cbw.bCBLength < (long_cdb ? 12 : 10) || cbw.dDataLength % BLOCK ||
            n != cbw.dDataLength / BLOCK || (n && write == !!(cbw.bmFlags & 0x80))) return fail(5, 0x24);
        if (sector > count || n > count - sector) return fail(5, 0x21);
        if (write && protected) return fail(7, 0x27);
        return blocks(write);
    }
    default: return fail(5, 0x20);
    }
}

void atomcam_usb_service(uint32_t wait_ms)
{
    usb_event_t event;
    if (max_lun) (void)disk_status(1); /* latch removal even between host requests */
    if (rtos_pop_from_queue(&events, &event, wait_ms) != BK_OK || event.epoch != generation()) return;
    if (!event.ep) {
        active_epoch = event.epoch;
        return transfer(COMMAND, USB_SIZEOF_MSC_CBW);
    }
    if (event.epoch != active_epoch) return;
    if (event.ep != (phase == COMMAND || phase == WRITE_BLOCKS ? EP_OUT : EP_IN)) return halt();
    if (phase == COMMAND) return command(event.bytes);
    if (event.bytes != chunk) return halt();
    if (phase == STATUS) {
        /* Don't tear down EP IN until the host has taken the successful CSW. */
        if (!csw.bStatus && !cbw.bLUN && cbw.CB[0] == SCSI_CMD_STARTSTOPUNIT &&
            (cbw.CB[4] & 3) == 2) {
            eject_ack = true;
            /* Vendor bit 7 of the SCSI CONTROL byte: close this single-LUN
             * session without scanning files. Never disconnect a live TF. */
            return_to_hid = !max_lun && cbw.bCBLength >= 6 && cbw.CB[5] == 0x80;
        }
        return transfer(COMMAND, USB_SIZEOF_MSC_CBW);
    }
    if (phase == REPLY) return finish();
    bool write = phase == WRITE_BLOCKS;
    last_io_ms = rtos_get_time();
    if (write && disk_write(cbw.bLUN, data, sector, chunk / BLOCK) != RES_OK) return fail(3, 0x0c);
    sector += chunk / BLOCK;
    csw.dDataResidue -= chunk;
    blocks(write);
}

bool atomcam_usb_start(unsigned luns)
{
    if (!luns || luns > 2) return false;
    if (!events && rtos_init_queue(&events, "usb_msc", sizeof(usb_event_t), 8) != BK_OK) return false;
    rtos_reset_queue(&events);
    recent_io = eject_ack = return_to_hid = false;
    max_lun = luns - 1;
    memset(media, 0, sizeof(media));
    /* Only a successful close clears the SDK interface list. An open
     * failure must not append the same intrusive list node on retry. */
    if (!registered) {
        atomcam_usb_register(descriptors);
        usbd_add_interface(&intf);
        usbd_add_endpoint(&in);
        usbd_add_endpoint(&out);
        registered = true;
    }
    /* bk_init already initialized the driver. Never enable host VBUS. */
    return bk_usb_open(USB_DEVICE_MODE) == BK_OK;
}

bool atomcam_usb_stop(void)
{
    /* Silence alone is never a trigger: require F2 or remote eject+CSW. */
    if (recent_io && rtos_get_time() - last_io_ms < 1000u) return false;
    if (bk_usb_close() != BK_OK) return false;
    registered = false;
    reset_transport(false);
    return true;
}
