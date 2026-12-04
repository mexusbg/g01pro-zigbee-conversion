#ifndef G01PRO_MAINTENANCE_H
#define G01PRO_MAINTENANCE_H

#include <semphr.h>
#include "g01pro-maintenance-pin.h"

#ifdef G01PRO_DIAGNOSTICS
#include "g01pro-diagnostics.h"
#endif

enum {
    G01PRO_MAINTENANCE_PORT = 8443,
    G01PRO_MAINTENANCE_IDLE = 1,
    G01PRO_MAINTENANCE_GECKO = 2,
};

static SemaphoreHandle_t g01pro_update_lock;

int g01pro_https_update_ota(char *host, int port, char *resource,
                           const unsigned char *certificate_sha256);

static void g01pro_maintenance_task(void *param)
{
    (void)param;
    vTaskDelay(pdMS_TO_TICKS(16000));
    for (;;) {
#ifdef G01PRO_DIAGNOSTICS
        g01pro_sample_uptime();
#endif
        if (wifi_is_ready_to_transceive(RTW_STA_INTERFACE) == RTW_SUCCESS &&
            xSemaphoreTake(g01pro_update_lock, 0) == pdTRUE) {
            int result = g01pro_https_update_ota("@MAINTENANCE_IP@", G01PRO_MAINTENANCE_PORT,
                                                RESOURCE, g01pro_certificate_sha256);
            if (result == 0) {
                ota_platform_reset();
            } else if (result == G01PRO_MAINTENANCE_GECKO) {
                g01pro_enter_gecko();
            }
            xSemaphoreGive(g01pro_update_lock);
        }
        vTaskDelay(pdMS_TO_TICKS(30000));
    }
}

#endif
