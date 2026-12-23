#include "jetkvm_usb_host_test_core.h"

#include <stdio.h>
#include <string.h>

usb_host_test_driver_t usb_host_test_driver_for(uint16_t vid, uint16_t pid)
{
    if (vid == 0x10c4) {
        return USB_HOST_TEST_DRIVER_CP210X;
    }
    /* The CH9102 (0x55d4) and CH343 (0x55d3) are CDC-ACM compliant. */
    if (vid == 0x1a86 && (pid == 0x7522 || pid == 0x7523 || pid == 0x5523)) {
        return USB_HOST_TEST_DRIVER_CH34X;
    }
    return USB_HOST_TEST_DRIVER_CDC_ACM;
}

const char *usb_host_test_driver_name(usb_host_test_driver_t driver)
{
    switch (driver) {
    case USB_HOST_TEST_DRIVER_CP210X:
        return "cp210x";
    case USB_HOST_TEST_DRIVER_CH34X:
        return "ch34x";
    default:
        return "cdc-acm";
    }
}

void usb_host_test_log_add(usb_host_test_log_t *log, uint32_t uptime_ms, const char *line)
{
    char entry[192];
    int n = snprintf(entry, sizeof(entry), "%lu.%03lu %s\n",
                     (unsigned long)(uptime_ms / 1000), (unsigned long)(uptime_ms % 1000), line);
    if (n < 0) {
        return;
    }
    size_t len = (size_t)n < sizeof(entry) ? (size_t)n : sizeof(entry) - 1;
    if (len == sizeof(entry) - 1) {
        entry[len - 1] = '\n';
    }
    while (log->len + len > sizeof(log->text)) {
        char *newline = memchr(log->text, '\n', log->len);
        size_t drop = newline ? (size_t)(newline - log->text) + 1 : log->len;
        memmove(log->text, log->text + drop, log->len - drop);
        log->len -= drop;
    }
    memcpy(log->text + log->len, entry, len);
    log->len += len;
}
