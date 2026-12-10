#ifndef G01PRO_DIAGNOSTICS_H
#define G01PRO_DIAGNOSTICS_H

#include <limits.h>
#include "g01pro-health.h"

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

static int g01pro_clamp_int(unsigned long long value)
{
    return value > INT_MAX ? INT_MAX : (int)value;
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
    const volatile g01pro_bridge_stats_t *bridge = g01pro_bridge_stats();
    // AmebaD replaces snprintf with a formatter that supports %d and %s.
    // An unsupported directive leaves its argument unconsumed, so only %d and %s
    // are used, and every value is converted to int first.
    return snprintf(headers, capacity,
                    "X-G01Pro-Uptime-Seconds: %d\r\n"
                    "X-G01Pro-WiFi-RSSI: %s\r\n"
                    "X-G01Pro-OTA-Slot: %d\r\n"
                    "X-G01Pro-Last-OTA: %s\r\n"
                    "X-G01Pro-Heap-Free: %d\r\n"
                    "X-G01Pro-Heap-Min: %d\r\n"
                    "X-G01Pro-Bridge: sessions=%d evictions=%d uart_stalls=%d"
                    " silences=%d radio_resets=%d send_failures=%d\r\n"
                    "X-G01Pro-Reset: cause=%d boot=%d live=%d\r\n",
                    uptime, signal, slot, g01pro_last_ota,
                    g01pro_clamp_int(xPortGetFreeHeapSize()),
                    g01pro_clamp_int(xPortGetMinimumEverFreeHeapSize()),
                    g01pro_clamp_int(bridge->sessions),
                    g01pro_clamp_int(bridge->evictions),
                    g01pro_clamp_int(bridge->uart_tx_stalls),
                    g01pro_clamp_int(bridge->radio_silences),
                    g01pro_clamp_int(bridge->radio_resets),
                    g01pro_clamp_int(bridge->send_failures),
                    g01pro_clamp_int(bridge->last_reset_cause),
                    g01pro_clamp_int(bridge->boot_reason),
                    g01pro_clamp_int(bridge->liveness_cause));
}

#endif
