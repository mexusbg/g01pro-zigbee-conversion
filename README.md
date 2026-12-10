# G01Pro Zigbee conversion

I converted a Tuya G01Pro into a local Zigbee2MQTT coordinator. The WBRG1 bridges Wi-Fi to the ZS3L radio over UART. The radio runs a Silicon Labs EmberZNet NCP application. I verified the r11 bridge and EmberZNet 9.1.2 together on a G01Pro with four paired devices.

This project covers the **WBRG1/RTL8721CSM and ZS3L/EFR32MG21A020F768IM32** board. Confirm both module markings and the UART wiring before flashing.

- [Build and flash the WBRG1 bridge](bridge/README.md). An optional [r15 health build](bridge/README.md#r15-health-build) adds client eviction, bounded UART writes, a liveness watchdog and a status line on TCP 8081. It runs on the test hub with the watchdog enforced.
- [Build, flash and recover the ZS3L radio](radio/README.md).
- [Release files and upstream firmware downloads](https://github.com/mexusbg/g01pro-zigbee-conversion/releases/tag/v1.0.0).

## Zigbee2MQTT

Reserve an IP for the hub. Allow Zigbee2MQTT to reach TCP 80 on that address. The bridge exposes the radio to its TCP client, so keep that port on your trusted LAN. Use only one client at a time.

```yaml
serial:
  port: tcp://192.0.2.20:80
  adapter: ember
  baudrate: 115200
  rtscts: false
```

Replace the example address with the hub's IP. The physical WBRG1-to-ZS3L UART uses RTS/CTS. Zigbee2MQTT connects to the bridge over TCP. Enable the Zigbee2MQTT watchdog if your installation provides one, then verify the coordinator version and a live device report. [Zigbee2MQTT EmberZNet adapter documentation](https://www.zigbee2mqtt.io/guide/adapters/emberznet.html)

The bridge release is Zigbee-only. BLE scanning interrupted the Zigbee transport during hardware tests.

## Button modes

These are the modes in the converted r11 bridge. The startup button window lasts **7 seconds**. Use the serial console at **115200 baud, 8N1** to confirm the mode when LED timing is unclear.

| What you want to do | Button sequence | What to check |
| --- | --- | --- |
| Start the coordinator | Plug in power with the button released. | The bridge joins Wi-Fi and Zigbee2MQTT reconnects to TCP 80. |
| Open the ZS3L Gecko bootloader | Stop Zigbee2MQTT. Power on, let the startup window begin, then tap the button twice. Each press must be shorter than **500 ms**. Release the second tap within **1.4 seconds** of the first release. | A short red pulse acknowledges the first tap. Three red blinks follow the Gecko request. Confirm the Gecko menu on the serial bridge before uploading a radio image. |
| Roll back the WBRG1 bridge | With power off, hold the button and plug in power. Keep holding through the **3.5-second** check and while the image is verified. | Release after the red indicator goes out or the console reports **Previous bridge verified, release button to reboot**. |
| Start legacy WBRG1 OTA | Let the hub boot normally and wait for the startup window to end. Hold the button for about **3–4 seconds** until the HTTP update starts. | Your server should receive a request for `/OTA_All.bin` on TCP **8080**. Check the update and reboot on the console. |

Gecko updates the **ZS3L radio** using an application `.gbl`. Bridge OTA updates the **WBRG1** using its `OTA_All.bin`. Stop Zigbee2MQTT before any Gecko session because the serial bridge serves one client.

Bridge rollback checks the application already present in the opposite OTA slot. The public builder recognizes the pinned upstream bridge image. If the console reports **Bridge rollback was not completed**, release the button and restart normally. Use the [UART recovery procedure](bridge/README.md#first-flash-over-uart) if the bridge cannot boot.

## Maintenance without the button

Once Wi-Fi is up, the bridge checks its pinned TLS server on TCP **8443** about every 30 seconds. The helper serves one command per invocation. Use `probe` to see the running build, Wi-Fi RSSI, uptime and active OTA slot. Use `ota` to serve a SHA-256-verified bridge image, then probe again after reboot. Use `gecko` to open the radio bootloader with Zigbee2MQTT stopped. The [maintenance guide](bridge/README.md#ota-and-recovery) includes the command and network requirements.

## Credits

- [jasperw1996](https://github.com/jasperw1996/ambd_sdk_GW018-DM) adapted the AmebaD SDK for the WBRG1 bridge. That work builds on [parasite85's Realtek gateway firmware](https://github.com/parasite85/rtl_firmware) and [Seeed Studio's AmebaD SDK](https://github.com/Seeed-Studio/seeed-ambd-sdk).
- [MattWestb and contributors](https://github.com/MattWestb/EFR32-FW/issues/6) documented G01Pro and ZS3L recovery and shared radio firmware.
- [NonPIayerCharacter](https://github.com/NonPIayerCharacter/silabs-firmware-builder/blob/28f09a7923b505c8bef6ee233411318f669061d9/manifests/tuya/zs3l_zigbee_ncp.yaml) published the ZS3L board manifest used for the serial pins and crystal tuning.
- [Realtek](https://github.com/Ameba-AIoT/ameba-rtos-d), [Silicon Labs](https://github.com/SiliconLabs/simplicity_sdk) and [Tuya](https://developer.tuya.com/en/docs/iot/zs3l?id=K97r37j19f496) provide the underlying SDKs and module documentation.

## Release contents

The release archive includes the build scripts, patch, flashing helpers and instructions. The build downloads and compiles SDK inputs on your machine, and the bridge builder pins a certificate from your own maintenance server. SDKs and generated firmware are subject to their respective vendor terms. This is an independent conversion project.
