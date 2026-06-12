#pragma once

/* Mongoose 7.21 configuration for SatRotorCtrl on Raspberry Pi Pico W
 *
 * MG_ARCH = 11 = MG_ARCH_PICOSDK  (numeric: MG_ARCH_PICOSDK isn't defined
 * yet when this file is included, so we can't reference the symbol).
 *
 * We use Mongoose's own built-in TCP/IP stack with the native Pico W driver
 * (mg_tcpip_driver_pico_w).  This avoids LwIP entirely — no lwipopts.h.    */

#define MG_ARCH                 11   /* MG_ARCH_PICOSDK */
#define MG_ENABLE_TCPIP         1
#define MG_ENABLE_DRIVER_PICO_W 1
#define MG_ENABLE_LWIP          0

#define MG_IO_SIZE              512
#define MG_MAX_HTTP_HEADERS     20

/* WiFi credentials injected into the TCP/IP driver at init time */
#include "wifi_config.h"
#define MG_SET_WIFI_CONFIG(ifp, dd)                        \
  do {                                                     \
    (dd)->wifi.ssid = (char *) WIFI_SSID;                  \
    (dd)->wifi.pass = (char *) WIFI_PASSWORD;              \
  } while (0)
