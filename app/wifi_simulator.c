#include "wifi_simulator.h"
#include <stdio.h>

static bool connected;

bool wifi_simulator_connect(const char *ssid, const char *password)
{
    (void)password;
    printf("[wifi simulator] connected to SSID: %s (signal 100%%)\n", ssid ? ssid : "");
    connected = true;
    return true;
}

void wifi_simulator_disconnect(void)
{
    printf("[wifi simulator] disconnected\n");
    connected = false;
}

bool wifi_simulator_is_connected(void)
{
    return connected;
}

int wifi_simulator_signal_strength(void)
{
    return connected ? 100 : 0;
}
