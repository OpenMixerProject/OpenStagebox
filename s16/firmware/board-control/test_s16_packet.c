#include "s16_packet.h"

#include <assert.h>

struct fixture {
    unsigned rx_index, tx_count;
    uint32_t status;
    bool captured;
};

static uint32_t read_reg(void *context, uint32_t address)
{
    const struct fixture *f = context;
    switch (address - 0x01000000u) {
    case 16: return 0x504b5401u;
    case 17: return f->status;
    case 18: return 14;
    case 20: return 0xa0u + f->rx_index;
    case 5: assert(f->captured); return 0xabcdef10u;
    case 21: case 27: return 0x87654321u;
    case 6: case 22: case 28: return 0xfedcu;
    case 7: case 23: case 29: return 999999990u;
    default: assert(false); return 0;
    }
}

static void write_reg(void *context, uint32_t address, uint32_t value)
{
    struct fixture *f = context;
    switch (address - 0x01000000u) {
    case 8: assert(value == 4); f->captured = true; break;
    case 17: assert(value == 2); break;
    case 19: f->rx_index = value; break;
    case 24: assert(value == 1); f->status = 0; break;
    case 25: assert(value == 0xa0u + f->tx_count); ++f->tx_count; break;
    case 26:
        if (value == 2) f->tx_count = 0;
        else if (value == 4) f->status = 0;
        else {
            assert(value == 0x101 && f->tx_count == 14);
            f->status = 8;
        }
        break;
    default: assert(false);
    }
}

int main(void)
{
    struct fixture f = {.status = 0x103};
    const struct s16_packet_bus bus = {&f, read_reg, write_reg};
    struct s16_packet_event event;
    uint8_t frame[14] = {0};
    assert(s16_packet_probe(&bus));
    assert(s16_packet_receive(&bus, frame, 13, &event) == -1 && f.status == 0x103 && frame[0] == 0);
    assert(s16_packet_receive(&bus, frame, sizeof frame, &event) == 14 && f.status == 0);
    for (unsigned i = 0; i < sizeof frame; ++i) assert(frame[i] == 0xa0u + i);
    assert(event.port == 1 && event.ok && event.stamp.valid && event.stamp.seconds == 0xfedc87654321u);
    assert(event.stamp.nanoseconds == 999999990u);
    assert(!s16_packet_send(&bus, frame, 1519, 1));
    assert(!s16_packet_send(&bus, frame, sizeof frame, 2));
    assert(s16_packet_send(&bus, frame, sizeof frame, 1));
    assert(!s16_packet_send(&bus, frame, sizeof frame, 1) && !s16_packet_completion(&bus, &event));
    f.status = 0x270;
    assert(s16_packet_completion(&bus, &event) && event.ok && event.stamp.valid && event.port == 1);
    assert(event.stamp.seconds == 0xfedc87654321u && f.status == 0);
    f.status = 0x210;
    assert(s16_packet_completion(&bus, &event) && !event.ok && !event.stamp.valid && event.port == 1);
    struct s16_packet_stamp clock = s16_packet_clock_snapshot(&bus);
    assert(clock.valid && clock.seconds == 0xfedcabcdef10u && clock.nanoseconds == 999999990u);
}
