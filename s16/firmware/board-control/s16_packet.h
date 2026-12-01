#ifndef S16_PACKET_H
#define S16_PACKET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define S16_PACKET_MIN 14u
#define S16_PACKET_MAX 1518u

/* One serialized owner. Callbacks execute complete wire transactions. */
struct s16_packet_bus {
    void *context;
    uint32_t (*read)(void *, uint32_t selector);
    void (*write)(void *, uint32_t selector, uint32_t word);
};

struct s16_packet_stamp {
    uint64_t seconds;
    uint32_t nanoseconds;
    bool valid;
};

struct s16_packet_event {
    struct s16_packet_stamp stamp;
    uint8_t port;
    bool ok;
};

bool s16_packet_probe(const struct s16_packet_bus *);
/* Return bytes copied, 0 if idle, or -1 if held but too large for the caller.
 * On -1 no bytes are copied and the caller may retry or explicitly discard. */
int s16_packet_receive(const struct s16_packet_bus *, uint8_t *, size_t, struct s16_packet_event *);
/* Read a bounded range without releasing the RX slot, e.g. for classification
 * after receive returns -1. A later receive still starts at byte zero. */
bool s16_packet_peek(const struct s16_packet_bus *, uint8_t *, size_t offset, size_t n);
void s16_packet_discard(const struct s16_packet_bus *);
bool s16_packet_send(const struct s16_packet_bus *, const uint8_t *, size_t, unsigned port);
bool s16_packet_completion(const struct s16_packet_bus *, struct s16_packet_event *);
struct s16_packet_stamp s16_packet_clock_snapshot(const struct s16_packet_bus *);

#endif
