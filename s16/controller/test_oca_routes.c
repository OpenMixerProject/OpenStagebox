#include <assert.h>
#include <stdio.h>
#include "oca_model.h"
#include "oca_stream.h"
#include "oca_wire.h"

/* Print the board register transactions from real OCP.1 route setters for
 * replay through the FPGA's serial pins by tb_s16_p0aja. */
static void set(unsigned ono, uint32_t value, unsigned width)
{
    uint8_t cmd[31] = {0x3b,0,1,0,0,0,0,1,0,1, 0,0,0,0,0,0,0,123,0,0,0,0,0,5,0,2,1};
    cmd[6] = 26 + width;
    cmd[13] = 17 + width;
    cmd[20] = ono >> 8; cmd[21] = ono;
    for (unsigned i = 0; i < width; ++i) cmd[27+i] = value >> (8*(width-1-i));
    uint8_t reply[20];
    assert(s16_oca_pdu(cmd, 27+width, reply, sizeof reply) == 20 && reply[18] == 0);
}

struct bus {
    unsigned writes, fail_at;
    bool trace;
    struct { uint32_t selector, word; } log[192];
};
static bool record(void *ctx, uint32_t sel, uint32_t word)
{
    struct bus *b = ctx;
    assert(sel >= 0x01000002 && sel <= 0x01000004);
    if (sel == 0x01000004) assert(word == 0);
    assert(b->writes < sizeof b->log / sizeof b->log[0]);
    b->log[b->writes].selector = sel;
    b->log[b->writes].word = word;
    if (++b->writes == b->fail_at) return false;
    if (b->trace) printf("%u %u\n", (unsigned)(sel-0x01000000), (unsigned)word);
    return true;
}

/* A return update revokes the lease, clears the first group octet, stages
 * the other sixteen bytes, then publishes the group in the last write. */
static void check_rx(const struct bus *b, unsigned start, const uint8_t bytes[17])
{
    assert(b->writes >= start + 19 && b->log[start].selector == 0x01000004);
    for (unsigned i = 0; i < 18; ++i) {
        unsigned offset = i % 17;
        assert(b->log[start+1+i].selector == 0x01000003);
        assert(b->log[start+1+i].word == (offset << 8 | (i ? bytes[offset] : 0)));
    }
}

int main(void)
{
    struct s16_route_writer w = {0};
    struct bus bus = {.trace=true};
    const uint32_t ssrc[2] = {0xa1b2c301, 0xa1b2c302};
    s16_oca_reset();
    set(S16_OCA_TX_A_GROUP,0xef456701,4); set(S16_OCA_TX_A_PORT,5011,2);
    set(S16_OCA_TX_B_GROUP,0xef456702,4); set(S16_OCA_TX_B_PORT,5012,2);
    set(S16_OCA_RX_PORT,5012,2); set(S16_OCA_RX_GROUP,0xef12345a,4);
    assert(s16_oca_sync_routes(&w,ssrc,record,&bus));
    bus.trace=false;
    unsigned n = bus.writes;
    const uint8_t out[] = {239,18,52,90,19,148,0,1,2,3,4,5,6,7,8,96,48};
    assert(n == 2*30 + 19); /* Two TX pages and only RX page 0. */
    check_rx(&bus, n-19, out);
    assert(s16_oca_sync_routes(&w,ssrc,record,&bus) && bus.writes == n);
    set(S16_OCA_RX_GROUP,0,4);
    bus.fail_at = n+5;
    assert(!s16_oca_sync_routes(&w,ssrc,record,&bus));
    set(S16_OCA_RX_GROUP,0xef12345a,4); /* Even the old desired route must be rewritten. */
    assert(s16_oca_sync_routes(&w,ssrc,record,&bus) && bus.writes == bus.fail_at+19);
    check_rx(&bus, bus.fail_at, out);
    n = bus.writes;
    set(S16_OCA_RX_GROUP,0,4);
    assert(s16_oca_sync_routes(&w,ssrc,record,&bus) && bus.writes == n+19);
    check_rx(&bus, n, (const uint8_t[17]){0});
}
