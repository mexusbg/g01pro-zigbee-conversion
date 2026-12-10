#ifndef G01PRO_HEALTH_H
#define G01PRO_HEALTH_H

/*
 * Shared liveness API for the G01Pro bridge (r13 and later).
 *
 * The bridge source (example_socket_tcp_trx_1.c replacement) owns the state and
 * the health task. Other modules (maintenance.h, diagnostics.h) only call the
 * functions below. Install this header next to both the bridge source
 * (component/common/example/socket_tcp_trx/) and the maintenance headers
 * (component/common/example/ota_http/).
 *
 * The hardware watchdog is refreshed only while every registered beat is fresh
 * and Wi-Fi has an address. When a check fails, the cause is written to
 * BKUP_REG5 and the watchdog is starved, so the next boot can report it.
 */

enum {
    G01PRO_BEAT_ACCEPT = 0,
    G01PRO_BEAT_SESSION = 1,
    G01PRO_BEAT_MAINTENANCE = 2,
    G01PRO_BEAT_COUNT = 3,
};

enum {
    G01PRO_CAUSE_NONE = 0,
    G01PRO_CAUSE_ACCEPT_STALL = 1,
    G01PRO_CAUSE_SESSION_STALL = 2,
    G01PRO_CAUSE_MAINTENANCE_STALL = 3,
    G01PRO_CAUSE_WIFI_DOWN = 4,
    G01PRO_CAUSE_EVICT_TIMEOUT = 5,
};

typedef struct {
    unsigned int sessions;          /* client sessions started this boot */
    unsigned int evictions;         /* sessions replaced by a newer client */
    unsigned int uart_tx_stalls;    /* UART TX blocked by CTS beyond the limit */
    unsigned int radio_silences;    /* host wrote, radio never answered */
    unsigned int radio_resets;      /* nRST pulses issued by the bridge */
    unsigned int send_failures;     /* TCP send timeouts or errors */
    unsigned int last_reset_cause;  /* G01PRO_CAUSE_* recorded before the last reboot */
    unsigned int boot_reason;       /* BOOT_Reason() bits of this boot */
    unsigned int liveness_cause;    /* G01PRO_CAUSE_* failing right now, 0 when healthy */
} g01pro_bridge_stats_t;

void g01pro_health_register(int beat);
void g01pro_health_unregister(int beat);
void g01pro_health_beat(int beat);
/* Mark a beat as legitimately busy for up to `ms` (e.g. a bridge OTA download). */
void g01pro_health_busy(int beat, unsigned int ms);
const volatile g01pro_bridge_stats_t *g01pro_bridge_stats(void);

#endif
