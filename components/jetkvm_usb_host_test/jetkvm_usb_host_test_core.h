#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum {
    USB_HOST_TEST_DRIVER_CP210X,
    USB_HOST_TEST_DRIVER_CH34X,
    USB_HOST_TEST_DRIVER_CDC_ACM,
} usb_host_test_driver_t;

usb_host_test_driver_t usb_host_test_driver_for(uint16_t vid, uint16_t pid);
const char *usb_host_test_driver_name(usb_host_test_driver_t driver);

#define USB_HOST_TEST_LOG_SIZE 3072

typedef struct {
    char text[USB_HOST_TEST_LOG_SIZE];
    size_t len;
} usb_host_test_log_t;

/* Appends "<seconds>.<ms> <line>\n", dropping the oldest whole lines to make room. */
void usb_host_test_log_add(usb_host_test_log_t *log, uint32_t uptime_ms, const char *line);
