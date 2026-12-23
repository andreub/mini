# Serial bridge

Passes bytes unchanged between one TCP client and a serial radio, so Zigbee2MQTT or ZHA on another host can drive a Zigbee coordinator attached to the Mini (`tcp://<mini>:6638` in Zigbee2MQTT, `socket://<mini>:6638` in ZHA). Nothing in the firmware starts it yet: it needs a radio backend first, a USB serial dongle on the EXT port or esp-coordinator on the Mini W's ESP32-C5.

## Behaviour

- **One client.** A new connection closes the previous one: two hosts on one coordinator would corrupt the Zigbee network, and after a Wi-Fi drop the old link may be half open. TCP keepalive (10 s idle, 3 probes 5 s apart) also closes dead links.
- **Peer filter.** `peer_allowed` decides each connection. The socket gives full control of the Zigbee network, including its key, so the caller should allow only the local subnet (`jetkvm_serial_bridge_same_subnet()`), which leaves out Tailscale and WireGuard peers. IPv4 only.
- **No buffering beyond 1 KiB each way.** When the radio or the client is slow the bridge stops reading from the other side, so TCP flow control holds the data back and nothing is dropped.
- **Radio output with no client is dropped**, and both buffers are cleared on each new connection, so a new host never sees the end of an old exchange.
- **A failed backend** (`read` or `write` returns -1) closes the client and is not called again; `jetkvm_serial_bridge_backend_failed()` reports it, and the caller reopens the bridge.

## Use

The bridge is single-threaded. Open it, then call `jetkvm_serial_bridge_poll()` in a loop from one task. The backend's `read` and `write` must not block; a backend whose driver delivers data from a callback keeps it in its own buffer. The radio has no descriptor to wait on, so the poll timeout is also the radio-to-network latency: a few milliseconds is enough for Zigbee.

Host tests: `bash components/jetkvm_serial_bridge/tests/run_host_test.sh` (fake radio, loopback sockets).
