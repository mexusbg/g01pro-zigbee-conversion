/*
 * G01Pro Wi-Fi-to-UART bridge, r13 to r17 (the fixed r12). r13 ran on a
 * G01Pro as a canary from December 9, 2026 (G01PRO_WATCHDOG_ENFORCE=0). r14 is
 * the same source with the watchdog enforced, installed on December 10, 2026,
 * with G01PRO_RADIO_AUTORESET=0. The watchdog has not had to reset the hub yet,
 * and the radio reset is untested. r15 adds the status line (item 8) and leaves
 * the bridge, the health task and the start-up path as they were in r14.
 *
 * Drop-in replacement for
 *   component/common/example/socket_tcp_trx/example_socket_tcp_trx_1.c
 * Entry point and port are unchanged: example_socket_tcp_trx_1(), TCP 80,
 * UART0 PA18/PA19 with RTS/CTS on PA16/PA17 at 115200 8N1.
 *
 * What changes versus the original file and why:
 *  1. One session task owns the client socket and the UART. The old design used
 *     a tx_thread and an rx_thread that shared one UART semaphore. rx_thread kept
 *     that semaphore while serial_putc() busy-waited for CTS with no timeout, so
 *     one long CTS deassertion stopped the UART-to-TCP direction and the session
 *     could never end (original lines 36-44, 64-71, 140).
 *  2. The accept loop never waits for a session to end. It keeps calling
 *     accept() (with a 1 s timeout used as a heartbeat). A new client evicts the
 *     current one, so Zigbee2MQTT's reconnect always wins over a stale session.
 *     The old loop waited for tx_exit && rx_exit without a bound (original
 *     lines 226-233), so unaccepted connections piled up in lwIP's accept queue
 *     and used up the 8 netconns that the maintenance task's socket() also needs.
 *  3. No start-up race on exit flags. The old code set tx_exit = 0 after
 *     creating tx_thread (original lines 210-224). A thread that exited before
 *     that store left tx_exit at 0 forever.
 *  4. Client sockets get TCP keepalive, TCP_NODELAY and a send timeout, so a
 *     half-open client is detected in about 20 s instead of never.
 *  5. UART writes are bounded. If CTS holds the transmitter for 2 s, the chunk is
 *     dropped (ASH retransmits) and the radio may get an nRST pulse.
 *  6. Radio-silence detection: if the host sends an ASH DATA or RST frame and
 *     the radio sends nothing for 10 s, the bridge pulses ZS3L nRST (PA28) with
 *     the boot strap (PB4) high, which restarts the EmberZNet application. It is
 *     rate-limited to one pulse per 10 minutes and can be disabled with
 *     -DG01PRO_RADIO_AUTORESET=0.
 *  7. A health task owns the hardware watchdog (30 s). It refreshes it only while
 *     the accept loop, the active session and the maintenance task (if
 *     registered) report progress, and while Wi-Fi has an address. Otherwise
 *     it records the cause in BKUP_REG5 and stops refreshing, so the SoC resets.
 *  8. TCP 8081 answers every connection with one read-only status line (build,
 *     uptime, free heap, session and fault counters, reset and liveness causes)
 *     and closes. It needs no key, so Home Assistant can poll it. The accept
 *     loop serves it between its one-second waits on port 80; there is no extra
 *     task. If the status listener cannot be opened, the bridge runs without it.
 *  9. r16: a snapshot of the failure is kept across the watchdog reset. When a
 *     liveness check fails, the health task stores, next to the cause, where the
 *     session and accept tasks were (phase), how long ago each beat, the lwIP
 *     core thread and the last client and radio bytes ran, whether the last
 *     Wi-Fi check passed, the Wi-Fi signal, free heap and a few flags, in the backup
 *     registers BKUP_REG1, 3 and 4. The next boot shows it as prev_* fields
 *     on the status line. To tell a stuck network stack from a stuck bridge, the
 *     health task posts a pre-allocated callback to the lwIP core thread every
 *     second (never blocking) and records when it last ran. The status line
 *     also gains rssi, heap_min and tcpip_ms. None of this feeds the liveness
 *     checks: the watchdog decides exactly as in r15.
 * 10. r17: Wi-Fi power saving off. The SDK enables legacy power save by default
 *     (autoconf.h CONFIG_LPS, wifi_set_mib); the hub is mains-powered, and the
 *     first r16 snapshot (December 12, 2026) showed a session that carried no
 *     bytes for 56 s while the driver still reported the AP connected. The RSSI
 *     task calls wifi_disable_powersave() once Wi-Fi is up and again after every
 *     reconnect. A WIFI_EVENT_DISCONNECT handler counts drops and keeps the last
 *     reason code; the status line gains ps_off, wifi_drops, drop_reason and
 *     drop_up, and the snapshot two bits (a drop within 2 minutes, power saving
 *     off). The watchdog still decides exactly as in r15.
 *
 * Behaviour deliberately kept: one client at a time, no UART reads while no
 * client is connected (bytes wait in the FIFO behind RTS, as before), the blue
 * LED start-up blink and the on-while-connected indication.
 */

#include <stdint.h>
#include <limits.h>
#include "FreeRTOS.h"
#include "task.h"
#include <platform/platform_stdlib.h>
#include <lwip/sockets.h>
#include <osdep_service.h>
#include "serial_api.h"
#include "serial_ex_api.h"
#include "gpio_api.h"
#include "wdt_api.h"
#include "wifi_conf.h"
#include "lwip_netconf.h"
#include "lwip/dhcp.h"
#include "lwip/tcpip.h"
#include "ameba_soc.h"
#include "g01pro-health.h"

#define SERVER_PORT     80
#define STATUS_PORT     8081
#define LISTEN_QLEN     2

#define UART_TX         _PA_18  /* UART0 TX  */
#define UART_RX         _PA_19  /* UART0 RX  */
#define UART_RTS        _PA_16  /* UART0 RTS */
#define UART_CTS        _PA_17  /* UART0 CTS */
#define LED_BLUE        _PB_22  /* Blue LED  */
#define ZIGBEE_RESET    _PA_28  /* ZS3L nRST, same pin as g01pro_enter_gecko() */
#define ZIGBEE_BOOT     _PB_4   /* ZS3L boot strap, high = start the application */

/* Watchdog and liveness limits. */
#define G01PRO_WDT_TIMEOUT_MS          30000
#define G01PRO_HEALTH_PERIOD_MS        1000
#define G01PRO_HEALTH_START_DELAY_MS   30000
#define G01PRO_ACCEPT_POLL_MS          1000
#define G01PRO_ACCEPT_STALE_MS         15000
#define G01PRO_SESSION_STALE_MS        10000
#define G01PRO_MAINTENANCE_STALE_MS    300000
#define G01PRO_WIFI_DOWN_MS            300000   /* after Wi-Fi was up once this boot */
#define G01PRO_WIFI_NEVER_UP_MS        1800000  /* leaves time for console provisioning */

/* Session limits. */
/* Longer than one bounded send (3 s) plus one UART stall (2 s). */
#define G01PRO_EVICT_WAIT_MS           10000
#define G01PRO_SEND_TIMEOUT_MS         3000
#define G01PRO_UART_TX_STALL_MS        2000
#define G01PRO_RADIO_SILENT_MS         10000
#define G01PRO_RADIO_RESET_MIN_GAP_MS  600000
#define G01PRO_RADIO_RESET_PULSE_MS    50
#define G01PRO_KEEPIDLE_S              10
#define G01PRO_KEEPINTVL_S             3
#define G01PRO_KEEPCNT                 3
#define G01PRO_BUF                     1024

/* Status line limits. */
#define G01PRO_STATUS_POLL_MS          10     /* wait for a status client, once per accept pass */
#define G01PRO_STATUS_SEND_TIMEOUT_MS  250    /* close() gives up at the next TCP timer tick */
#define G01PRO_STATUS_BUDGET_MS        250    /* stop serving status clients after this, per pass */
#define G01PRO_STATUS_MAX_PER_PASS     8      /* more than lwIP queues for one listener (6) */
#define G01PRO_STATUS_ERROR_LIMIT      5      /* failed passes before the listener is reopened */
#define G01PRO_STATUS_RETRY_PASSES     30     /* accept passes between attempts to open it */
#define G01PRO_STATUS_DRAIN_READS      4
#define G01PRO_STATUS_LINE             720    /* the longest possible line is about 600 bytes */
#define G01PRO_RSSI_PERIOD_MS          10000  /* Wi-Fi signal sample, RSSI task */

#ifndef G01PRO_RADIO_AUTORESET
#define G01PRO_RADIO_AUTORESET 1
#endif

/*
 * 1: starve the hardware watchdog when a liveness check fails.
 * 0: canary mode. The watchdog is not started; the failing cause is only
 *    reported (X-G01Pro-Reset: live=N) so the checks can be validated first.
 */
#ifndef G01PRO_WATCHDOG_ENFORCE
#define G01PRO_WATCHDOG_ENFORCE 1
#endif

/*
 * Release number in the status line (build=G01Pro-rNN). build.sh sets it from
 * G01PRO_MAINTENANCE_RELEASE, the number that the maintenance identity string
 * G01Pro-maintenance-rNN also uses. 0 means the build did not set it.
 */
#ifndef G01PRO_BRIDGE_RELEASE
#define G01PRO_BRIDGE_RELEASE 0
#endif

#define G01PRO_STRINGIFY_VALUE(value)  #value
#define G01PRO_STRINGIFY(value)        G01PRO_STRINGIFY_VALUE(value)

#if G01PRO_WATCHDOG_ENFORCE
#define G01PRO_WATCHDOG_MODE "enforced"
#else
#define G01PRO_WATCHDOG_MODE "report"
#endif

/* BKUP_REG5 is unused elsewhere in this SDK (REG2 is CPFT, REG6 is KM0 start-up). */
#define G01PRO_BKUP_CAUSE_REG  BKUP_REG5
#define G01PRO_BKUP_MAGIC      0x47500000u

/*
 * r16 failure snapshot. BKUP_REG5 keeps the r15 layout in its low byte (cause)
 * and top half (magic), so r15 still reads the cause after a rollback. Bits 8-11
 * hold the session phase, 12-14 the accept phase, and bit 15 says that the
 * registers below were written together with it. REG1, REG3 and REG4 are
 * documented as free for the user, and nothing in this SDK writes them: the
 * sources write REG0, 2 and 6, and the KM0 bootloader library (prebuilt) writes
 * REG0 and REG7 on every boot, so REG7 cannot hold anything across a reset.
 * Ages are in 0.1 s, 10 bits each, saturating (1023 = 102.3 s or more).
 *   REG1: uptime at the failure, s [21:0] (48 days) | free heap KiB [31:22]
 *   REG3: session beat [9:0] | accept beat [19:10] | lwIP core thread [29:20] |
 *         r17: Wi-Fi drop within 2 min [30] | power saving off [31]
 *   REG4: last client bytes [9:0] | last radio bytes [19:10] |
 *         -RSSI dBm [26:20] | flags [31:27]
 */
#define G01PRO_BKUP_SNAPSHOT_BIT  0x8000u
#define G01PRO_BKUP_UPTIME_REG    BKUP_REG1
#define G01PRO_BKUP_AGES_REG      BKUP_REG3
#define G01PRO_BKUP_TRAFFIC_REG   BKUP_REG4
#define G01PRO_AGES_WIFI_DROP_BIT 0x40000000u
#define G01PRO_AGES_PS_OFF_BIT    0x80000000u
#define G01PRO_WIFI_DROP_RECENT_MS 120000

/* Flags in REG4 [31:27]. */
#define G01PRO_FLAG_WIFI_OK        0x01u  /* the last Wi-Fi check passed */
#define G01PRO_FLAG_SESSION        0x02u  /* a client session was active */
#define G01PRO_FLAG_TCPIP_PENDING  0x04u  /* the lwIP probe was still queued */
#define G01PRO_FLAG_RADIO_WAIT     0x08u  /* the host was waiting for a radio answer */
#define G01PRO_FLAG_NO_PROBE       0x10u  /* the lwIP probe could not be set up */

/* Where the session task is. Stored before each call that can wait. */
enum {
    G01PRO_SPHASE_LOOP = 1,
    G01PRO_SPHASE_RECV = 2,
    G01PRO_SPHASE_UART_WRITE = 3,
    G01PRO_SPHASE_SEND = 4,
    G01PRO_SPHASE_DELAY = 5,
    G01PRO_SPHASE_CLOSE = 6,
};

/* Where the accept task is. */
enum {
    G01PRO_APHASE_LOOP = 1,
    G01PRO_APHASE_STATUS = 2,
    G01PRO_APHASE_ACCEPT = 3,
    G01PRO_APHASE_EVICT = 4,
    G01PRO_APHASE_START = 5,
    G01PRO_APHASE_REOPEN = 6,
};

typedef struct {
    int valid;
    unsigned int uptime_s;
    unsigned int session_phase;
    unsigned int accept_phase;
    unsigned int session_ds;
    unsigned int accept_ds;
    unsigned int tcpip_ds;
    unsigned int net_rx_ds;
    unsigned int uart_rx_ds;
    unsigned int rssi_neg;
    unsigned int heap_kib;
    unsigned int flags;
    unsigned int wifi_drop_recent;
    unsigned int ps_off;
} g01pro_snapshot_t;

extern struct netif xnetif[NET_IF_NUM];  /* defined in lwip_netconf.c, no header extern */

static serial_t sobj;
static gpio_t led_blue;

static volatile TickType_t beat_tick[G01PRO_BEAT_COUNT];
static volatile TickType_t busy_until[G01PRO_BEAT_COUNT];
static volatile unsigned char beat_registered[G01PRO_BEAT_COUNT];
static volatile g01pro_bridge_stats_t stats;

static volatile int session_active;
static volatile int session_evict;
static volatile int evict_timed_out;

static TickType_t last_radio_reset;
static int radio_reset_issued;

/* Owned by the single session task. */
static unsigned char net_buf[G01PRO_BUF];
static unsigned char uart_buf[G01PRO_BUF];
static unsigned int uart_len;
static int radio_unanswered;
static TickType_t radio_unanswered_since;
static int ash_at_frame_start;
static int ash_escaped;

/* Owned by the accept task (status line). */
static int status_fd = -1;
static int status_retry_passes;
static int status_errors;
static int status_setup_reported;
static char status_line[G01PRO_STATUS_LINE];
static TickType_t uptime_previous_tick;
static uint64_t uptime_ticks;

/* r16 diagnostics. Written by their owners, read by the health and accept tasks. */
static volatile unsigned char session_phase;
static volatile unsigned char accept_phase;
static volatile TickType_t net_rx_tick;      /* session: last bytes from the client */
static volatile TickType_t uart_rx_tick;     /* session: last bytes from the radio */
static volatile TickType_t tcpip_tick;       /* lwIP core thread: last probe run */
static volatile int tcpip_probe_pending;
static struct tcpip_callback_msg *tcpip_probe_msg;
static volatile int wifi_ok_now;
static volatile int rssi_now;                /* dBm, 0 until the first sample */
static volatile unsigned int uptime_s_now;   /* health: seconds since boot */
static g01pro_snapshot_t prev;               /* read once at start-up */

/* r17. ps_state: 0 power saving not switched off yet, 1 off, -1 the call failed. */
static volatile int ps_state;
static volatile unsigned int wifi_drops;     /* WIFI_EVENT_DISCONNECT since boot */
static volatile unsigned int wifi_drop_reason;
static volatile unsigned int wifi_drop_up_s; /* uptime at the last drop */
static volatile TickType_t wifi_drop_tick;

/* ------------------------------------------------------------------ health */

static int g01pro_older_than(TickType_t since, unsigned int ms)
{
    return (TickType_t)(xTaskGetTickCount() - since) > pdMS_TO_TICKS(ms);
}

void g01pro_health_register(int beat)
{
    if (beat >= 0 && beat < G01PRO_BEAT_COUNT) {
        beat_tick[beat] = xTaskGetTickCount();
        busy_until[beat] = beat_tick[beat];
        beat_registered[beat] = 1;
    }
}

void g01pro_health_unregister(int beat)
{
    if (beat >= 0 && beat < G01PRO_BEAT_COUNT) {
        beat_registered[beat] = 0;
    }
}

void g01pro_health_beat(int beat)
{
    if (beat >= 0 && beat < G01PRO_BEAT_COUNT) {
        beat_tick[beat] = xTaskGetTickCount();
    }
}

void g01pro_health_busy(int beat, unsigned int ms)
{
    if (beat >= 0 && beat < G01PRO_BEAT_COUNT) {
        beat_tick[beat] = xTaskGetTickCount();
        busy_until[beat] = beat_tick[beat] + pdMS_TO_TICKS(ms);
    }
}

const volatile g01pro_bridge_stats_t *g01pro_bridge_stats(void)
{
    return &stats;
}

static int g01pro_beat_stale(int beat, unsigned int limit_ms)
{
    if (!beat_registered[beat]) {
        return 0;
    }
    if ((int32_t)(busy_until[beat] - xTaskGetTickCount()) > 0) {
        return 0;
    }
    return g01pro_older_than(beat_tick[beat], limit_ms);
}

/*
 * r12 canary hung at "Initializing WIFI ...": its first health pass called
 * wifi_is_connected_to_ap() while the Wi-Fi driver's adapter pointer was still
 * NULL (rltk_wlan_is_connected_to_ap then dereferences an uninitialised
 * register). Until DHCP has supplied an address once, only lwIP state is read;
 * a lease proves the driver is up, so the driver call is safe afterwards.
 */
static int g01pro_wifi_has_address(int driver_up)
{
    /* Excludes the SDK's static 192.168.1.80 fallback after a DHCP timeout. */
    if (dhcp_supplied_address(&xnetif[0]) == 0) {
        return 0;
    }
    return !driver_up || wifi_is_connected_to_ap() == RTW_SUCCESS;
}

/* --------------------------------------------------------- r16 snapshot */

/* Runs in the lwIP core thread. Proves that thread still takes messages. */
static void g01pro_tcpip_probe_cb(void *ctx)
{
    (void)ctx;
    tcpip_tick = xTaskGetTickCount();
    tcpip_probe_pending = 0;
}

/* Never blocks: a full lwIP mailbox only skips this second's probe. */
static void g01pro_tcpip_probe_post(void)
{
    if (tcpip_probe_msg == NULL || tcpip_probe_pending) {
        return;
    }
    tcpip_probe_pending = 1;
    if (tcpip_trycallback(tcpip_probe_msg) != ERR_OK) {
        tcpip_probe_pending = 0;
    }
}

static unsigned int g01pro_age_ds(TickType_t since)
{
    TickType_t age = (TickType_t)(xTaskGetTickCount() - since);
    unsigned int ds = (unsigned int)(age / pdMS_TO_TICKS(100));
    return ds > 1023u ? 1023u : ds;
}

static unsigned int g01pro_sat(unsigned int value, unsigned int max)
{
    return value > max ? max : value;
}

/* Called once, by the health task, right after a liveness check fails. */
static void g01pro_snapshot_write(unsigned int cause)
{
    unsigned int flags = 0;
    unsigned int heap_kib = (unsigned int)(xPortGetFreeHeapSize() / 1024u);
    unsigned int rssi_neg = rssi_now < 0 ? (unsigned int)(-rssi_now) : 0;

    if (wifi_ok_now) flags |= G01PRO_FLAG_WIFI_OK;
    if (session_active) flags |= G01PRO_FLAG_SESSION;
    if (tcpip_probe_pending) flags |= G01PRO_FLAG_TCPIP_PENDING;
    if (radio_unanswered) flags |= G01PRO_FLAG_RADIO_WAIT;
    if (tcpip_probe_msg == NULL) flags |= G01PRO_FLAG_NO_PROBE;

    BKUP_Write(G01PRO_BKUP_UPTIME_REG,
               g01pro_sat(uptime_s_now, 0x3FFFFFu) | (g01pro_sat(heap_kib, 1023) << 22));
    BKUP_Write(G01PRO_BKUP_AGES_REG,
               g01pro_age_ds(beat_tick[G01PRO_BEAT_SESSION]) |
               (g01pro_age_ds(beat_tick[G01PRO_BEAT_ACCEPT]) << 10) |
               (g01pro_age_ds(tcpip_tick) << 20) |
               ((wifi_drops && !g01pro_older_than(wifi_drop_tick, G01PRO_WIFI_DROP_RECENT_MS))
                    ? G01PRO_AGES_WIFI_DROP_BIT : 0u) |
               (ps_state == 1 ? G01PRO_AGES_PS_OFF_BIT : 0u));
    BKUP_Write(G01PRO_BKUP_TRAFFIC_REG,
               g01pro_age_ds(net_rx_tick) |
               (g01pro_age_ds(uart_rx_tick) << 10) |
               (g01pro_sat(rssi_neg, 127) << 20) |
               ((flags & 0x1Fu) << 27));
    /* Last, so the snapshot bit is only set once the other registers hold it. */
    BKUP_Write(G01PRO_BKUP_CAUSE_REG,
               G01PRO_BKUP_MAGIC | G01PRO_BKUP_SNAPSHOT_BIT |
               ((accept_phase & 0x7u) << 12) | ((session_phase & 0xFu) << 8) |
               (cause & 0xFF));
}

/* Called once at start-up, before any task runs. */
static void g01pro_snapshot_read(u32 crumb)
{
    u32 up, ages, traffic;

    if ((crumb & 0xFFFF0000u) != G01PRO_BKUP_MAGIC || !(crumb & G01PRO_BKUP_SNAPSHOT_BIT)) {
        return;
    }
    up = BKUP_Read(G01PRO_BKUP_UPTIME_REG);
    ages = BKUP_Read(G01PRO_BKUP_AGES_REG);
    traffic = BKUP_Read(G01PRO_BKUP_TRAFFIC_REG);
    prev.valid = 1;
    prev.uptime_s = up & 0x3FFFFFu;
    prev.heap_kib = (up >> 22) & 0x3FFu;
    prev.session_phase = (crumb >> 8) & 0xFu;
    prev.accept_phase = (crumb >> 12) & 0x7u;
    prev.session_ds = ages & 0x3FFu;
    prev.accept_ds = (ages >> 10) & 0x3FFu;
    prev.tcpip_ds = (ages >> 20) & 0x3FFu;
    prev.wifi_drop_recent = (ages & G01PRO_AGES_WIFI_DROP_BIT) ? 1u : 0u;
    prev.ps_off = (ages & G01PRO_AGES_PS_OFF_BIT) ? 1u : 0u;
    prev.net_rx_ds = traffic & 0x3FFu;
    prev.uart_rx_ds = (traffic >> 10) & 0x3FFu;
    prev.rssi_neg = (traffic >> 20) & 0x7Fu;
    prev.flags = (traffic >> 27) & 0x1Fu;
}

/*
 * Wi-Fi signal for the status line and the snapshot. A task of its own, so that
 * a Wi-Fi driver call that waits cannot hold up the health task, which must
 * still write the snapshot before the watchdog resets the SoC.
 */
/*
 * r17: runs in the SDK's Wi-Fi event worker. Only stores numbers. The SDK passes
 * the peer MAC followed by the 16-bit reason code, little-endian (wifi_conf.c).
 */
static void g01pro_wifi_disconnect_cb(char *buf, int buf_len, int flags, void *userdata)
{
    (void)flags;
    (void)userdata;
    wifi_drop_reason = (buf != NULL && buf_len >= 8)
        ? ((unsigned int)(unsigned char)buf[6] | ((unsigned int)(unsigned char)buf[7] << 8))
        : 0u;
    wifi_drop_up_s = uptime_s_now;
    wifi_drop_tick = xTaskGetTickCount();
    wifi_drops++;
    ps_state = 0;  /* switch power saving off again once the link is back */
}

static void g01pro_rssi_task(void *param)
{
    (void)param;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(G01PRO_RSSI_PERIOD_MS));
        /* r17: idempotent; the SDK clears its handler table only on the first wifi_on(). */
        wifi_reg_event_handler(WIFI_EVENT_DISCONNECT, g01pro_wifi_disconnect_cb, NULL);
        /* wifi_ok_now is only set after DHCP, so the driver is up (see above). */
        if (wifi_ok_now) {
            int rssi = 0;
            if (ps_state != 1) {
                /* r17: the hub is mains-powered; legacy power save is the SDK default. */
                ps_state = wifi_disable_powersave() == 0 ? 1 : -1;
            }
            if (wifi_get_rssi(&rssi) == RTW_SUCCESS && rssi < 0 && rssi > -128) {
                rssi_now = rssi;
            }
        }
    }
}

static void g01pro_health_task(void *param)
{
    (void)param;
    TickType_t wifi_ok_tick;
    TickType_t uptime_prev;
    uint64_t uptime_acc = 0;
    int wifi_seen_up = 0;
    unsigned int failed = G01PRO_CAUSE_NONE;
    unsigned int reported = G01PRO_CAUSE_NONE;

    /*
     * Stay idle through the button rollback window, the bridge's 5 s start-up
     * blink and Wi-Fi start-up (r11's maintenance task waits 16 s the same way).
     */
    vTaskDelay(pdMS_TO_TICKS(G01PRO_HEALTH_START_DELAY_MS));
    wifi_ok_tick = xTaskGetTickCount();
    uptime_prev = 0;
    tcpip_tick = wifi_ok_tick;
    /* One message for the life of the task: the probe allocates nothing after this. */
    tcpip_probe_msg = tcpip_callbackmsg_new(g01pro_tcpip_probe_cb, NULL);
    printf("\n[G01Pro] Health checks started\n");

#if G01PRO_WATCHDOG_ENFORCE
    watchdog_init(G01PRO_WDT_TIMEOUT_MS);
    watchdog_start();
#endif

    for (;;) {
        unsigned int cause = G01PRO_CAUSE_NONE;
        TickType_t now = xTaskGetTickCount();

        uptime_acc += (TickType_t)(now - uptime_prev);
        uptime_prev = now;
        uptime_s_now = (unsigned int)(uptime_acc / configTICK_RATE_HZ);
        g01pro_tcpip_probe_post();

        if (g01pro_wifi_has_address(wifi_seen_up)) {
            wifi_ok_tick = xTaskGetTickCount();
            wifi_ok_now = 1;
            wifi_seen_up = 1;
        } else {
            wifi_ok_now = 0;
            if (g01pro_older_than(wifi_ok_tick,
                                  wifi_seen_up ? G01PRO_WIFI_DOWN_MS : G01PRO_WIFI_NEVER_UP_MS)) {
                cause = G01PRO_CAUSE_WIFI_DOWN;
            }
        }
        if (g01pro_beat_stale(G01PRO_BEAT_ACCEPT, G01PRO_ACCEPT_STALE_MS)) {
            cause = G01PRO_CAUSE_ACCEPT_STALL;
        }
        if (session_active && g01pro_beat_stale(G01PRO_BEAT_SESSION, G01PRO_SESSION_STALE_MS)) {
            cause = G01PRO_CAUSE_SESSION_STALL;
        }
        if (g01pro_beat_stale(G01PRO_BEAT_MAINTENANCE, G01PRO_MAINTENANCE_STALE_MS)) {
            cause = G01PRO_CAUSE_MAINTENANCE_STALL;
        }
        if (evict_timed_out) {
            cause = G01PRO_CAUSE_EVICT_TIMEOUT;
        }

        stats.liveness_cause = cause;
        if (cause != reported) {
            /* Console trace of every liveness change, in canary mode too. */
            printf("\n[G01Pro] Liveness cause %d\n", (int)cause);
            reported = cause;
        }
#if G01PRO_WATCHDOG_ENFORCE
        if (failed == G01PRO_CAUSE_NONE && cause == G01PRO_CAUSE_NONE) {
            watchdog_refresh();
        } else if (failed == G01PRO_CAUSE_NONE) {
            /* Latch: never refresh again. The watchdog resets the SoC. */
            failed = cause;
            g01pro_snapshot_write(cause);
            printf("\n[G01Pro] Liveness check failed (cause %d), waiting for watchdog reset\n",
                   (int)cause);
        }
#else
        (void)failed;
#endif
        vTaskDelay(pdMS_TO_TICKS(G01PRO_HEALTH_PERIOD_MS));
    }
}

/* ------------------------------------------------------------------- radio */

static void g01pro_radio_pulse_reset(void)
{
    gpio_t reset, boot;
    gpio_init(&boot, ZIGBEE_BOOT);
    gpio_write(&boot, 1);
    gpio_dir(&boot, PIN_OUTPUT);
    gpio_init(&reset, ZIGBEE_RESET);
    gpio_write(&reset, 1);
    gpio_dir(&reset, PIN_OUTPUT);

    gpio_write(&reset, 0);
    vTaskDelay(pdMS_TO_TICKS(G01PRO_RADIO_RESET_PULSE_MS));
    gpio_write(&reset, 1);

    last_radio_reset = xTaskGetTickCount();
    radio_reset_issued = 1;
    stats.radio_resets++;
    printf("\n[G01Pro] Radio nRST pulsed\n");
}

static void g01pro_radio_recover(void)
{
#if G01PRO_RADIO_AUTORESET
    if (!radio_reset_issued || g01pro_older_than(last_radio_reset, G01PRO_RADIO_RESET_MIN_GAP_MS)) {
        g01pro_radio_pulse_reset();
    }
#endif
    radio_unanswered = 0;
}

/*
 * Arm the silence detector when the host starts an ASH frame that the NCP must
 * answer: DATA (control bit 7 clear) or RST (0xC0). ACK and NAK frames get no
 * answer, so they must not arm it. Gecko menu text and XMODEM blocks contain no
 * ASH flags in normal use, and the bootloader answers them anyway.
 */
static void g01pro_ash_scan_host(const unsigned char *data, int len)
{
    for (int i = 0; i < len; i++) {
        unsigned char b = data[i];
        if (b == 0x7E || b == 0x1A) {          /* flag or cancel */
            ash_at_frame_start = 1;
            ash_escaped = 0;
            continue;
        }
        if (b == 0x11 || b == 0x13 || b == 0x18) {  /* XON, XOFF, substitute */
            continue;
        }
        if (b == 0x7D) {
            ash_escaped = 1;
            continue;
        }
        if (ash_escaped) {
            b ^= 0x20;
            ash_escaped = 0;
        }
        if (ash_at_frame_start) {
            ash_at_frame_start = 0;
            if (((b & 0x80) == 0 || b == 0xC0) && !radio_unanswered) {
                radio_unanswered = 1;
                radio_unanswered_since = xTaskGetTickCount();
            }
        }
    }
}

/* -------------------------------------------------------------------- uart */

static void g01pro_uart_pump_rx(void)
{
    unsigned int before = uart_len;
    while (uart_len < sizeof(uart_buf) && serial_readable(&sobj)) {
        uart_buf[uart_len++] = (unsigned char)serial_getc(&sobj);
    }
    if (uart_len != before) {
        radio_unanswered = 0;
        uart_rx_tick = xTaskGetTickCount();
    }
}

static int g01pro_socket_error(int fd)
{
    int err = 0;
    socklen_t len = sizeof(err);
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
    return err;
}

/* SO_SNDTIMEO bounds each send(); any failure or timeout ends the session. */
static int g01pro_send_all(int fd, const unsigned char *data, unsigned int len)
{
    unsigned int sent = 0;
    while (sent < len) {
        session_phase = G01PRO_SPHASE_SEND;
        int n = send(fd, data + sent, len - sent, 0);
        if (n <= 0) {
            stats.send_failures++;
            return -1;
        }
        sent += (unsigned int)n;
        g01pro_health_beat(G01PRO_BEAT_SESSION);
    }
    return 0;
}

static int g01pro_flush_uart_to_tcp(int fd)
{
    if (!uart_len) {
        return 0;
    }
    if (g01pro_send_all(fd, uart_buf, uart_len) < 0) {
        return -1;
    }
    uart_len = 0;
    return 0;
}

/*
 * Write host bytes to the radio. While CTS holds the transmitter, keep reading
 * the radio's output so its own transmit path never blocks on ours.
 * Returns 0 when all bytes were written, -1 after a CTS stall, -2 if the client
 * failed while flushing radio output.
 */
static int g01pro_uart_write_bounded(int fd, const unsigned char *data, int len)
{
    int i = 0;
    int waiting = 0;
    TickType_t waiting_since = 0;

    while (i < len) {
        if (serial_writable(&sobj)) {
            serial_putc(&sobj, data[i++]);
            waiting = 0;
            continue;
        }
        if (!waiting) {
            waiting = 1;
            waiting_since = xTaskGetTickCount();
        } else if (g01pro_older_than(waiting_since, G01PRO_UART_TX_STALL_MS)) {
            stats.uart_tx_stalls++;
            return -1;
        }
        g01pro_uart_pump_rx();
        if (g01pro_flush_uart_to_tcp(fd) < 0) {
            return -2;
        }
        g01pro_health_beat(G01PRO_BEAT_SESSION);
        session_phase = G01PRO_SPHASE_UART_WRITE;
        vTaskDelay(1);
    }
    return 0;
}

/* ----------------------------------------------------------------- session */

static void g01pro_session_task(void *param)
{
    int fd = (int)(intptr_t)param;
    int stall_streak = 0;

    g01pro_health_register(G01PRO_BEAT_SESSION);
    gpio_write(&led_blue, 1);
    uart_len = 0;
    radio_unanswered = 0;
    ash_at_frame_start = 1;
    ash_escaped = 0;
    net_rx_tick = xTaskGetTickCount();
    uart_rx_tick = net_rx_tick;
    printf("\n[G01Pro] Session start\n");

    for (;;) {
        int progressed = 0;
        g01pro_health_beat(G01PRO_BEAT_SESSION);
        session_phase = G01PRO_SPHASE_LOOP;
        if (session_evict) {
            break;
        }

        /* TCP -> UART */
        session_phase = G01PRO_SPHASE_RECV;
        int n = recv(fd, net_buf, sizeof(net_buf), MSG_DONTWAIT);
        if (n > 0) {
            progressed = 1;
            net_rx_tick = xTaskGetTickCount();
            g01pro_ash_scan_host(net_buf, n);
            session_phase = G01PRO_SPHASE_UART_WRITE;
            int written = g01pro_uart_write_bounded(fd, net_buf, n);
            if (written == -2) {
                break;
            }
            if (written == -1) {
                if (++stall_streak >= 2) {
                    g01pro_radio_recover();
                    stall_streak = 0;
                }
            } else {
                stall_streak = 0;
            }
        } else if (n == 0) {
            break;  /* client closed */
        } else {
            int err = g01pro_socket_error(fd);
            /* lwIP 2.0.2 may report 0 instead of EAGAIN for an empty non-blocking read. */
            if (err != 0 && err != EAGAIN && err != EWOULDBLOCK) {
                break;  /* reset, keepalive timeout, abort */
            }
        }

        /* UART -> TCP */
        g01pro_uart_pump_rx();
        if (uart_len) {
            progressed = 1;
            if (g01pro_flush_uart_to_tcp(fd) < 0) {
                break;
            }
        }

        if (radio_unanswered && g01pro_older_than(radio_unanswered_since, G01PRO_RADIO_SILENT_MS)) {
            stats.radio_silences++;
            g01pro_radio_recover();
        }

        if (!progressed) {
            session_phase = G01PRO_SPHASE_DELAY;
            vTaskDelay(1);
        }
    }

    session_phase = G01PRO_SPHASE_CLOSE;
    close(fd);
    gpio_write(&led_blue, 0);
    printf("\n[G01Pro] Session end\n");
    g01pro_health_unregister(G01PRO_BEAT_SESSION);
    session_evict = 0;
    session_active = 0;
    vTaskDelete(NULL);
}

static void g01pro_configure_client(int fd)
{
    int on = 1;
    int idle = G01PRO_KEEPIDLE_S;
    int interval = G01PRO_KEEPINTVL_S;
    int count = G01PRO_KEEPCNT;
    int send_timeout = G01PRO_SEND_TIMEOUT_MS;  /* LWIP_SO_SNDRCVTIMEO_NONSTANDARD: int ms */

    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout));
}

/* ------------------------------------------------------------------ status */

/*
 * One-line status on TCP 8081, served from the accept loop. Each pass of that
 * loop waits a few milliseconds for a status client, answers the ones that are
 * queued, and goes back to the bridge listener. Nothing here calls the Wi-Fi
 * driver or changes bridge state, and every step is bounded, so a status client
 * can neither stall the accept heartbeat nor disturb a session.
 */

static int g01pro_status_int(unsigned long long value)
{
    return value > INT_MAX ? INT_MAX : (int)value;
}

/* Sampled on every accept pass, so a wrap of the 32-bit tick count is never missed. */
static void g01pro_status_sample_uptime(void)
{
    TickType_t now = xTaskGetTickCount();
    uptime_ticks += (TickType_t)(now - uptime_previous_tick);
    uptime_previous_tick = now;
}

/* Same steps as g01pro_open_listener(), which is left exactly as r14 has it. */
static int g01pro_open_status_listener(void)
{
    struct sockaddr_in server_addr;
    int one = 1;
    int poll_ms = G01PRO_STATUS_POLL_MS;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(STATUS_PORT);
    server_addr.sin_addr.s_addr = INADDR_ANY;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) != 0 ||
        listen(fd, LISTEN_QLEN) != 0) {
        close(fd);
        return -1;
    }
    /*
     * A short accept() timeout instead of O_NONBLOCK: it is the mechanism the
     * bridge listener already uses, and it reports listener errors per socket.
     * Without the timeout accept() would wait forever and stall the accept
     * loop, so a listener that cannot take it is not used.
     */
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &poll_ms, sizeof(poll_ms)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Write the line, discard what the client sent, close. Never waits for the client. */
static void g01pro_status_answer(int fd)
{
    int send_timeout = G01PRO_STATUS_SEND_TIMEOUT_MS;
    int len;

    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout));

    /*
     * Realtek's formatter handles %d and %s only and reads every argument as an
     * int, so each value is converted first. It also writes its terminator one
     * byte past the size it is given, hence the "- 1".
     */
    len = snprintf(status_line, sizeof(status_line) - 1,
                   "build=G01Pro-r" G01PRO_STRINGIFY(G01PRO_BRIDGE_RELEASE)
                   " uptime_s=%d heap_free=%d session=%d sessions=%d evictions=%d"
                   " uart_stalls=%d silences=%d radio_resets=%d send_failures=%d"
                   " cause=%d boot=%d live=%d watchdog=" G01PRO_WATCHDOG_MODE
                   " rssi=-%d heap_min=%d tcpip_ms=%d"
                   " ps_off=%d wifi_drops=%d drop_reason=%d drop_up=%d",
                   g01pro_status_int(uptime_ticks / configTICK_RATE_HZ),
                   g01pro_status_int(xPortGetFreeHeapSize()),
                   session_active ? 1 : 0,
                   g01pro_status_int(stats.sessions),
                   g01pro_status_int(stats.evictions),
                   g01pro_status_int(stats.uart_tx_stalls),
                   g01pro_status_int(stats.radio_silences),
                   g01pro_status_int(stats.radio_resets),
                   g01pro_status_int(stats.send_failures),
                   g01pro_status_int(stats.last_reset_cause),
                   g01pro_status_int(stats.boot_reason),
                   g01pro_status_int(stats.liveness_cause),
                   rssi_now < 0 ? -rssi_now : 0,
                   g01pro_status_int(xPortGetMinimumEverFreeHeapSize()),
                   g01pro_status_int(g01pro_age_ds(tcpip_tick) * 100u),
                   (int)ps_state,
                   g01pro_status_int(wifi_drops),
                   (int)wifi_drop_reason,
                   g01pro_status_int(wifi_drop_up_s));
    /*
     * The snapshot of the failure before this boot (r16 item 9). Ages are in
     * milliseconds, rounded down to 100 ms; 102300 means 102.3 s or more.
     */
    if (len > 0 && len < (int)sizeof(status_line) - 1) {
        int room = (int)sizeof(status_line) - 1 - len;
        int more;
        if (prev.valid) {
            more = snprintf(status_line + len, room,
                            " prev_up=%d prev_phase=%d.%d prev_session_ms=%d prev_accept_ms=%d"
                            " prev_tcpip_ms=%d prev_net_rx_ms=%d prev_uart_rx_ms=%d"
                            " prev_rssi=-%d prev_heap_kib=%d prev_flags=%d"
                            " prev_wifi_drop=%d prev_ps_off=%d\n",
                            g01pro_status_int(prev.uptime_s),
                            (int)prev.session_phase, (int)prev.accept_phase,
                            (int)(prev.session_ds * 100u), (int)(prev.accept_ds * 100u),
                            (int)(prev.tcpip_ds * 100u), (int)(prev.net_rx_ds * 100u),
                            (int)(prev.uart_rx_ds * 100u),
                            (int)prev.rssi_neg, (int)prev.heap_kib, (int)prev.flags,
                            (int)prev.wifi_drop_recent, (int)prev.ps_off);
        } else {
            more = snprintf(status_line + len, room, " prev=none\n");
        }
        len = (more > 0 && more < room) ? len + more : (int)sizeof(status_line);
    }
    /* A line that filled the buffer was cut short, so it is not sent. */
    if (len > 0 && len < (int)sizeof(status_line) - 1) {
        /* The send buffer of a new connection is empty, so this cannot wait. */
        send(fd, status_line, len, MSG_DONTWAIT);
    }
    /*
     * Read and drop a request that is already here (an HTTP GET, a probe
     * payload). lwIP answers a close with unread data by a reset, which could
     * reach the client before it has read the line.
     */
    for (int i = 0; i < G01PRO_STATUS_DRAIN_READS; i++) {
        if (recv(fd, status_line, sizeof(status_line), MSG_DONTWAIT) <= 0) {
            break;
        }
    }
    close(fd);
}

/* Kept out of line so the accept task's own code and stack frame stay small. */
static __attribute__((noinline)) void g01pro_status_poll(void)
{
    TickType_t start = xTaskGetTickCount();

    g01pro_status_sample_uptime();

    if (status_fd < 0) {
        if (status_retry_passes > 0) {
            status_retry_passes--;
            return;
        }
        status_fd = g01pro_open_status_listener();
        if (status_fd < 0) {
            if (!status_setup_reported) {
                printf("\n[G01Pro] Status listener setup failed, bridge runs without it\n");
                status_setup_reported = 1;
            }
            status_retry_passes = G01PRO_STATUS_RETRY_PASSES;
            return;
        }
        printf("\n[G01Pro] Status r%d listening on %d\n", G01PRO_BRIDGE_RELEASE, STATUS_PORT);
    }

    for (int served = 0; served < G01PRO_STATUS_MAX_PER_PASS; served++) {
        int fd = accept(status_fd, NULL, NULL);
        if (fd < 0) {
            /*
             * Read here and not through g01pro_socket_error(): with a third
             * caller the compiler stops inlining that helper, which would change
             * the machine code of the session task. This keeps it as in r14.
             */
            int err = 0;
            socklen_t err_len = sizeof(err);
            getsockopt(status_fd, SOL_SOCKET, SO_ERROR, &err, &err_len);
            if (err == ECONNABORTED) {
                continue;  /* lwIP dropped a queued client; look at the next one */
            }
            if (err == 0 || err == EAGAIN || err == EWOULDBLOCK) {
                status_errors = 0;  /* nobody is waiting */
            } else if (++status_errors >= G01PRO_STATUS_ERROR_LIMIT) {
                /* The listener is broken. Drop it and open a new one later. */
                printf("\n[G01Pro] Status listener error %d, reopening\n", err);
                close(status_fd);
                status_fd = -1;
                status_errors = 0;
                status_retry_passes = G01PRO_STATUS_RETRY_PASSES;
            }
            return;
        }
        status_errors = 0;
        g01pro_status_answer(fd);
        g01pro_health_beat(G01PRO_BEAT_ACCEPT);
        if (g01pro_older_than(start, G01PRO_STATUS_BUDGET_MS)) {
            return;
        }
    }
}

/* ------------------------------------------------------------------ accept */

static int g01pro_open_listener(void)
{
    struct sockaddr_in server_addr;
    int one = 1;
    int poll_ms = G01PRO_ACCEPT_POLL_MS;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(SERVER_PORT);
    server_addr.sin_addr.s_addr = INADDR_ANY;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) != 0 ||
        listen(fd, LISTEN_QLEN) != 0) {
        close(fd);
        return -1;
    }
    /* accept() returns every second, which drives the accept heartbeat. */
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &poll_ms, sizeof(poll_ms));
    return fd;
}

static void g01pro_accept_task(void *param)
{
    (void)param;
    int server_fd;

    for (int i = 0; i < 10; i++) {  /* start-up blink, as before */
        gpio_write(&led_blue, (i % 2) == 0);
        g01pro_health_beat(G01PRO_BEAT_ACCEPT);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    printf("\n[G01Pro] Bridge r12b listening on %d\n", SERVER_PORT);

    while ((server_fd = g01pro_open_listener()) < 0) {
        printf("\n[G01Pro] Listener setup failed, retrying\n");
        g01pro_health_beat(G01PRO_BEAT_ACCEPT);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    int listener_errors = 0;
    for (;;) {
        struct sockaddr_in client_addr;
        socklen_t client_addr_size = sizeof(client_addr);

        g01pro_health_beat(G01PRO_BEAT_ACCEPT);
        /* Bounded: about 10 ms when no status client is waiting. */
        accept_phase = G01PRO_APHASE_STATUS;
        g01pro_status_poll();
        g01pro_health_beat(G01PRO_BEAT_ACCEPT);
        accept_phase = G01PRO_APHASE_ACCEPT;
        int fd = accept(server_fd, (struct sockaddr *)&client_addr, &client_addr_size);
        accept_phase = G01PRO_APHASE_LOOP;
        if (fd < 0) {
            int err = g01pro_socket_error(server_fd);
            /* Timeout (EWOULDBLOCK) and aborted pending connections are normal. */
            if (err == 0 || err == EAGAIN || err == EWOULDBLOCK || err == ECONNABORTED) {
                listener_errors = 0;
                continue;
            }
            /* lwIP latches some listener errors (e.g. ERR_CLSD); reopen instead of spinning. */
            vTaskDelay(pdMS_TO_TICKS(100));
            if (++listener_errors >= 5) {
                printf("\n[G01Pro] Listener error %d, reopening\n", err);
                accept_phase = G01PRO_APHASE_REOPEN;
                close(server_fd);
                while ((server_fd = g01pro_open_listener()) < 0) {
                    g01pro_health_beat(G01PRO_BEAT_ACCEPT);
                    vTaskDelay(pdMS_TO_TICKS(1000));
                }
                listener_errors = 0;
            }
            continue;
        }
        listener_errors = 0;

        if (session_active) {
            /* Newest client wins: ask the current session to close and wait briefly. */
            stats.evictions++;
            accept_phase = G01PRO_APHASE_EVICT;
            session_evict = 1;
            TickType_t start = xTaskGetTickCount();
            while (session_active && !g01pro_older_than(start, G01PRO_EVICT_WAIT_MS)) {
                g01pro_health_beat(G01PRO_BEAT_ACCEPT);
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            if (session_active) {
                /* The session task is stuck; let the health task reset the SoC. */
                evict_timed_out = 1;
                close(fd);
                continue;
            }
        }

        accept_phase = G01PRO_APHASE_START;
        g01pro_configure_client(fd);
        session_evict = 0;
        session_active = 1;
        stats.sessions++;
        if (xTaskCreate(g01pro_session_task, "g01pro_sess", 1024, (void *)(intptr_t)fd,
                        tskIDLE_PRIORITY + 2, NULL) != pdPASS) {
            printf("\n[G01Pro] Session task create failed\n");
            session_active = 0;
            close(fd);
        }
    }
}

/* -------------------------------------------------------------------- init */

void example_socket_tcp_trx_1(void)
{
    u32 crumb = BKUP_Read(G01PRO_BKUP_CAUSE_REG);
    if ((crumb & 0xFFFF0000u) == G01PRO_BKUP_MAGIC) {
        stats.last_reset_cause = crumb & 0xFF;
    }
    g01pro_snapshot_read(crumb);
    /* REG1/3/4 are only trusted with the snapshot bit, so they need no clearing. */
    BKUP_Write(G01PRO_BKUP_CAUSE_REG, 0);
    stats.boot_reason = BOOT_Reason();

    sobj.uart_idx = 0;
    serial_init(&sobj, UART_TX, UART_RX);
    serial_baud(&sobj, 115200);
    serial_format(&sobj, 8, ParityNone, 1);
    serial_rx_fifo_level(&sobj, FifoLvHalf);
    serial_set_flow_control(&sobj, FlowControlRTSCTS, UART_RTS, UART_CTS);  /* pins ignored */

    gpio_init(&led_blue, LED_BLUE);
    gpio_dir(&led_blue, PIN_OUTPUT);
    gpio_mode(&led_blue, PullNone);

    g01pro_health_register(G01PRO_BEAT_ACCEPT);
    if (xTaskCreate(g01pro_accept_task, "g01pro_accept", 1024, NULL,
                    tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        printf("\n[G01Pro] Accept task create failed\n");
    }
    /* Above the bridge and TLS tasks, below lwIP (configMAX_PRIORITIES - 2). */
    if (xTaskCreate(g01pro_health_task, "g01pro_hlth", 512, NULL,
                    tskIDLE_PRIORITY + 5, NULL) != pdPASS) {
        printf("\n[G01Pro] Health task create failed, watchdog not started\n");
    }
    /* r16: optional. Without it the status line reports rssi=-0. */
    if (xTaskCreate(g01pro_rssi_task, "g01pro_rssi", 512, NULL,
                    tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        printf("\n[G01Pro] RSSI task create failed\n");
    }
}
