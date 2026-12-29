/* Read-only CDC ACM alongside the normal HID control interface. */
#include <stdbool.h>
#include "usb_speed.h"
#include "usb_log.h"
#ifndef ATOMCAM_USB_HOST_TEST
#include <os/os.h>
#include <driver/mailbox_channel.h>
#endif
#include "../log_ring.h"

static const log_ring_t *log_source;
static uint32_t cursor;
static bool configured, suspended, dtr, transmitting;
static uint8_t tx[512] __attribute__((aligned(4)));
static uint8_t discard[512] __attribute__((aligned(4)));
static uint8_t line_coding[7] = {0x00, 0xc2, 0x01, 0, 0, 0, 8}; /* 115200 8N1 */

static void log_address_ack(void *arg, mb_chnl_ack_t *ack)
{
    (void)arg;
    if (!ack->hdr.state && ack->ack_data1 && ack->ack_data2 == sizeof(log_ring_t))
        __atomic_store_n(&log_source, (const log_ring_t *)(uintptr_t)ack->ack_data1, __ATOMIC_RELEASE);
}

static void request_log_source(void)
{
    /* Retry a missed reply without flooding the same mailbox used by logs. */
    static bool listening;
    static uint32_t last_request = 0u - 1000u;
    uint32_t now = rtos_get_time();
    if (now - last_request < 1000) return;
    last_request = now;
    if (!listening) {
        if (mb_chnl_open(LOG_MAILBOX, NULL) != BK_OK) return;
        if (mb_chnl_ctrl(LOG_MAILBOX, MB_CHNL_SET_TX_CMPL_ISR, log_address_ack) != BK_OK) {
            mb_chnl_close(LOG_MAILBOX);
            return;
        }
        listening = true;
    }
    mb_chnl_cmd_t cmd = {0};
    (void)mb_chnl_write(LOG_MAILBOX, &cmd);
}

static int acm_control(struct usb_setup_packet *setup, uint8_t **buf, uint32_t *len)
{
    if (setup->wIndex != LOG_INTF) return -1;
    switch (setup->bRequest) {
    case CDC_REQUEST_GET_LINE_CODING:
        if (setup->bmRequestType != 0xa1 || setup->wLength != sizeof(line_coding)) return -1;
        memcpy(*buf, line_coding, sizeof(line_coding));
        *len = sizeof(line_coding);
        return 0;
    case CDC_REQUEST_SET_LINE_CODING:
        if (setup->bmRequestType != 0x21 || setup->wLength != sizeof(line_coding)) return -1;
        memcpy(line_coding, *buf, sizeof(line_coding)); /* Never change physical UART. */
        break;
    case CDC_REQUEST_SET_CONTROL_LINE_STATE:
        if (setup->bmRequestType != 0x21 || setup->wLength) return -1;
        dtr = (setup->wValue & 1) != 0;
        break;
    default:
        return -1;
    }
    *len = 0;
    return 0;
}

static void acm_complete(uint8_t ep, uint32_t bytes)
{
    if (!configured) return;
    if (ep == LOG_OUT) {
        /* Drain host traffic without exposing the UART CLI over USB. */
        usbd_ep_start_read(LOG_OUT, discard, sizeof(discard));
    } else if (transmitting) {
        cursor += bytes;
        transmitting = false;
    }
}

static void acm_notify(uint8_t event, void *arg)
{
    (void)arg;
    if (event == USBD_EVENT_CONFIGURED || event == USBD_EVENT_RESET ||
        event == USBD_EVENT_DISCONNECTED || event == USBD_EVENT_ERROR) {
        configured = event == USBD_EVENT_CONFIGURED;
        suspended = dtr = transmitting = false;
        if (configured) acm_complete(LOG_OUT, 0);
    } else if (event == USBD_EVENT_SUSPEND) {
        suspended = true;
    } else if (event == USBD_EVENT_RESUME) {
        suspended = false;
    }
}

void usb_log_register(void)
{
    static struct usbd_interface comm = {.class_interface_handler = acm_control, .notify_handler = acm_notify};
    static struct usbd_interface data;
    static struct usbd_endpoint notification = {.ep_addr = LOG_NOTIFY};
    static struct usbd_endpoint rx_ep = {.ep_addr = LOG_OUT, .ep_cb = acm_complete};
    static struct usbd_endpoint tx_ep = {.ep_addr = LOG_IN, .ep_cb = acm_complete};
    acm_notify(USBD_EVENT_RESET, NULL);
    usbd_add_interface(&comm);
    usbd_add_interface(&data);
    usbd_add_endpoint(&notification);
    usbd_add_endpoint(&rx_ep);
    usbd_add_endpoint(&tx_ep);
}

/* Serialized with the USB ISR by atomcam_usb_try_poll. No waiting for a
 * reader, and tx stays immutable until the last packet completes. */
static void transmit(void)
{
    if (!configured || suspended || !dtr || transmitting) return;
    const log_ring_t *ring = __atomic_load_n(&log_source, __ATOMIC_ACQUIRE);
    uint32_t len = log_ring_peek(ring, &cursor, tx, sizeof(tx));
    if (!len) return;
    /* End on a short packet at both speeds: MUSB doesn't auto-append ZLP.
     * The remaining byte goes into the next transfer. */
    if (len % 64 == 0) --len;
    transmitting = usbd_ep_start_write(LOG_IN, tx, len) == 0;
}

void usb_log_poll(void)
{
    if (!__atomic_load_n(&log_source, __ATOMIC_ACQUIRE)) request_log_source();
    else atomcam_usb_try_poll(transmit);
}
