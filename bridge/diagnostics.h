#ifndef G01PRO_DIAGNOSTICS_H
#define G01PRO_DIAGNOSTICS_H

#include <limits.h>

static TickType_t g01pro_previous_tick;
static uint64_t g01pro_uptime_ticks;
static const char *g01pro_last_ota = "no-attempt-this-boot";


static void g01pro_sample_uptime(void)
{
    TickType_t now = xTaskGetTickCount();
    g01pro_uptime_ticks += (TickType_t)(now - g01pro_previous_tick);
    g01pro_previous_tick = now;
}

void g01pro_note_ota_result(int result)
{
    g01pro_last_ota = result == 0 ? "verified" : "failed";
}

int g01pro_diagnostic_headers(char *headers, size_t capacity)
{
    char signal[16] = "unknown";
    int rssi;
    if (wifi_get_rssi(&rssi) == RTW_SUCCESS && rssi >= -128 && rssi <= 0) {
        snprintf(signal, sizeof(signal), "%d", rssi);
    }

    g01pro_sample_uptime();
    const uint64_t seconds = g01pro_uptime_ticks / configTICK_RATE_HZ;
    const int uptime = seconds > INT_MAX ? INT_MAX : (int)seconds;
    const u32 index = ota_get_cur_index();
    const int slot = index == OTA_INDEX_1 ? 1 : (index == OTA_INDEX_2 ? 2 : 0);
    // AmebaD replaces snprintf with a formatter that supports %d and %s.
    // An unsupported directive leaves its argument unconsumed.
    return snprintf(headers, capacity,
                    "X-G01Pro-Uptime-Seconds: %d\r\n"
                    "X-G01Pro-WiFi-RSSI: %s\r\n"
                    "X-G01Pro-OTA-Slot: %d\r\n"
                    "X-G01Pro-Last-OTA: %s\r\n",
                    uptime, signal, slot, g01pro_last_ota);
}

#endif
