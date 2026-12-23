# Zigbee and Thread on the Mini W

The firmware has no Zigbee or Thread support today. This page records what the hardware and the upstream components allow, for a Mini W that relays Zigbee or Thread devices to Home Assistant on another host. Findings as of December 2026.

## Hardware

| Part | 802.15.4 radio | Notes |
| --- | --- | --- |
| ESP32-P4 (host) | no | No radio |
| ESP32-C5 (Mini W only) | yes, 2.4 GHz | Connected over 4-bit SDIO only. `TX0`/`RX0` on FPC1 go to test pads, not to the P4 (see [hardware variants](hardware-variants.md#esp32-c5-connector-fpc1-wi-fi-board)) |
| Ethernet board | — | No co-processor, so no 802.15.4 radio |

The C5 runs ESP-Hosted-MCU 2.12.3 firmware built with ESP-IDF 5.5.4 (`components/jetkvm_c5_wifi/firmware/`). It carries Wi-Fi and the Bluetooth LE controller (NimBLE runs on the P4, see `sdkconfig.wifi.defaults`). The shipped `c5_network_adapter_zlib.bin` contains no `ieee802154`, `openthread`, `zigbee` or `zboss` strings, so 802.15.4 is not built in.

## Upstream support

- **ESP-Hosted-MCU 2.12.3** has no 802.15.4 forwarding. It has `CustomRpc` (since 2.8.1): host requests and co-processor events with an opaque payload.
- **ESP-Hosted-MCU 3.1.0** adds OpenThread with the co-processor as the 802.15.4 RCP:
  - Setup A: spinel over the ESP-Hosted bus (`ESP_AUX_IF`), so SDIO works. Both sides need the ESP-IDF OpenThread custom transport (`CONFIG_OPENTHREAD_RADIO_SPINEL_CUSTOM` on the host, `CONFIG_OPENTHREAD_RCP_CUSTOM` on the co-processor), which is in ESP-IDF master and `release/v6.2`, not in v6.0.x.
  - Setups B and C: spinel on a dedicated UART. Not available on the Mini W.
- **esp-zigbee-lib** (esp-zigbee-sdk) has two radio modes only: `ESP_ZIGBEE_RADIO_MODE_NATIVE` and `ESP_ZIGBEE_RADIO_MODE_UART_RCP`. It ships as a binary, so a Zigbee stack on the P4 cannot use the C5 radio over SDIO.
- **[esp-coordinator](https://github.com/tostmann/esp-coordinator)** (MIT) is a ZBOSS NCP firmware for ESP32-C6, ESP32-C5 (since v1.4.0) and ESP32-H2. Zigbee2MQTT talks to it with `adapter: zboss`, and `zigpy-zboss` (experimental, used by ZHA) also works. Third-party projects already serve it over TCP port 6638.
- **jetkvm/mini**: no branch, pull request or issue covers Zigbee, Thread, 802.15.4, USB host or a serial-to-TCP bridge. The C5 pull requests cover Wi-Fi and Bluetooth only.

## Options

| Goal | Feasible | What it takes |
| --- | --- | --- |
| Thread border router on the Mini W | yes | ESP-IDF 6.2 and ESP-Hosted 3.1.0 on both chips, a rebuilt C5 image with the RCP, and the OpenThread border router on the P4 |
| Thread RCP forwarded to `ot-br-posix` on the Home Assistant host | possible, fragile | As above, plus spinel over TCP; spinel timing over Wi-Fi is the risk |
| Zigbee coordinator on the C5, relayed to Zigbee2MQTT or ZHA | yes, software only | esp-coordinator built into the C5 ESP-Hosted image with its host transport on `CustomRpc`, and a P4 bridge from `CustomRpc` to a TCP socket. Stays on ESP-IDF 6.0.2 and ESP-Hosted 2.12.3 |
| Zigbee stack on the P4, C5 as RCP | no | esp-zigbee-lib needs a UART, and the board has none between the chips |
| USB Zigbee dongle on the EXT port, relayed to Zigbee2MQTT or ZHA | likely, both boards | P4 USB host on the EXT port, a USB serial driver and a serial-to-TCP bridge. See [USB dongle on the EXT port](#usb-dongle-on-the-ext-port) |

Thread and Zigbee share the 802.15.4 radio but not the network layers, so a Thread border router cannot control Zigbee devices. Running both on one radio (multiprotocol) exists only for Silicon Labs radios, and Home Assistant no longer recommends it.

Thread is IP, so a border router on the Mini W already makes its devices reachable from Home Assistant (Matter over Thread through the Matter server). Zigbee needs the NCP relay:

```text
Zigbee devices -RF- C5 [ESP-Hosted Wi-Fi + esp-coordinator]
                     | SDIO, CustomRpc
                    P4 [CustomRpc <-> TCP :6638]
                     | Wi-Fi
                    Home Assistant host: Zigbee2MQTT (adapter: zboss, port: tcp://<mini-w>:6638)
```

## USB dongle on the EXT port

```text
Zigbee devices -RF- USB dongle -USB- Mini (P4 USB host) [serial <-> TCP :6638] -LAN- Home Assistant host: ZHA or Zigbee2MQTT (tcp://<mini>:6638)
```

A standard USB Zigbee coordinator (EZSP, Z-Stack or ZBOSS firmware) keeps its own stack, so the Mini only forwards its serial stream. ZHA and Zigbee2MQTT already accept these coordinators over TCP. This needs no C5 change and works on both boards.

What the sources confirm:

- The EXT port carries the P4's USB Serial/JTAG lines, FSLS PHY 0 on GPIO24/25 (`components/jetkvm_usb_debugging/include/jetkvm_usb_debugging.h`).
- The P4's USB 1.1 OTG controller (full speed, host capable) is unused: the target port is the USB 2.0 controller on the UTMI PHY. By default it sits on FSLS PHY 1, GPIO26/27.
- `LP_SYS.usb_ctrl.sw_usb_phy_sel` swaps the two FSLS PHYs, putting the OTG controller on PHY 0 (the EXT port) and USB Serial/JTAG on PHY 1 (ESP-IDF 6.0.2 `usb_wrap_ll_phy_select()` in `components/esp_hal_usb/esp32p4/include/hal/usb_wrap_ll.h`). Both P4 register revisions have the field. The ESP-IDF 6.0.2 PHY driver never calls it, so the firmware must, before it installs the USB host.
- USB host on the EXT port and USB debugging exclude each other.

Not confirmed:

- VBUS: the EXT port is a power input, and nothing shows that the Mini can source 5 V there. A dongle needs it from a powered hub with pass-through or a splitter cable.
- CC: the port presumably presents as a sink, so some adapters and hubs may not attach even with host mode forced in software.
- Enumeration of a real dongle on hardware.

A test build that swaps the PHY, installs the USB host and logs enumerated devices answers all three. It exists, untested on hardware, on branch `usb-host-ext-test` (`components/jetkvm_usb_host_test/`):

- Build it with `docker build --build-arg USB_HOST_TEST=1 ...`; `tools/release_config.py` refuses it in a release.
- It starts only while USB debugging is off, so the EXT port is either a debug port or a USB host.
- It supports hubs and opens the first CP210x, CH34x or CDC-ACM serial device at 115200 8N1 (`CONFIG_JETKVM_USB_HOST_TEST_BAUD`).
- That device goes to the serial-to-TCP bridge (`components/jetkvm_serial_bridge/`, branch `tcp-serial-bridge`) on port 6638, limited to the Mini's local subnet.
- Port 6639 returns a text report: USB debugging state, the open device, the bridge client, byte counts and the enumeration log. With no device listed, the PHY swap, VBUS or CC failed; the component README maps each result to its cause.

## Open risks

For the C5 options:

- C5 RAM: 384 KB SRAM must hold the ESP-Hosted Wi-Fi firmware and the Zigbee or Thread stack. esp-coordinator sizes its 200-node table for the C6 (512 KB).
- Coexistence: Wi-Fi and 802.15.4 share the C5. esp-coordinator's Wi-Fi coexistence build is C6-only. Joining Wi-Fi on 5 GHz should help; untested.
- The C5 is the Mini W's only network link, so a fault in the 802.15.4 stack also takes the KVM offline.

For every option:

- Zigbee2MQTT over TCP and Wi-Fi may need longer timeouts.
- The NCP socket gives full control of the Zigbee network, including its key. It must be off by default and limited to the local network.
- A Thread border router or Zigbee bridge on the P4 adds memory load, so its PR also needs `tools/combined_load/run.sh <bench>`.

## First steps

1. TCP bridge: done on branch `tcp-serial-bridge`, a serial-to-TCP bridge on port 6638 with a fake backend and host tests. Both the USB dongle and the C5 paths end in it.
2. USB dongle: the EXT port test build is done on branch `usb-host-ext-test`. Next, run it with a dongle behind a powered hub. If it enumerates, this is the cheapest Zigbee path and works on both boards.
3. C5 Zigbee: build esp-coordinator into the C5 ESP-Hosted 2.12.3 image and measure free heap with Wi-Fi connected.
4. Thread waits for an ESP-IDF 6.2 release.
