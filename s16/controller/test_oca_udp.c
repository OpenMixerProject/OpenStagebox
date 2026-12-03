#include "oca_udp.h"
#include "oca_wire.h"
#include <assert.h>
#include <string.h>

/* Standalone host test: cc test_oca_udp.c oca_udp.c oca_wire.c. A recording
 * model makes a repeated write observable, even when its value is identical. */
static unsigned calls;
static uint8_t gain;
size_t s16_oca_count(void) { return 1; }
uint32_t s16_oca_number(size_t i) { assert(i == 0); return 1000; }
const char *s16_oca_role(uint32_t ono) { assert(ono == 1000); return "Gain"; }
const uint16_t *s16_oca_class(uint32_t ono, size_t *n)
{
    static const uint16_t cls[] = {1,1,1,1,6};
    *n = 5;
    return ono == 1000 ? cls : NULL;
}
uint8_t s16_oca_call(uint32_t ono, uint16_t level, uint16_t method, uint8_t np,
                     const uint8_t *args, size_t len, uint8_t *out, size_t cap,
                     size_t *written, uint8_t *nr)
{
    assert(ono == 1000 && level == 5);
    ++calls;
    if (method == 2) {
        assert(np == 1 && len == 1);
        gain = *args;
        *written = *nr = 0;
    } else {
        assert(method == 1 && !np && !len && cap >= 3);
        out[0] = gain; out[1] = 0; out[2] = 19;
        *written = *nr = 3;
    }
    return 0;
}

/* AES70.js efcb8343 encodeMessage(CommandRrq(1000,5,2,1,[9])), handle
 * 0x12345678; encodeMessage(Response(handle,0,0)); KeepAlive(1000 ms). */
static const uint8_t set[] = {59,0,4,0,0,0,27,1,0,1,0,0,0,18,0x12,0x34,0x56,0x78,0,0,3,0xe8,0,5,0,2,1,9};
static const uint8_t expected[] = {59,0,4,0,0,0,19,3,0,1,0,0,0,10,0x12,0x34,0x56,0x78,0,0};
static const uint8_t get[] = {59,0,4,0,0,0,26,1,0,1,0,0,0,17,0x12,0x34,0x56,0x79,0,0,3,0xe8,0,5,0,1,0};
static const uint8_t alive[] = {59,0,4,0,0,0,11,4,0,1,0,1};

static const uint8_t mac[6] = {2,0,0,0,0,1}, other_mac[6] = {2,0,0,0,0,2};
static struct s16_oca_udp service;
static uint8_t pdu[S16_OCA_UDP_REQUEST_MAX + 1], reply[S16_OCA_UDP_PAYLOAD_MAX];

static size_t run_from(const uint8_t *m, uint16_t port, const uint8_t *p, size_t n)
{
    return s16_oca_udp_request(&service, m, 0xc0000201, port, p, n, reply, sizeof reply);
}
static size_t run(const uint8_t *p, size_t n) { return run_from(mac, 50000, p, n); }

static void filters(void)
{
    for (size_t n = 0; n < sizeof set; ++n) assert(!run(set, n) && !calls);
    assert(!s16_oca_udp_request(&service, mac, 0xc0000201, 50000, set, sizeof set,
                                reply, sizeof reply - 1) && !calls);
    const uint8_t bad_ocp[][2] = {{0,0},{2,5},{6,28},{7,0},{7,3},{9,2},{13,19}};
    for (size_t i = 0; i < sizeof bad_ocp / sizeof bad_ocp[0]; ++i) {
        memcpy(pdu, set, sizeof set); pdu[bad_ocp[i][0]] = bad_ocp[i][1];
        assert(!run(pdu, sizeof set));
    }
    assert(!calls && !service.request_len);
}

static void exchange(void)
{
    assert(run(set, sizeof set) == sizeof expected);
    assert(!memcmp(reply, expected, sizeof expected) && calls == 1 && gain == 9);
    assert(run(alive, sizeof alive) == sizeof alive && !memcmp(reply, alive, sizeof alive));
    memcpy(pdu, set, sizeof set); pdu[27]++;
    assert(!run(pdu, sizeof set) && gain == 9);           /* same handle, other command */
    assert(run(set, sizeof set) == sizeof expected && calls == 1);   /* replay */
    assert(run(get, sizeof get) == 23 && calls == 2 && reply[20] == 9);
    gain = 17; /* Model changed after result was lost in transit. */
    assert(run(get, sizeof get) == 23 && calls == 2 && reply[20] == 9);
    assert(!run(set, sizeof set) && calls == 2 && gain == 17);       /* older handle */

    /* KeepAlive from someone else neither answers for nor disturbs the session. */
    assert(run_from(other_mac, 50001, alive, sizeof alive) == sizeof alive);
    assert(service.peer_port == 50000);
    /* A command from another endpoint takes the session over with fresh state. */
    assert(run_from(other_mac, 50001, set, sizeof set) == sizeof expected && calls == 3);
    assert(service.peer_port == 50001 && !memcmp(service.peer_mac, other_mac, 6));
}

int main(void)
{
    filters();
    exchange();
    return 0;
}
