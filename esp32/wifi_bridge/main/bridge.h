/* Wi-Fi bridge: forwards TDOF commands from a TCP client to the display.
 *
 * A client speaks the USB protocol unchanged: each command is the 512-byte
 * header (magic, cmd|flags, seq, payload_len, args, inline data) followed by
 * payload_len bytes; the bridge answers with the display's 64-byte reply.
 * Payloads stream straight from the socket to USB, nothing is buffered whole.
 * Only one client at a time; a new one waits until the previous disconnects. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BRIDGE_PORT 5410

typedef struct {
    bool active;
    char peer[24];
    uint32_t sessions, commands, errors;
    uint64_t bytes;
} bridge_stats_t;

void bridge_start(void);
bool bridge_active(void);
/* An application that also draws on the display reports when it has stopped
 * touching it; the bridge waits up to 2.5 s for this before serving a client. */
void bridge_set_parked(bool parked);
/* Bumps every time a client disconnects, so local drawing knows to re-sync. */
uint32_t bridge_epoch(void);
void bridge_get_stats(bridge_stats_t *out);
