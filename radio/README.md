# ZS3L coordinator

The ZS3L here uses the EFR32MG21A020F768IM32, a 38.4 MHz crystal and a USART0 hardware-flow NCP application at 115200 baud. The board configuration sets PD00 TX, PD01 RX, PA03 CTS and PA04 RTS. [ZS3L board manifest](https://github.com/NonPIayerCharacter/silabs-firmware-builder/blob/28f09a7923b505c8bef6ee233411318f669061d9/manifests/tuya/zs3l_zigbee_ncp.yaml)

## Build the application GBL

Install SLC CLI 6.0.25, Java 21, Simplicity Commander 1.25, Make, Python 3 and the ZAP 2026.09.18 adapter pack. Set `STUDIO_ADAPTER_PACK_PATH` to the installed ZAP directory. Obtain the Simplicity SDK and Arm GCC from the vendor tools. [Silicon Labs Tool](https://www.silabs.com/software-and-tools/simplicity-studio/silicon-labs-tool)

| EmberZNet | Simplicity SDK | Arm GCC |
| --- | --- | --- |
| 9.1.2 | 2026.6.2 | 14.2.Rel1 |
| 8.0.1.0 | 2024.6.1 | 12.2.Rel1 |

```bash
bash radio/build.sh 9.1.2 /path/to/sdk-2026.6.2 /path/to/arm-gcc-14.2 out/G01Pro-ZS3L-9.1.2.gbl
python3 radio/verify-gbl.py out/G01Pro-ZS3L-9.1.2.gbl
```

The verifier checks the GBL checksum and requires application writes within `0x4000` through `0xB5FFF`, below the NVM3 range. Use only an application image for this hardware.

## Flash the radio over the bridge

Back up Zigbee2MQTT's configuration, device database and coordinator state. Stop Zigbee2MQTT before opening a second client. Forward a local loopback port to the bridge from a trusted host on its LAN. Replace the documentation address and SSH host.

```bash
ssh -N -L 127.0.0.1:38081:192.0.2.20:80 user@lan-host
```

In another terminal:

```bash
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -r radio/requirements.txt
python radio/flash.py probe
python radio/flash.py enter --from-version RADIO_VERSION_FROM_PROBE
python radio/flash.py upload out/G01Pro-ZS3L-9.1.2.gbl --sha256 EXPECTED_SHA256
python radio/flash.py run
python radio/flash.py probe
```

Run the commands one at a time and verify the result before continuing. Substitute the current version and recorded SHA-256. If EZSP cannot request Gecko, use the [bridge recovery command or double tap](../bridge/README.md#ota-and-recovery) in place of `enter`. Once Gecko enters upload mode, the helper waits for XMODEM acknowledgements and checks the final status. Verify the running EmberZNet version with `probe`, close the tunnel, then start Zigbee2MQTT and check that devices report.

## Hardware recovery

On the tested board, holding ZS3L pin 2 (ADC_PC01) low through 1 kΩ during power-on entered Gecko 1.9.2. Identify the pad and ground with the hub unplugged, then remove the resistor once Gecko is up. Use the WBRG1 bridge to upload a compatible application. The original 6.5.5.0 application and G01Pro recovery details are in the upstream discussion. [Tuya pinout](https://developer.tuya.com/en/docs/iot/zs3l?id=K97r37j19f496#module-interfaces) · [Stock application source](https://github.com/MattWestb/EFR32-FW/issues/6#issuecomment-2275368851)
