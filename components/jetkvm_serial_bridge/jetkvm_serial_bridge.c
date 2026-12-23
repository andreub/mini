#include "jetkvm_serial_bridge.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

typedef struct {
    uint8_t data[JETKVM_SERIAL_BRIDGE_BUFFER_SIZE];
    size_t len;
} buffer_t;

struct jetkvm_serial_bridge {
    jetkvm_serial_bridge_config_t config;
    int listen_fd;
    int client_fd;
    uint16_t port;
    bool backend_failed;
    buffer_t to_backend;
    buffer_t to_client;
};

static void consume(buffer_t *buffer, size_t n)
{
    memmove(buffer->data, buffer->data + n, buffer->len - n);
    buffer->len -= n;
}

static int set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void drop_client(jetkvm_serial_bridge_t *bridge)
{
    if (bridge->client_fd >= 0) {
        close(bridge->client_fd);
        bridge->client_fd = -1;
    }
    bridge->to_backend.len = 0;
    bridge->to_client.len = 0;
}

static void set_option(int fd, int level, int name, int value)
{
    setsockopt(fd, level, name, &value, sizeof(value));
}

/* A half-open link after a Wi-Fi drop would otherwise hold the only slot. */
static void tune_client(int fd)
{
    set_option(fd, SOL_SOCKET, SO_KEEPALIVE, 1);
    set_option(fd, IPPROTO_TCP, TCP_NODELAY, 1);
#ifdef TCP_KEEPIDLE
    set_option(fd, IPPROTO_TCP, TCP_KEEPIDLE, 10);
#elif defined(TCP_KEEPALIVE)
    set_option(fd, IPPROTO_TCP, TCP_KEEPALIVE, 10);
#endif
#ifdef TCP_KEEPINTVL
    set_option(fd, IPPROTO_TCP, TCP_KEEPINTVL, 5);
#endif
#ifdef TCP_KEEPCNT
    set_option(fd, IPPROTO_TCP, TCP_KEEPCNT, 3);
#endif
#ifdef SO_NOSIGPIPE
    set_option(fd, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
}

static void accept_client(jetkvm_serial_bridge_t *bridge)
{
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof(peer);
    int fd = accept(bridge->listen_fd, (struct sockaddr *)&peer, &peer_len);
    if (fd < 0) {
        return;
    }
    bool allowed = peer.sin_family == AF_INET &&
                   (!bridge->config.peer_allowed ||
                    bridge->config.peer_allowed(peer.sin_addr.s_addr, bridge->config.peer_ctx));
    if (!allowed || set_nonblocking(fd) < 0) {
        close(fd);
        return;
    }
    /* Two hosts driving one coordinator would corrupt the Zigbee network. */
    drop_client(bridge);
    tune_client(fd);
    bridge->client_fd = fd;
}

static void fail_backend(jetkvm_serial_bridge_t *bridge)
{
    bridge->backend_failed = true;
    drop_client(bridge);
}

static void pump_backend(jetkvm_serial_bridge_t *bridge)
{
    const jetkvm_serial_bridge_backend_t *backend = &bridge->config.backend;
    if (bridge->backend_failed) {
        return;
    }
    while (bridge->to_backend.len > 0) {
        int n = backend->write(backend->ctx, bridge->to_backend.data, bridge->to_backend.len);
        if (n < 0) {
            fail_backend(bridge);
            return;
        }
        if (n == 0) {
            break;
        }
        consume(&bridge->to_backend, (size_t)n);
    }
    for (;;) {
        buffer_t *out = &bridge->to_client;
        size_t room = sizeof(out->data) - out->len;
        if (room == 0) {
            break;
        }
        int n = backend->read(backend->ctx, out->data + out->len, room);
        if (n < 0) {
            fail_backend(bridge);
            return;
        }
        if (n == 0) {
            break;
        }
        /* Frames sent while nobody listens would reach the next host out of context. */
        if (bridge->client_fd >= 0) {
            out->len += (size_t)n;
        }
    }
}

static void flush_client(jetkvm_serial_bridge_t *bridge)
{
    while (bridge->client_fd >= 0 && bridge->to_client.len > 0) {
        ssize_t n = send(bridge->client_fd, bridge->to_client.data, bridge->to_client.len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                drop_client(bridge);
            }
            return;
        }
        consume(&bridge->to_client, (size_t)n);
    }
}

static void read_client(jetkvm_serial_bridge_t *bridge)
{
    buffer_t *in = &bridge->to_backend;
    size_t room = sizeof(in->data) - in->len;
    if (room == 0) {
        return;
    }
    ssize_t n = recv(bridge->client_fd, in->data + in->len, room, 0);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        drop_client(bridge);
        return;
    }
    if (n > 0) {
        in->len += (size_t)n;
    }
}

int jetkvm_serial_bridge_open(jetkvm_serial_bridge_t **out, const jetkvm_serial_bridge_config_t *config)
{
    *out = NULL;
    if (!config->backend.write || !config->backend.read) {
        errno = EINVAL;
        return -1;
    }
    jetkvm_serial_bridge_t *bridge = calloc(1, sizeof(*bridge));
    if (!bridge) {
        errno = ENOMEM;
        return -1;
    }
    bridge->config = *config;
    bridge->client_fd = -1;
    bridge->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (bridge->listen_fd < 0) {
        free(bridge);
        return -1;
    }
    set_option(bridge->listen_fd, SOL_SOCKET, SO_REUSEADDR, 1);
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(config->port),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    socklen_t addr_len = sizeof(addr);
    if (bind(bridge->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(bridge->listen_fd, 2) < 0 ||
        set_nonblocking(bridge->listen_fd) < 0 ||
        getsockname(bridge->listen_fd, (struct sockaddr *)&addr, &addr_len) < 0) {
        int saved = errno;
        close(bridge->listen_fd);
        free(bridge);
        errno = saved;
        return -1;
    }
    bridge->port = ntohs(addr.sin_port);
    *out = bridge;
    return 0;
}

void jetkvm_serial_bridge_poll(jetkvm_serial_bridge_t *bridge, int timeout_ms)
{
    pump_backend(bridge);
    flush_client(bridge);

    fd_set readable;
    fd_set writable;
    FD_ZERO(&readable);
    FD_ZERO(&writable);
    FD_SET(bridge->listen_fd, &readable);
    int max_fd = bridge->listen_fd;
    if (bridge->client_fd >= 0) {
        if (bridge->to_backend.len < sizeof(bridge->to_backend.data)) {
            FD_SET(bridge->client_fd, &readable);
        }
        if (bridge->to_client.len > 0) {
            FD_SET(bridge->client_fd, &writable);
        }
        if (bridge->client_fd > max_fd) {
            max_fd = bridge->client_fd;
        }
    }
    struct timeval timeout = {
        .tv_sec = timeout_ms / 1000,
        .tv_usec = (timeout_ms % 1000) * 1000,
    };
    if (select(max_fd + 1, &readable, &writable, NULL, &timeout) <= 0) {
        return;
    }
    int polled_fd = bridge->client_fd;
    if (FD_ISSET(bridge->listen_fd, &readable)) {
        accept_client(bridge);
    }
    if (polled_fd >= 0 && bridge->client_fd == polled_fd && FD_ISSET(polled_fd, &readable)) {
        read_client(bridge);
    }
    pump_backend(bridge);
    flush_client(bridge);
}

void jetkvm_serial_bridge_close(jetkvm_serial_bridge_t *bridge)
{
    if (!bridge) {
        return;
    }
    drop_client(bridge);
    close(bridge->listen_fd);
    free(bridge);
}

uint16_t jetkvm_serial_bridge_port(const jetkvm_serial_bridge_t *bridge)
{
    return bridge->port;
}

bool jetkvm_serial_bridge_has_client(const jetkvm_serial_bridge_t *bridge)
{
    return bridge->client_fd >= 0;
}

bool jetkvm_serial_bridge_backend_failed(const jetkvm_serial_bridge_t *bridge)
{
    return bridge->backend_failed;
}

bool jetkvm_serial_bridge_same_subnet(uint32_t peer_ipv4, uint32_t local_ipv4, uint32_t netmask)
{
    if (local_ipv4 == 0 || netmask == 0) {
        return false;
    }
    return (peer_ipv4 & netmask) == (local_ipv4 & netmask);
}
