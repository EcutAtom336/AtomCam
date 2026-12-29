#pragma once
#include <components/cherryusb/usb_cdc.h>

/* Interface 0 and EP 0x81 remain the original HID control channel. */
#define LOG_INTF 1
#define LOG_NOTIFY 0x82
#define LOG_OUT 0x03
#define LOG_IN 0x84
#define USB_LOG_DESCRIPTORS CDC_ACM_DESCRIPTOR_INIT(LOG_INTF, LOG_NOTIFY, LOG_OUT, LOG_IN, 64, 0)

void usb_log_register(void);
void usb_log_poll(void);
