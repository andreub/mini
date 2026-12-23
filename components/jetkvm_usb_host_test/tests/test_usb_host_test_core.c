#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "jetkvm_usb_host_test_core.h"

static void test_driver_choice(void)
{
    assert(usb_host_test_driver_for(0x10c4, 0xea60) == USB_HOST_TEST_DRIVER_CP210X);
    assert(usb_host_test_driver_for(0x1a86, 0x7523) == USB_HOST_TEST_DRIVER_CH34X);
    assert(usb_host_test_driver_for(0x1a86, 0x55d4) == USB_HOST_TEST_DRIVER_CDC_ACM);
    assert(usb_host_test_driver_for(0x1cf1, 0x0030) == USB_HOST_TEST_DRIVER_CDC_ACM);
    assert(!strcmp(usb_host_test_driver_name(USB_HOST_TEST_DRIVER_CP210X), "cp210x"));
    assert(!strcmp(usb_host_test_driver_name(USB_HOST_TEST_DRIVER_CH34X), "ch34x"));
    assert(!strcmp(usb_host_test_driver_name(USB_HOST_TEST_DRIVER_CDC_ACM), "cdc-acm"));
}

static void test_log_lines(void)
{
    static usb_host_test_log_t log;
    usb_host_test_log_add(&log, 1234, "port powered");
    usb_host_test_log_add(&log, 61005, "device 10c4:ea60");
    assert(log.len == strlen("1.234 port powered\n61.005 device 10c4:ea60\n"));
    assert(!memcmp(log.text, "1.234 port powered\n61.005 device 10c4:ea60\n", log.len));
}

static void test_log_keeps_newest_whole_lines(void)
{
    static usb_host_test_log_t log;
    char line[64];
    for (int i = 0; i < 1000; i++) {
        snprintf(line, sizeof(line), "event %d", i);
        usb_host_test_log_add(&log, (uint32_t)i, line);
        assert(log.len <= sizeof(log.text));
    }
    assert(log.text[log.len - 1] == '\n');
    assert(!memcmp(log.text, "0.", 2));
    const char *last = "0.999 event 999\n";
    assert(!memcmp(log.text + log.len - strlen(last), last, strlen(last)));
}

static void test_log_cuts_long_lines(void)
{
    static usb_host_test_log_t log;
    char line[400];
    memset(line, 'x', sizeof(line) - 1);
    line[sizeof(line) - 1] = '\0';
    usb_host_test_log_add(&log, 0, line);
    assert(log.len == 191 && log.text[190] == '\n');
}

int main(void)
{
    test_driver_choice();
    test_log_lines();
    test_log_keeps_newest_whole_lines();
    test_log_cuts_long_lines();
    puts("jetkvm_usb_host_test host tests passed");
    return 0;
}
