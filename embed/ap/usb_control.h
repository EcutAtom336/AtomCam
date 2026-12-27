#pragma once
#include "update.h"

enum { USB_LOCAL = 0, USB_REMOTE_OTA = 1, USB_REMOTE_STORAGE = 2 };
typedef struct {
    uint8_t mode;
    char target[UPDATE_ID_SIZE];
} usb_session_t;

/* UI task only. A remote command is consumed once, before MSC starts. */
usb_session_t usb_control_boot(void);
bool usb_control_open(void);
bool usb_control_connected(void);
bool usb_control_close(void);
bool usb_control_sleep_close(void);
void usb_control_poll(bool ready);
