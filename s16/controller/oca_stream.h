#ifndef S16_OCA_STREAM_H
#define S16_OCA_STREAM_H

#include <stdbool.h>
#include <stdint.h>
#include "oca_model.h"

/* Serialize with lease refresh and other control-bus writers. Slots 0/1 are
 * capture streams, slot 2 is the XLR Out 1..8 return. Group zero disconnects. */
typedef bool (*s16_config_write)(void *, uint32_t selector, uint32_t value);
struct s16_route_writer {
    uint32_t group[S16_OCA_STREAM_COUNT], ssrc[2];
    uint16_t port[S16_OCA_STREAM_COUNT];
    bool valid[S16_OCA_STREAM_COUNT];
};
/* Zero state on startup/FPGA reset. SSRCs are per-device, allocated by the
 * session owner. On failure leave audio revoked and retry before rearming. */
bool s16_oca_sync_routes(struct s16_route_writer *, const uint32_t ssrc[2],
                         s16_config_write write, void *ctx);

#endif
