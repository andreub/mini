#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include "jetkvm_serial_bridge.h"

#define FAKE_SIZE (128 * 1024)

typedef struct {
    uint8_t written[FAKE_SIZE];
    size_t written_len;
    size_t accept_per_call;
    uint8_t pending[FAKE_SIZE];
    size_t pending_len;
    size_t pending_off;
    bool broken;
} fake_radio_t;

static int fake_write(void *ctx, const uint8_t *data, size_t len)
{
    fake_radio_t *radio = ctx;
    if (radio->broken) {
        return -1;
    }
    size_t n = len < radio->accept_per_call ? len : radio->accept_per_call;
    assert(radio->written_len + n <= sizeof(radio->written));
    memcpy(radio->written + radio->written_len, data, n);
    radio->written_len += n;
    return (int)n;
}

static int fake_read(void *ctx, uint8_t *data, size_t len)
{
    fake_radio_t *radio = ctx;
    if (radio->broken) {
        return -1;
    }
    size_t left = radio->pending_len - radio->pending_off;
    size_t n = len < left ? len : left;
    memcpy(data, radio->pending + radio->pending_off, n);
    radio->pending_off += n;
    return (int)n;
}

static void radio_says(fake_radio_t *radio, const void *data, size_t len)
{
    assert(radio->pending_len + len <= sizeof(radio->pending));
    memcpy(radio->pending + radio->pending_len, data, len);
    radio->pending_len += len;
}

typedef struct {
    bool allow;
    uint32_t last_peer;
} filter_t;

static bool filter(uint32_t peer, void *ctx)
{
    filter_t *f = ctx;
    f->last_peer = peer;
    return f->allow;
}

static fake_radio_t radio;
static filter_t peer_filter;

static jetkvm_serial_bridge_t *start(void)
{
    memset(&radio, 0, sizeof(radio));
    radio.accept_per_call = SIZE_MAX;
    peer_filter = (filter_t){.allow = true};
    jetkvm_serial_bridge_config_t config = {
        .port = 0,
        .backend = {.write = fake_write, .read = fake_read, .ctx = &radio},
        .peer_allowed = filter,
        .peer_ctx = &peer_filter,
    };
    jetkvm_serial_bridge_t *bridge;
    assert(jetkvm_serial_bridge_open(&bridge, &config) == 0);
    assert(jetkvm_serial_bridge_port(bridge) != 0);
    assert(!jetkvm_serial_bridge_has_client(bridge));
    return bridge;
}

static void spin(jetkvm_serial_bridge_t *bridge, int rounds)
{
    for (int i = 0; i < rounds; i++) {
        jetkvm_serial_bridge_poll(bridge, 1);
    }
}

static int connect_to(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(port)};
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return fd;
}

static int connect_and_accept(jetkvm_serial_bridge_t *bridge)
{
    int fd = connect_to(jetkvm_serial_bridge_port(bridge));
    assert(fd >= 0);
    spin(bridge, 5);
    return fd;
}

static size_t receive(jetkvm_serial_bridge_t *bridge, int fd, uint8_t *out, size_t want)
{
    size_t got = 0;
    time_t deadline = time(NULL) + 20;
    while (got < want && time(NULL) < deadline) {
        jetkvm_serial_bridge_poll(bridge, 1);
        ssize_t n = recv(fd, out + got, want - got, 0);
        if (n > 0) {
            got += (size_t)n;
        }
    }
    return got;
}

static bool closed_by_peer(jetkvm_serial_bridge_t *bridge, int fd)
{
    uint8_t byte;
    for (int i = 0; i < 200; i++) {
        jetkvm_serial_bridge_poll(bridge, 1);
        ssize_t n = recv(fd, &byte, 1, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            return true;
        }
    }
    return false;
}

static void test_bytes_pass_unchanged(void)
{
    jetkvm_serial_bridge_t *bridge = start();
    int fd = connect_and_accept(bridge);
    assert(jetkvm_serial_bridge_has_client(bridge));
    assert(peer_filter.last_peer == htonl(INADDR_LOOPBACK));

    const uint8_t frame[] = {0xde, 0xad, 0x00, 0x7e, 0x0d, 0x0a, 0xff};
    assert(send(fd, frame, sizeof(frame), 0) == (ssize_t)sizeof(frame));
    for (int i = 0; i < 200 && radio.written_len < sizeof(frame); i++) {
        jetkvm_serial_bridge_poll(bridge, 1);
    }
    assert(radio.written_len == sizeof(frame));
    assert(!memcmp(radio.written, frame, sizeof(frame)));

    const uint8_t reply[] = {0x00, 0x01, 0x80, 0xfe};
    radio_says(&radio, reply, sizeof(reply));
    uint8_t got[sizeof(reply)];
    assert(receive(bridge, fd, got, sizeof(got)) == sizeof(reply));
    assert(!memcmp(got, reply, sizeof(reply)));

    close(fd);
    jetkvm_serial_bridge_close(bridge);
}

static void test_new_client_replaces_old(void)
{
    jetkvm_serial_bridge_t *bridge = start();
    int first = connect_and_accept(bridge);
    int second = connect_and_accept(bridge);
    assert(closed_by_peer(bridge, first));
    assert(jetkvm_serial_bridge_has_client(bridge));

    radio_says(&radio, "hi", 2);
    uint8_t got[2];
    assert(receive(bridge, second, got, 2) == 2 && !memcmp(got, "hi", 2));

    close(first);
    close(second);
    jetkvm_serial_bridge_close(bridge);
}

static void test_refused_peer_is_closed(void)
{
    jetkvm_serial_bridge_t *bridge = start();
    peer_filter.allow = false;
    int fd = connect_and_accept(bridge);
    assert(!jetkvm_serial_bridge_has_client(bridge));
    send(fd, "x", 1, 0);
    assert(closed_by_peer(bridge, fd));
    assert(radio.written_len == 0);

    peer_filter.allow = true;
    int allowed = connect_and_accept(bridge);
    assert(jetkvm_serial_bridge_has_client(bridge));

    close(fd);
    close(allowed);
    jetkvm_serial_bridge_close(bridge);
}

static void test_radio_output_without_client_is_dropped(void)
{
    jetkvm_serial_bridge_t *bridge = start();
    radio_says(&radio, "stale", 5);
    spin(bridge, 5);
    assert(radio.pending_off == radio.pending_len);

    int fd = connect_and_accept(bridge);
    radio_says(&radio, "new", 3);
    uint8_t got[8];
    assert(receive(bridge, fd, got, 3) == 3 && !memcmp(got, "new", 3));
    assert(recv(fd, got, sizeof(got), 0) < 0);

    close(fd);
    jetkvm_serial_bridge_close(bridge);
}

static void test_slow_radio_loses_nothing(void)
{
    jetkvm_serial_bridge_t *bridge = start();
    int fd = connect_and_accept(bridge);
    radio.accept_per_call = 0;

    static uint8_t data[64 * 1024];
    for (size_t i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)(i * 31 + 7);
    }
    size_t sent = 0;
    for (int i = 0; i < 2000 && sent < sizeof(data); i++) {
        ssize_t n = send(fd, data + sent, sizeof(data) - sent, 0);
        if (n > 0) {
            sent += (size_t)n;
        }
        jetkvm_serial_bridge_poll(bridge, 1);
    }
    assert(sent == sizeof(data));
    spin(bridge, 50);
    assert(radio.written_len == 0);
    radio.accept_per_call = 13;
    for (int i = 0; i < 20000 && radio.written_len < sizeof(data); i++) {
        jetkvm_serial_bridge_poll(bridge, 0);
    }
    assert(radio.written_len == sizeof(data));
    assert(!memcmp(radio.written, data, sizeof(data)));

    close(fd);
    jetkvm_serial_bridge_close(bridge);
}

static void test_slow_client_loses_nothing(void)
{
    jetkvm_serial_bridge_t *bridge = start();
    int fd = connect_and_accept(bridge);
    int small = 16 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));

    static uint8_t data[96 * 1024];
    for (size_t i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)(i * 17 + 3);
    }
    radio_says(&radio, data, sizeof(data));
    spin(bridge, 50);
    assert(radio.pending_off < radio.pending_len);

    static uint8_t got[sizeof(data)];
    assert(receive(bridge, fd, got, sizeof(got)) == sizeof(data));
    assert(!memcmp(got, data, sizeof(data)));

    close(fd);
    jetkvm_serial_bridge_close(bridge);
}

static void test_broken_radio_drops_client(void)
{
    jetkvm_serial_bridge_t *bridge = start();
    int fd = connect_and_accept(bridge);
    radio.broken = true;
    assert(closed_by_peer(bridge, fd));
    assert(jetkvm_serial_bridge_backend_failed(bridge));
    assert(!jetkvm_serial_bridge_has_client(bridge));

    close(fd);
    jetkvm_serial_bridge_close(bridge);
}

static void test_close_stops_listening(void)
{
    jetkvm_serial_bridge_t *bridge = start();
    uint16_t port = jetkvm_serial_bridge_port(bridge);
    int fd = connect_and_accept(bridge);
    jetkvm_serial_bridge_close(bridge);

    uint8_t byte;
    for (int i = 0; i < 200; i++) {
        ssize_t n = recv(fd, &byte, 1, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            break;
        }
        usleep(1000);
    }
    assert(recv(fd, &byte, 1, 0) <= 0);
    close(fd);
    assert(connect_to(port) < 0);
}

static void test_open_rejects_missing_backend(void)
{
    jetkvm_serial_bridge_config_t config = {.port = 0};
    jetkvm_serial_bridge_t *bridge = (jetkvm_serial_bridge_t *)1;
    assert(jetkvm_serial_bridge_open(&bridge, &config) < 0);
    assert(errno == EINVAL && bridge == NULL);
}

static void test_open_reports_port_in_use(void)
{
    jetkvm_serial_bridge_t *first = start();
    jetkvm_serial_bridge_config_t config = {
        .port = jetkvm_serial_bridge_port(first),
        .backend = {.write = fake_write, .read = fake_read, .ctx = &radio},
    };
    jetkvm_serial_bridge_t *second;
    assert(jetkvm_serial_bridge_open(&second, &config) < 0);
    assert(errno == EADDRINUSE && second == NULL);
    jetkvm_serial_bridge_close(first);
}

static uint32_t ip(const char *text)
{
    struct in_addr addr;
    assert(inet_pton(AF_INET, text, &addr) == 1);
    return addr.s_addr;
}

static void test_same_subnet(void)
{
    uint32_t local = ip("192.168.1.20");
    uint32_t mask = ip("255.255.255.0");
    assert(jetkvm_serial_bridge_same_subnet(ip("192.168.1.5"), local, mask));
    assert(!jetkvm_serial_bridge_same_subnet(ip("192.168.2.5"), local, mask));
    assert(!jetkvm_serial_bridge_same_subnet(ip("100.64.0.7"), local, mask));
    assert(!jetkvm_serial_bridge_same_subnet(ip("192.168.1.5"), 0, mask));
    assert(!jetkvm_serial_bridge_same_subnet(ip("192.168.1.5"), local, 0));
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_bytes_pass_unchanged();
    test_new_client_replaces_old();
    test_refused_peer_is_closed();
    test_radio_output_without_client_is_dropped();
    test_slow_radio_loses_nothing();
    test_slow_client_loses_nothing();
    test_broken_radio_drops_client();
    test_close_stops_listening();
    test_open_rejects_missing_backend();
    test_open_reports_port_in_use();
    test_same_subnet();
    puts("jetkvm_serial_bridge host tests passed");
    return 0;
}
