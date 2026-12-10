# WBRG1 Wi-Fi bridge

Use an x86-64 Linux or WSL build environment with Git, GNU Make, Python 3, OpenSSL and the 32-bit runtime libraries needed by the pinned AmebaD tools. Ubuntu 22.04 WSL was used for the hardware build. Keep the SDK and its temporary build trees on a Linux filesystem.

```bash
git clone https://github.com/jasperw1996/ambd_sdk_GW018-DM.git ~/ambd_sdk_GW018-DM
mkdir -p out
umask 077
openssl req -x509 -newkey rsa:2048 -nodes -days 3650 -subj /CN=g01pro-maintenance \
  -keyout out/maintenance.key -out out/maintenance.pem
bash bridge/build.sh ~/ambd_sdk_GW018-DM out/bridge out/maintenance.pem 192.0.2.10
(cd out/bridge && sha256sum -c SHA256SUMS)
```

Replace `192.0.2.10` with the maintenance server's reachable IPv4 address. Keep the certificate and matching private key so the hub continues to trust later updates. The builder checks out `f144bf1b19dc869730ef09fc2515760245a26a97` for both builds, verifies the OTA wrapper, and checks that the two bootloader images match the upstream build.

### r15 health build

r15 replaces the two-thread TCP bridge with one session task. A new client evicts a stale one, client sockets get TCP keepalive and a send timeout, and UART writes give up after 2 seconds of CTS stall. If the radio stays silent after host traffic, the bridge pulses the ZS3L reset line. A health task feeds the hardware watchdog only while the bridge, the maintenance task and Wi-Fi make progress. TCP 8081 answers each connection with one read-only status line. The sources are in [health/](health/).

```bash
G01PRO_BRIDGE_HEALTH=1 G01PRO_RADIO_AUTORESET=0 \
  bash bridge/build.sh ~/ambd_sdk_GW018-DM out/bridge out/maintenance.pem 192.0.2.10
```

This builds r11 and also `G01Pro-WBRG1-r15-OTA_All.bin`. r15 recognizes both the upstream bridge and that r11 build for button rollback. So update to r11 first, then OTA r15, and r11 stays in the other slot. If the hub already runs a health build, such as r13 or r14, also set `G01PRO_PREVIOUS_HEALTH_OTA` to the exact image you installed, so r15 recognizes it for rollback too.

- The watchdog is enforced unless you turn it off. The health task starts a 30-second hardware watchdog 30 seconds after boot. It stops feeding it when the accept loop is silent for 15 seconds, an active session for 10 seconds, or the maintenance task for 5 minutes, or when Wi-Fi has had no address for 5 minutes (30 minutes if it never came up in that boot). The hub then resets, and the next probe names the check as `cause=N`.
- `G01PRO_WATCHDOG_ENFORCE=0` is canary mode. The watchdog never resets the hub. A failed check only shows as `live=N` in the probe, and only while it is failing.
- `G01PRO_RADIO_AUTORESET=0` never pulses the radio's reset line. Leave it out to enable that recovery, which has not been tested on hardware.

The bridge and watchdog code ran on the test G01Pro as r13 in canary mode from December 9, 2026 for about 28 hours. No liveness check was failing in any probe, and the bridge took a new Zigbee2MQTT session by itself after two router reboots and one dropped connection. r14 enforced the watchdog on December 10, and r15 added the status line on December 11. After each update the hub stayed up past the first watchdog period with every fault counter at 0, and Zigbee2MQTT reconnected by itself. The watchdog has not had to reset the hub yet, and radio auto-reset has not run on hardware. Those hub images were built from these sources with a private build script. The images this script produces are build-tested only.

#### Status line

```console
$ python3 -c "import socket;print(socket.create_connection(('192.0.2.20',8081),10).makefile().readline())"
build=G01Pro-r15 uptime_s=154 heap_free=126752 session=1 sessions=1 evictions=0 uart_stalls=0 silences=0 radio_resets=0 send_failures=0 cause=0 boot=524288 live=0 watchdog=enforced
```

It needs no key, so a monitoring system such as Home Assistant can poll it. The accept loop serves it between its waits on port 80, without an extra task, and answers within about a second. The hub serves one status client at a time and has few connection slots, so poll no faster than every 30 seconds and keep port 8081 on a trusted network: a flood of connections there can keep new bridge clients out while it lasts. `session` is 1 while a bridge client such as Zigbee2MQTT is connected. `boot` is the SDK's boot-reason bits. The other fields are in the table below.

The maintenance probe reports the same counters and free heap, which `serve-maintenance.py` prints in its `Diagnostics:` line:

| Field | Meaning |
| --- | --- |
| `sessions` | TCP clients accepted since boot |
| `evictions` | Clients replaced by a new connection |
| `uart_stalls` | UART writes dropped after a 2-second CTS stall |
| `silences` | Times the radio stayed silent for 10 seconds after host traffic |
| `radio_resets` | ZS3L reset pulses sent |
| `send_failures` | Failed TCP sends to the client |
| `live` | 0 while healthy, otherwise the liveness check that is failing now |
| `cause` | The check that made the watchdog reset the hub before this boot, 0 if none |

## First flash over UART

1. Disconnect power and confirm the pins for your board. Connect 3.3 V logic UART with common ground. Wire WBRG1 LOG_TX (PA7) to adapter RX and LOG_RX (PA8) to adapter TX. Power the hub through its own Micro-USB port and leave the adapter's power lead disconnected. [WBRG1 datasheet](https://developer.tuya.com/en/docs/iot/wbrg1-module-datasheet?id=Ka015vo8tfztz)
2. Verify the console at 115200 baud, 8N1, without UART flow control on the log connection. Use the upstream serial download procedure and back up your own entire external flash before writing. This test board had an 8 MiB flash. Verify the total size and SHA-256 and store the dump privately. [Upstream UART and backup guide](https://github.com/jasperw1996/ambd_sdk_GW018-DM#2-make-a-backup-of-the-realteks-chip-external-flash)
3. Use Realtek ImageTool in AmebaD download mode to write the three built files. Verify write/readback and preserve the device's system-data sectors at offsets `0x2000` and `0x3000`.

   | File | Flash offset from `0x08000000` |
   | --- | --- |
   | `km0_boot_all.bin` | `0x0000` |
   | `km4_boot_all.bin` | `0x4000` |
   | `km0_km4_image2.bin` | `0x6000` |

4. Reboot and provision Wi-Fi from the WBRG1 console using the pinned upstream guide. Give the hub a stable IP and verify its bridge endpoint before updating the ZS3L. [Upstream Wi-Fi setup and serial bridge](https://github.com/jasperw1996/ambd_sdk_GW018-DM#6-use-your-gateway-as-adapter-in-zigbee2mqtt)

## OTA and recovery

An enrolled hub polls its pinned TLS server on TCP 8443. The server below accepts one request from the specified hub. Substitute the same address you built into the bridge and the actual hub IP.

```bash
python3 bridge/serve-maintenance.py probe --bind 192.0.2.10 --gateway 192.0.2.20 \
  --cert out/maintenance.pem --key out/maintenance.key
```

Use `ota` in place of `probe` and add `--image out/bridge/G01Pro-WBRG1-r11-OTA_All.bin --sha256 <digest>` to serve an update (or the `r15` image after r11 is installed). After it reboots, run `probe` again to verify the running build. Use `gecko` to request the radio's bootloader through its hardware pins, with Zigbee2MQTT stopped. See the [radio guide](../radio/README.md).

### Physical recovery and update

See the [button timings and LED cues](../README.md#button-modes). The serial console is the most reliable way to tell when an operation is ready.

- **Gecko:** After the two startup taps, open the bridge through a local SSH tunnel and confirm the Gecko menu. Use the [radio guide](../radio/README.md) to upload, run and probe the ZS3L application.
- **Bridge rollback:** Hold through the 3.5-second check and the image verification. Release when the console says **Previous bridge verified, release button to reboot**, or when the red indicator goes out after verification. The opposite slot must already contain a recognized application body. The firmware verifies that body, restores the first sector, and activates the slot only after readback. The public builder recognizes the upstream bridge it built from the pinned SDK commit. If verification fails, power-cycle with the button released or recover over UART.
- **Legacy HTTP OTA:** Let the 7-second startup window finish. On an isolated LAN, place the verified bridge OTA image under the name `OTA_All.bin` in a dedicated directory and serve that directory on TCP 8080 at the configured maintenance IPv4 address. Hold the button for about 3–4 seconds and watch for the console message **let's start ota update**. Stop the file server when the update finishes. The legacy HTTP request uses no certificate check. Use the pinned-TLS command for usual updates.
