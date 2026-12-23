# EXT port USB host test

A bench build that turns the Power/EXT connector into a USB host. It checks whether a USB Zigbee dongle (or any USB serial adapter) works there, and passes the dongle's bytes to TCP port 6638 through [`jetkvm_serial_bridge`](../jetkvm_serial_bridge/README.md). Off unless the build sets `CONFIG_JETKVM_USB_HOST_TEST`; `tools/release_config.py` refuses a release with it.

## How it works

- The ESP32-P4 has two FSLS USB PHYs. PHY 0 (GPIO 24/25) goes to the EXT connector and normally carries USB Serial/JTAG (USB debugging). PHY 1 (GPIO 26/27) is not on any connector.
- The test starts the USB host library on the full-speed OTG controller (`peripheral_map = BIT1`) with the port unpowered, then swaps the PHYs with `usb_wrap_ll_phy_select(&USB_WRAP, 0)`: the OTG controller takes PHY 0, USB Serial/JTAG takes PHY 1. Then it powers the port.
- USB hubs are supported (`CONFIG_USB_HOST_HUBS_SUPPORTED`).
- The first device is opened with the CP210x driver (VID `10c4`), the CH34x driver (`1a86:7522`, `7523`, `5523`) or the generic CDC-ACM driver (everything else, including CH9102 and CH343). It is set to 8N1 at `CONFIG_JETKVM_USB_HOST_TEST_BAUD` (115200) with DTR and RTS on, as a Linux host does.
- Ports 6638 (bridge) and 6639 (report) have no password and accept only the subnet of the default network interface.

USB debugging must be off: while it is on, the test leaves the EXT port as USB Serial/JTAG and the report says so. The console stays on the UART.

## Run it

1. Build: `docker buildx build --build-arg VERSION=<PROJECT_VER> --build-arg BOARD=wifi --build-arg USB_HOST_TEST=1 --output type=local,dest=<dir> .` (`BOARD=ethernet` for the Ethernet board).
2. With USB debugging on and a computer on the EXT port, flash it: `tools/e2e/serial_flash.sh <bench> <dir>`, or `esptool.py write_flash` with the files and offsets that `<dir>/flasher_args.json` lists.
3. Turn USB debugging off in the settings, unplug the computer and restart. To flash again later, turn USB debugging on and restart.
4. Connect the dongle to the EXT port. The EXT port does not supply 5 V as far as is known, so power the dongle from a powered hub or a splitter cable.
5. `nc <mini> 6639` prints the report: USB debugging state, the open device, byte counts and a log of what the USB host saw (`new device 10c4:ea60 class 00 addr 1 speed full`, `... open at 115200 baud`, open errors).
6. Point Zigbee2MQTT at `tcp://<mini>:6638` (or ZHA at `socket://<mini>:6638`) with the dongle's adapter type.

## What a result means

| Report | Meaning |
| --- | --- |
| No `new device` line | No enumeration: no 5 V on the dongle, the cable or hub sees the EXT port as a device (USB-C CC), or the PHY swap does not reach the connector |
| `new device`, then `open failed` | Enumeration works; the driver does not match this chip |
| `open at ... baud`, Zigbee2MQTT starts | The path works end to end |

Host tests (driver choice and report log): `bash components/jetkvm_usb_host_test/tests/run_host_test.sh`.
