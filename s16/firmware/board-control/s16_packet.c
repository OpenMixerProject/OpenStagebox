#include "s16_packet.h"

enum {
    BASE = 0x01000000,
    RX_READY = 1u << 0, RX_TS = 1u << 1, RX_PORT = 1u << 8,
    TX_BUSY = 1u << 3, TX_EVENT = 1u << 4, TX_OK = 1u << 5,
    TX_TS = 1u << 6, TX_REJECTED = 1u << 7, TX_PORT = 1u << 9,
};

static uint32_t read_reg(const struct s16_packet_bus *bus, uint32_t offset)
{
    return bus->read(bus->context, BASE + offset);
}

static void write_reg(const struct s16_packet_bus *bus, uint32_t offset, uint32_t value)
{
    bus->write(bus->context, BASE + offset, value);
}

static struct s16_packet_stamp timestamp(const struct s16_packet_bus *bus, unsigned first, bool valid)
{
    if (!valid)
        return (struct s16_packet_stamp){0};
    uint32_t lo = read_reg(bus, first);
    uint32_t hi = read_reg(bus, first + 1);
    uint32_t ns = read_reg(bus, first + 2);
    if (hi > UINT16_MAX || ns >= 1000000000u)
        return (struct s16_packet_stamp){0};
    return (struct s16_packet_stamp){((uint64_t)hi << 32) | lo, ns, true};
}

bool s16_packet_probe(const struct s16_packet_bus *bus)
{
    return read_reg(bus, 16) == 0x504b5401u;
}

void s16_packet_discard(const struct s16_packet_bus *bus)
{
    write_reg(bus, 24, 1);
}

static void copy_rx(const struct s16_packet_bus *bus, uint8_t *data, size_t offset, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        write_reg(bus, 19, offset + i);
        data[i] = (uint8_t)read_reg(bus, 20);
    }
}

bool s16_packet_peek(const struct s16_packet_bus *bus, uint8_t *data, size_t offset, size_t n)
{
    if (!(read_reg(bus, 17) & RX_READY)) return false;
    uint32_t length = read_reg(bus, 18);
    if (length < S16_PACKET_MIN || length > S16_PACKET_MAX || offset > length || n > length - offset)
        return false;
    copy_rx(bus, data, offset, n);
    return true;
}

int s16_packet_receive(const struct s16_packet_bus *bus, uint8_t *frame, size_t capacity,
                       struct s16_packet_event *event)
{
    uint32_t status = read_reg(bus, 17);
    if (!(status & RX_READY))
        return 0;
    uint32_t length = read_reg(bus, 18);
    if (length < S16_PACKET_MIN || length > S16_PACKET_MAX || length > capacity)
        return -1;
    copy_rx(bus, frame, 0, length);
    *event = (struct s16_packet_event){timestamp(bus, 21, status & RX_TS), !!(status & RX_PORT), true};
    s16_packet_discard(bus);
    return (int)length;
}

bool s16_packet_send(const struct s16_packet_bus *bus, const uint8_t *frame, size_t length, unsigned port)
{
    if (length < S16_PACKET_MIN || length > S16_PACKET_MAX || port > 1 ||
        (read_reg(bus, 17) & (TX_BUSY | TX_EVENT)))
        return false;
    write_reg(bus, 26, 2); /* Start from empty staging, not a prior partial attempt. */
    write_reg(bus, 17, 2);
    for (size_t i = 0; i < length; ++i)
        write_reg(bus, 25, frame[i]);
    write_reg(bus, 26, 1u | (port << 8));
    return !(read_reg(bus, 17) & TX_REJECTED);
}

bool s16_packet_completion(const struct s16_packet_bus *bus, struct s16_packet_event *event)
{
    uint32_t status = read_reg(bus, 17);
    if (!(status & TX_EVENT))
        return false;
    *event = (struct s16_packet_event){timestamp(bus, 27, (status & (TX_OK | TX_TS)) == (TX_OK | TX_TS)),
                                       !!(status & TX_PORT), !!(status & TX_OK)};
    write_reg(bus, 26, 4);
    return true;
}

struct s16_packet_stamp s16_packet_clock_snapshot(const struct s16_packet_bus *bus)
{
    write_reg(bus, 8, 4);
    return timestamp(bus, 5, true);
}
