#ifndef WIFI_SIMULATOR_H
#define WIFI_SIMULATOR_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Connections always succeed. The SSID is logged; the password is not. */
bool wifi_simulator_connect(const char *ssid, const char *password);
void wifi_simulator_disconnect(void);
bool wifi_simulator_is_connected(void);
/* Returns a percentage, or 0 when disconnected. */
int wifi_simulator_signal_strength(void);

#ifdef __cplusplus
}
#endif

#endif
