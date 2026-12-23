#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define JETKVM_SERIAL_BRIDGE_DEFAULT_PORT 6638
#define JETKVM_SERIAL_BRIDGE_BUFFER_SIZE 1024

/*
 * Both calls must not block. write returns the bytes it took (0 when the
 * radio is busy), read the bytes it gave (0 when none are waiting); either
 * returns -1 when the radio is gone. The backend has no descriptor to wait
 * on, so poll's timeout is also the radio-to-network latency.
 */
typedef struct {
    int (*write)(void *ctx, const uint8_t *data, size_t len);
    int (*read)(void *ctx, uint8_t *data, size_t len);
    void *ctx;
} jetkvm_serial_bridge_backend_t;

/* Addresses are in network byte order. */
typedef bool (*jetkvm_serial_bridge_peer_filter_t)(uint32_t peer_ipv4, void *ctx);

typedef struct {
    uint16_t port;
    jetkvm_serial_bridge_backend_t backend;
    jetkvm_serial_bridge_peer_filter_t peer_allowed;
    void *peer_ctx;
} jetkvm_serial_bridge_config_t;

typedef struct jetkvm_serial_bridge jetkvm_serial_bridge_t;

/* Returns 0 and starts listening, or -1 with errno set. */
int jetkvm_serial_bridge_open(jetkvm_serial_bridge_t **out, const jetkvm_serial_bridge_config_t *config);
void jetkvm_serial_bridge_poll(jetkvm_serial_bridge_t *bridge, int timeout_ms);
void jetkvm_serial_bridge_close(jetkvm_serial_bridge_t *bridge);

uint16_t jetkvm_serial_bridge_port(const jetkvm_serial_bridge_t *bridge);
bool jetkvm_serial_bridge_has_client(const jetkvm_serial_bridge_t *bridge);
bool jetkvm_serial_bridge_backend_failed(const jetkvm_serial_bridge_t *bridge);

bool jetkvm_serial_bridge_same_subnet(uint32_t peer_ipv4, uint32_t local_ipv4, uint32_t netmask);
