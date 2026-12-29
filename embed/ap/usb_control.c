/* Vendor HID on EP0. Never run FatFs, flash or reboot operations in the ISR. */
#include "usb_control.h"
#include "storage.h"
#include "diskio.h"
#include <string.h>
#ifndef ATOMCAM_USB_HOST_TEST
#include "atomcam_build_id.h"
#include <os/os.h>
#include <components/system.h>
#include <components/usb.h>
#include <easyflash.h>
#endif
#include "usb_speed.h"
#include "usb_log.h"

#define TAG "AtomCam HID"
#define SESSION_KEY "ac_usb_v2"
/* Beken MUSB handle_ep0 completes OUT on a short packet only (<64 B). */
enum { BUSY, READY, ACCEPTED, ERROR_STATE, REPORT_SIZE = 48 };
static unsigned state;
static usb_session_t request;
static bool opened, registered, env_ready;
_Static_assert(sizeof(usb_session_t) == 40 && sizeof(ATOMCAM_BUILD_ID) <= UPDATE_ID_SIZE, "USB wire format");

/* No report IDs, no keyboard usages. Linux usbhid requires an interrupt IN
 * endpoint even though both directions here use feature reports on EP0. */
static const uint8_t report[] = {
    0x06,0x00,0xff, 0x09,1, 0xa1,1, 0x15,0, 0x26,0xff,0, 0x75,8,
    0x95,REPORT_SIZE, 0x09,2, 0xb1,2, 0x09,3, 0x81,2, 0xc0
};
static uint8_t descriptors[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xef, 2, 1, 0x1209, 0x0002, 0x0101, 1),
    USB_CONFIG_DESCRIPTOR_INIT((34 + CDC_ACM_DESCRIPTOR_LEN), 3, 1, USB_CONFIG_BUS_POWERED, 500),
    9,4,0,0,1,3,0,0,0,
    9,0x21,0x11,1,0,1,0x22,sizeof(report),0,
    7,5,0x81,3,64,0,8,
    USB_LOG_DESCRIPTORS,
    10, USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER, 0, 2, 0xef, 2, 1, 64, 1, 0,
    USB_LANGID_INIT(1033),
    16,3,'A',0,'t',0,'o',0,'m',0,'C',0,'a',0,'m',0,
    32,3,'A',0,'t',0,'o',0,'m',0,'C',0,'a',0,'m',0,' ',0,'C',0,'o',0,'n',0,'t',0,'r',0,'o',0,'l',0,
    26,3,'7',0,'2',0,'5',0,'8',0,'0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'1',0,
    0
};

static bool valid(const usb_session_t *cmd)
{
    if (cmd->mode == USB_REMOTE_STORAGE) return !cmd->target[0];
    if (cmd->mode != USB_REMOTE_OTA || cmd->target[UPDATE_ID_SIZE - 1] ||
        !strcmp(cmd->target, ATOMCAM_BUILD_ID)) return false;
    char name[sizeof(UPDATE_PREFIX UPDATE_SUFFIX) + UPDATE_ID_SIZE] = UPDATE_PREFIX;
    char id[UPDATE_ID_SIZE];
    strcat(name, cmd->target);
    strcat(name, UPDATE_SUFFIX);
    return update_filename(name, id);
}

static int control(struct usb_setup_packet *setup, uint8_t **buf, uint32_t *len)
{
    if (setup->wIndex) return -1;
    if (setup->bmRequestType == 0x21 && setup->bRequest == 10 && !setup->wLength) return 0; /* SET_IDLE */
    if (setup->bmRequestType == 0xa1 && setup->bRequest == 1) {
        if (setup->wLength != REPORT_SIZE && setup->wLength != REPORT_SIZE + 1) return -1;
        if (setup->wValue != 0x0300 && setup->wValue != 0x0100) return -1;
        memset(*buf, 0, REPORT_SIZE);
        memcpy(*buf, "ACM2", 4);
        (*buf)[4] = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
        memcpy(*buf + 5, ATOMCAM_BUILD_ID, sizeof(ATOMCAM_BUILD_ID));
        *len = REPORT_SIZE;
        return 0;
    }
    if (setup->wLength != REPORT_SIZE || setup->bmRequestType != 0x21 ||
        setup->bRequest != 9 || setup->wValue != 0x0300 ||
        memcmp(*buf, "ACM2", 4) || __atomic_load_n(&state, __ATOMIC_ACQUIRE) != READY) return -1;
    usb_session_t cmd;
    memcpy(&cmd, *buf + 4, sizeof(cmd));
    if (!valid(&cmd)) return -1;
    request = cmd;
    unsigned expected = READY;
    if (!__atomic_compare_exchange_n(&state, &expected, ACCEPTED, false,
                                     __ATOMIC_RELEASE, __ATOMIC_RELAXED)) return -1;
    *len = 0;
    return 0;
}

/* No VBUS sense or device-mode disconnect IRQ on this board. Unplug
 * stops SOFs and raises SUSPEND, as does host-initiated bus suspend. */
static bool connected;

static void notify(uint8_t event, void *arg)
{
    (void)arg;
    if (event == USBD_EVENT_CONFIGURED || event == USBD_EVENT_RESUME || event == USBD_EVENT_RESET)
        __atomic_store_n(&connected, true, __ATOMIC_RELEASE);
    else if (event == USBD_EVENT_SUSPEND || event == USBD_EVENT_DISCONNECTED || event == USBD_EVENT_ERROR)
        __atomic_store_n(&connected, false, __ATOMIC_RELEASE);
}

bool usb_control_connected(void)
{
    return opened && __atomic_load_n(&connected, __ATOMIC_ACQUIRE);
}

static struct usbd_interface intf = {
    .notify_handler = notify,
    .class_interface_handler = control, .hid_report_descriptor = report,
    .hid_report_descriptor_len = sizeof(report)
};
static struct usbd_endpoint input = {.ep_addr = 0x81};

usb_session_t usb_control_boot(void)
{
    usb_session_t session = {0};
    size_t saved = 0;
    env_ready = easyflash_init() == EF_NO_ERR;
    if (env_ready && ef_get_env_blob(SESSION_KEY, &session, sizeof(session), &saved)) {
        /* Consume before exposing the disk, not after transfer: no reboot loop. */
        env_ready = ef_del_env(SESSION_KEY) == EF_NO_ERR;
        if (env_ready && saved == sizeof(session) && valid(&session)) return session;
    }
    return (usb_session_t){0};
}

bool usb_control_open(void)
{
    if (opened) return true;
    __atomic_store_n(&state, BUSY, __ATOMIC_RELEASE);
    if (!registered) {
        atomcam_usb_register(descriptors);
        usbd_add_interface(&intf);
        usbd_add_endpoint(&input);
        usb_log_register();
        registered = true;
    }
    __atomic_store_n(&connected, false, __ATOMIC_RELEASE);
    opened = bk_usb_open(USB_DEVICE_MODE) == BK_OK;
    if (!opened) BK_LOGE(TAG, "HID open failed\r\n");
    return opened;
}

bool usb_control_close(void)
{
    if (!registered) return true;
    if (!opened || bk_usb_close() != BK_OK) return false;
    registered = opened = false;
    rtos_delay_milliseconds(200); /* Give the host a disconnect before re-enumeration. */
    return true;
}

bool usb_control_sleep_close(void)
{
    if (!opened) return true;
    /* Race the EP0 handler atomically: never discard an accepted OTA request. */
    unsigned expected = READY;
    if (!__atomic_compare_exchange_n(&state, &expected, BUSY, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) && expected == ACCEPTED)
        return false;
    return usb_control_close();
}

void usb_control_poll(bool ready)
{
    if (!opened) return;
    usb_log_poll();
    unsigned old = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
    if (old != ACCEPTED) {
        if (old != ERROR_STATE) {
            unsigned next = !env_ready ? ERROR_STATE : ready ? READY : BUSY;
            __atomic_compare_exchange_n(&state, &old, next, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        }
        return;
    }
    /* UI is paused here. The same mutex covers photo saves and the TF monitor.
     * Keep it through reset so no new writer can start after the sync. */
    rtos_delay_milliseconds(100); /* Finish the HID control status stage. */
    if (ready && atomcam_storage_acquire()) {
        bool ok = disk_ioctl(ATOMCAM_STORAGE_INTERNAL_DRIVE, CTRL_SYNC, NULL) == RES_OK;
        if (atomcam_storage_volume(ATOMCAM_STORAGE_EXTERNAL_DRIVE, NULL) == ATOMCAM_VOLUME_MOUNTED)
            ok = ok && disk_ioctl(ATOMCAM_STORAGE_EXTERNAL_DRIVE, CTRL_SYNC, NULL) == RES_OK;
        if (ok && ef_set_env_blob(SESSION_KEY, &request, sizeof(request)) == EF_NO_ERR) {
            BK_LOGI(TAG, "reboot into MSC mode=%u target=%s\r\n", request.mode, request.target);
            usb_control_close();
            bk_reboot();
            for (;;) rtos_delay_milliseconds(1000);
        }
        atomcam_storage_release();
    }
    BK_LOGE(TAG, "USB request failed; check storage and EasyFlash\r\n");
    __atomic_store_n(&state, ERROR_STATE, __ATOMIC_RELEASE);
}
