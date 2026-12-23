#include "jetkvm_usb_host_test.h"

#include "sdkconfig.h"

#if CONFIG_JETKVM_USB_HOST_TEST

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "hal/usb_wrap_ll.h"
#include "soc/io_mux_reg.h"
#include "soc/usb_wrap_struct.h"
#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"
#include "usb/vcp_ch34x.h"
#include "usb/vcp_cp210x.h"

#include "jetkvm_serial_bridge.h"
#include "jetkvm_usb_debugging.h"
#include "jetkvm_usb_host_test_core.h"

#define REPORT_PORT 6639
#define RX_BUFFER_SIZE 4096

static const char *TAG = "usb_host_test";

typedef struct {
    uint16_t vid;
    uint16_t pid;
    uint8_t addr;
} new_device_t;

static SemaphoreHandle_t s_log_lock;
static usb_host_test_log_t s_log;
static QueueHandle_t s_new_devices;
static StreamBufferHandle_t s_rx;
static cdc_acm_dev_hdl_t s_dev;
static volatile bool s_dev_gone;
static char s_dev_name[48] = "none";
static uint32_t s_rx_bytes;
static uint32_t s_tx_bytes;
static uint32_t s_rx_dropped;
static jetkvm_serial_bridge_t *s_bridge;

static void note(const char *format, ...)
{
    char line[160];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    ESP_LOGI(TAG, "%s", line);
    xSemaphoreTake(s_log_lock, portMAX_DELAY);
    usb_host_test_log_add(&s_log, (uint32_t)(esp_timer_get_time() / 1000), line);
    xSemaphoreGive(s_log_lock);
}

static bool local_peer(uint32_t peer, void *ctx)
{
    (void)ctx;
    esp_netif_ip_info_t info;
    esp_netif_t *netif = esp_netif_get_default_netif();
    return netif && esp_netif_get_ip_info(netif, &info) == ESP_OK &&
           jetkvm_serial_bridge_same_subnet(peer, info.ip.addr, info.netmask.addr);
}

static void new_device(usb_device_handle_t usb_dev)
{
    const usb_device_desc_t *desc;
    usb_device_info_t info;
    if (usb_host_get_device_descriptor(usb_dev, &desc) != ESP_OK ||
        usb_host_device_info(usb_dev, &info) != ESP_OK) {
        note("new device: descriptor unreadable");
        return;
    }
    static const char *speeds[] = {"low", "full", "high"};
    note("new device %04x:%04x class %02x addr %u speed %s", desc->idVendor, desc->idProduct,
         desc->bDeviceClass, info.dev_addr, info.speed < 3 ? speeds[info.speed] : "?");
    if (desc->bDeviceClass == USB_CLASS_HUB) {
        return;
    }
    new_device_t item = {.vid = desc->idVendor, .pid = desc->idProduct, .addr = info.dev_addr};
    xQueueSend(s_new_devices, &item, 0);
}

static bool on_rx(const uint8_t *data, size_t len, void *arg)
{
    (void)arg;
    size_t sent = xStreamBufferSend(s_rx, data, len, 0);
    __atomic_add_fetch(&s_rx_bytes, sent, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_rx_dropped, len - sent, __ATOMIC_RELAXED);
    return true;
}

static void on_event(const cdc_acm_host_dev_event_data_t *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case CDC_ACM_HOST_DEVICE_DISCONNECTED:
        s_dev_gone = true;
        break;
    case CDC_ACM_HOST_ERROR:
        note("serial error %d", event->data.error);
        break;
    default:
        break;
    }
}

static int backend_write(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    if (s_dev_gone) {
        return -1;
    }
    size_t chunk = len < 512 ? len : 512;
    esp_err_t err = cdc_acm_host_data_tx_blocking(s_dev, data, chunk, 20);
    if (err == ESP_ERR_TIMEOUT) {
        return 0;
    }
    if (err != ESP_OK) {
        note("serial write failed: %s", esp_err_to_name(err));
        return -1;
    }
    __atomic_add_fetch(&s_tx_bytes, chunk, __ATOMIC_RELAXED);
    return (int)chunk;
}

static int backend_read(void *ctx, uint8_t *data, size_t len)
{
    (void)ctx;
    if (s_dev_gone) {
        return -1;
    }
    return (int)xStreamBufferReceive(s_rx, data, len, 0);
}

static esp_err_t open_device(const new_device_t *item)
{
    const cdc_acm_host_device_config_t config = {
        .connection_timeout_ms = 1000,
        .out_buffer_size = 512,
        .in_buffer_size = 512,
        .event_cb = on_event,
        .data_cb = on_rx,
    };
    usb_host_test_driver_t driver = usb_host_test_driver_for(item->vid, item->pid);
    esp_err_t err;
    switch (driver) {
    case USB_HOST_TEST_DRIVER_CP210X:
        err = cp210x_vcp_open(CP210X_PID_AUTO, 0, &config, &s_dev);
        break;
    case USB_HOST_TEST_DRIVER_CH34X:
        err = ch34x_vcp_open(CH34X_PID_AUTO, 0, &config, &s_dev);
        break;
    default: {
        const cdc_acm_host_open_config_t open = {
            .vid = item->vid,
            .pid = item->pid,
            .interface_idx = 0,
            .dev_addr = item->addr,
            .connection_timeout_ms = config.connection_timeout_ms,
            .out_buffer_size = config.out_buffer_size,
            .in_buffer_size = config.in_buffer_size,
            .event_cb = config.event_cb,
            .data_cb = config.data_cb,
        };
        err = cdc_acm_host_open(&open, &s_dev);
        break;
    }
    }
    if (err != ESP_OK) {
        note("%04x:%04x: %s open failed: %s", item->vid, item->pid,
             usb_host_test_driver_name(driver), esp_err_to_name(err));
        return err;
    }
    const cdc_acm_line_coding_t coding = {
        .dwDTERate = CONFIG_JETKVM_USB_HOST_TEST_BAUD,
        .bDataBits = 8,
    };
    err = cdc_acm_host_line_coding_set(s_dev, &coding);
    if (err != ESP_OK) {
        note("line coding not set: %s", esp_err_to_name(err));
    }
    /* What a Linux host does when it opens the port. */
    err = cdc_acm_host_set_control_line_state(s_dev, true, true);
    if (err != ESP_OK) {
        note("DTR/RTS not set: %s", esp_err_to_name(err));
    }
    snprintf(s_dev_name, sizeof(s_dev_name), "%04x:%04x %s", item->vid, item->pid,
             usb_host_test_driver_name(driver));
    note("%s open at %d baud", s_dev_name, CONFIG_JETKVM_USB_HOST_TEST_BAUD);
    return ESP_OK;
}

static void serve_device(void)
{
    const jetkvm_serial_bridge_config_t config = {
        .port = JETKVM_SERIAL_BRIDGE_DEFAULT_PORT,
        .backend = {.write = backend_write, .read = backend_read},
        .peer_allowed = local_peer,
    };
    if (jetkvm_serial_bridge_open(&s_bridge, &config) != 0) {
        note("bridge not started on port %d", JETKVM_SERIAL_BRIDGE_DEFAULT_PORT);
        return;
    }
    note("bridge listening on port %d", JETKVM_SERIAL_BRIDGE_DEFAULT_PORT);
    bool had_client = false;
    while (!jetkvm_serial_bridge_backend_failed(s_bridge)) {
        jetkvm_serial_bridge_poll(s_bridge, 5);
        bool has_client = jetkvm_serial_bridge_has_client(s_bridge);
        if (has_client != had_client) {
            note("bridge client %s", has_client ? "connected" : "gone");
            had_client = has_client;
        }
    }
    jetkvm_serial_bridge_close(s_bridge);
    s_bridge = NULL;
    note("bridge closed: %s", s_dev_gone ? "device unplugged" : "serial error");
}

static void app_task(void *arg)
{
    (void)arg;
    new_device_t item;
    for (;;) {
        xQueueReceive(s_new_devices, &item, portMAX_DELAY);
        s_dev_gone = false;
        xStreamBufferReset(s_rx);
        if (open_device(&item) != ESP_OK) {
            continue;
        }
        serve_device();
        cdc_acm_host_close(s_dev);
        s_dev = NULL;
        snprintf(s_dev_name, sizeof(s_dev_name), "none");
    }
}

static void usb_lib_task(void *arg)
{
    (void)arg;
    const usb_host_config_t host_config = {
        .root_port_unpowered = true,
        .peripheral_map = BIT1,
        .fsls_only = true,
    };
    esp_err_t err = usb_host_install(&host_config);
    if (err != ESP_OK) {
        note("USB host not installed: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
    }
    /* The library wires the FS controller to FSLS PHY 1 (GPIO 26/27, not on
     * any connector). Swapping puts it on PHY 0, the EXT connector, and puts
     * the disconnected USB Serial/JTAG on PHY 1. */
    usb_wrap_ll_phy_select(&USB_WRAP, 0);
    gpio_set_drive_capability(USB_INT_PHY0_DP_GPIO_NUM, GPIO_DRIVE_CAP_3);
    gpio_set_drive_capability(USB_INT_PHY0_DM_GPIO_NUM, GPIO_DRIVE_CAP_3);
    const cdc_acm_host_driver_config_t cdc_config = {
        .driver_task_stack_size = 4096,
        .driver_task_priority = 6,
        .xCoreID = tskNO_AFFINITY,
        .new_dev_cb = new_device,
    };
    err = cdc_acm_host_install(&cdc_config);
    if (err != ESP_OK) {
        note("CDC-ACM driver not installed: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
    }
    err = usb_host_lib_set_root_port_power(true);
    note("USB host on the EXT port (FS controller on FSLS PHY 0): %s", esp_err_to_name(err));
    for (;;) {
        uint32_t flags = 0;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE) {
            note("all devices gone");
        }
    }
}

static void send_text(int fd, const char *text, size_t len)
{
    while (len > 0) {
        ssize_t n = send(fd, text, len, 0);
        if (n <= 0) {
            return;
        }
        text += n;
        len -= (size_t)n;
    }
}

static void report_task(void *arg)
{
    (void)arg;
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(REPORT_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (listen_fd < 0 || bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(listen_fd, 2) < 0) {
        note("report not started on port %d", REPORT_PORT);
        vTaskDelete(NULL);
    }
    static char head[256];
    static usb_host_test_log_t copy;
    for (;;) {
        struct sockaddr_in peer;
        socklen_t peer_len = sizeof(peer);
        int fd = accept(listen_fd, (struct sockaddr *)&peer, &peer_len);
        if (fd < 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (local_peer(peer.sin_addr.s_addr, NULL)) {
            int n = snprintf(head, sizeof(head),
                             "usb debugging: %s\ndevice: %s\nbridge client: %s\n"
                             "from device: %lu bytes (%lu dropped)\nto device: %lu bytes\n\n",
                             jetkvm_usb_debugging_active() ? "on (USB host not started)" : "off",
                             s_dev_name,
                             s_bridge && jetkvm_serial_bridge_has_client(s_bridge) ? "yes" : "no",
                             (unsigned long)s_rx_bytes, (unsigned long)s_rx_dropped,
                             (unsigned long)s_tx_bytes);
            xSemaphoreTake(s_log_lock, portMAX_DELAY);
            copy = s_log;
            xSemaphoreGive(s_log_lock);
            send_text(fd, head, n < 0 ? 0 : (size_t)n < sizeof(head) ? (size_t)n : sizeof(head) - 1);
            send_text(fd, copy.text, copy.len);
        }
        close(fd);
    }
}

void jetkvm_usb_host_test_start(void)
{
    s_log_lock = xSemaphoreCreateMutex();
    s_new_devices = xQueueCreate(4, sizeof(new_device_t));
    s_rx = xStreamBufferCreate(RX_BUFFER_SIZE, 1);
    if (!s_log_lock || !s_new_devices || !s_rx) {
        ESP_LOGE(TAG, "no memory");
        return;
    }
    xTaskCreate(report_task, "usb_test_report", 4096, NULL, 3, NULL);
    if (jetkvm_usb_debugging_active()) {
        note("USB debugging is on, so the EXT port stays a USB Serial/JTAG device. "
             "Turn USB debugging off and restart.");
        return;
    }
    xTaskCreate(app_task, "usb_test_app", 4096, NULL, 4, NULL);
    xTaskCreate(usb_lib_task, "usb_test_lib", 4096, NULL, 7, NULL);
}

#else

void jetkvm_usb_host_test_start(void)
{
}

#endif
