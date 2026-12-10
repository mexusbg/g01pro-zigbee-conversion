#ifndef G01PRO_MAINTENANCE_H
#define G01PRO_MAINTENANCE_H

#include <semphr.h>
#include "lwip_netconf.h"
#include "lwip/dhcp.h"
#include "g01pro-maintenance-pin.h"
#include "g01pro-health.h"

#ifdef G01PRO_DIAGNOSTICS
#include "g01pro-diagnostics.h"
#endif

enum {
    G01PRO_MAINTENANCE_PORT = 8443,
    G01PRO_MAINTENANCE_IDLE = 1,
    G01PRO_MAINTENANCE_GECKO = 2,
    /* Covers a full 725 KB bridge image over TLS with 512-byte records. */
    G01PRO_MAINTENANCE_BUSY_MS = 240000,
};

extern struct netif xnetif[NET_IF_NUM];  /* defined in lwip_netconf.c, no header extern */

static SemaphoreHandle_t g01pro_update_lock;

int g01pro_https_update_ota(char *host, int port, char *resource,
                           const unsigned char *certificate_sha256);

/*
 * wifi_is_ready_to_transceive() only reflects the SDK's error_flag, which the
 * disconnect handler sets and only a successful DHCP clears. Gate on the link
 * and the DHCP lease instead, so a stale flag cannot silence maintenance while
 * the hub still answers ping.
 */
static int g01pro_maintenance_network_ready(void)
{
    return wifi_is_connected_to_ap() == RTW_SUCCESS &&
           dhcp_supplied_address(&xnetif[0]) != 0;
}

static void g01pro_maintenance_task(void *param)
{
    (void)param;
    g01pro_health_register(G01PRO_BEAT_MAINTENANCE);
    g01pro_health_busy(G01PRO_BEAT_MAINTENANCE, 16000 + 5000);
    vTaskDelay(pdMS_TO_TICKS(16000));
    for (;;) {
        g01pro_health_beat(G01PRO_BEAT_MAINTENANCE);
#ifdef G01PRO_DIAGNOSTICS
        g01pro_sample_uptime();
#endif
        if (g01pro_maintenance_network_ready() &&
            xSemaphoreTake(g01pro_update_lock, 0) == pdTRUE) {
            /* A served OTA can legitimately keep this task busy for minutes. */
            g01pro_health_busy(G01PRO_BEAT_MAINTENANCE, G01PRO_MAINTENANCE_BUSY_MS);
            int result = g01pro_https_update_ota("@MAINTENANCE_IP@", G01PRO_MAINTENANCE_PORT,
                                                RESOURCE, g01pro_certificate_sha256);
            g01pro_health_beat(G01PRO_BEAT_MAINTENANCE);
            if (result == 0) {
                ota_platform_reset();
            } else if (result == G01PRO_MAINTENANCE_GECKO) {
                g01pro_enter_gecko();
            }
            xSemaphoreGive(g01pro_update_lock);
        }
        /* Delay in short steps so the beat stays fresh between polls. */
        for (int i = 0; i < 30; i++) {
            g01pro_health_beat(G01PRO_BEAT_MAINTENANCE);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
}

#endif
