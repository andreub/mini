#pragma once

/*
 * EXT port USB host test (CONFIG_JETKVM_USB_HOST_TEST, bench builds only):
 * turns the Power/EXT connector into a USB host and bridges the first USB
 * serial device to TCP port 6638. `nc <mini> 6639` prints a report. Does
 * nothing in other builds, or while USB debugging is on. Call once, after
 * jetkvm_usb_debugging_start().
 */
void jetkvm_usb_host_test_start(void);
