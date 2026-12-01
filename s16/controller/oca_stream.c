#include "oca_stream.h"
#include "oca_model.h"

static bool apply_stream(unsigned slot, uint32_t group, uint16_t port,
                         uint32_t tx_ssrc, s16_config_write write, void *ctx)
{
    const uint32_t base = 0x01000000u;
    bool tx = slot < 2;
    if (!write || slot >= S16_OCA_STREAM_COUNT ||
        (group && ((group >> 28) != 14 || !port || (tx && !tx_ssrc))))
        return false;

    /* Byte writes are not atomic. Revoke audio before staging; enable the
     * slot last. Only the clock/lease owner is allowed to re-arm afterwards. */
    unsigned index = tx ? slot : 0;
    unsigned offset = 32 * index, enable = tx ? 6 : 0;
    uint32_t cfg = base + (tx ? 2 : 3);
    if (!write(ctx, base + 4, 0) || !write(ctx, cfg, (offset + enable) << 8))
        return false;
    unsigned size = tx ? 28 : 17;
    uint8_t bytes[28];
    for (unsigned i = 0; i < size; ++i) bytes[i] = 0;
    if (group) {
        for (unsigned i = 0; i < 4; ++i)
            bytes[(tx ? 1 : 0) + i] = (uint8_t)(group >> (24 - 8*i));
        for (unsigned ch = 0; ch < 8; ++ch)
            bytes[(tx ? 7 : 6) + ch] = (uint8_t)(8 * index + ch);
        bytes[tx ? 26 : 4] = (uint8_t)(port >> 8);
        bytes[tx ? 27 : 5] = (uint8_t)port;
        if (tx) {
            bytes[0] = (uint8_t)slot;
            bytes[5] = 8;
            bytes[6] = 48;
            for (unsigned i = 0; i < 4; ++i)
                bytes[16+i] = (uint8_t)(tx_ssrc >> (24 - 8*i));
        } else {
            bytes[14] = 8;
            bytes[15] = 96; /* From first sample: 1 ms to collect, 1 ms for delivery. */
            bytes[16] = 48;
        }
    }
    for (unsigned i = 0; i < size; ++i)
        if (i != enable && !write(ctx, cfg, ((offset + i) << 8) | bytes[i]))
            return false;
    return write(ctx, cfg, ((offset + enable) << 8) | bytes[enable]);
}

bool s16_oca_sync_routes(struct s16_route_writer *w, const uint32_t ssrc[2],
                         s16_config_write write, void *ctx)
{
    if (!w || !ssrc || !write || !ssrc[0] || !ssrc[1] || ssrc[0] == ssrc[1])
        return false;
    for (unsigned slot = 0; slot < S16_OCA_STREAM_COUNT; ++slot) {
        uint32_t group;
        uint16_t port;
        if (!s16_oca_stream(slot, &group, &port)) return false;
        if (w->valid[slot] && w->group[slot] == group && w->port[slot] == port &&
            (slot >= 2 || w->ssrc[slot] == ssrc[slot])) continue;
        w->valid[slot] = false;
        if (!apply_stream(slot, group, port, slot < 2 ? ssrc[slot] : 0, write, ctx))
            return false;
        w->group[slot] = group;
        w->port[slot] = port;
        if (slot < 2) w->ssrc[slot] = ssrc[slot];
        w->valid[slot] = true;
    }
    return true;
}
