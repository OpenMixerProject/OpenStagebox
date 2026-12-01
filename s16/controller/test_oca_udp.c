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
 * 0x12345678; encodeMessage(Response(handle,0,0)); KeepAlive(1000 ms).
 * IP/UDP headers and checksums independently generated with Python struct. */
#define TO_DEVICE 2,0,0,0,0,16, 2,0,0,0,0,1, 8,0
#define TO_PEER   2,0,0,0,0,1, 2,0,0,0,0,16, 8,0
#define FROM_PEER 192,0,2,1, 192,0,2,16, 0xc3,0x50,0xfd,0xe8
#define FROM_DEVICE 192,0,2,16, 192,0,2,1, 0xfd,0xe8,0xc3,0x50
static const uint8_t set[] = {
    TO_DEVICE, 0x45,0,0,56,0,0,0x40,0,64,17,0xb6,0xa3, FROM_PEER,0,36,0xf2,0xa1,
    59,0,4,0,0,0,27,1,0,1,0,0,0,18,0x12,0x34,0x56,0x78,0,0,3,0xe8,0,5,0,2,1,9
};
static const uint8_t expected[] = {
    TO_PEER, 0x45,0,0,48,0,0,0x40,0,64,17,0xb6,0xab, FROM_DEVICE,0,28,0xff,0xaf,
    59,0,4,0,0,0,19,3,0,1,0,0,0,10,0x12,0x34,0x56,0x78,0,0
};
static const uint8_t get[] = {
    TO_DEVICE, 0x45,0,0,55,0,0,0x40,0,64,17,0xb6,0xa4, FROM_PEER,0,35,0xf4,0xad,
    59,0,4,0,0,0,26,1,0,1,0,0,0,17,0x12,0x34,0x56,0x79,0,0,3,0xe8,0,5,0,1,0
};
static const uint8_t alive[] = {
    TO_DEVICE, 0x45,0,0,40,0,0,0x40,0,64,17,0xb6,0xb3, FROM_PEER,0,20,0x70,0x74,
    59,0,4,0,0,0,11,4,0,1,0,1
};
static const uint8_t alive_reply[] = {
    TO_PEER, 0x45,0,0,40,0,0,0x40,0,64,17,0xb6,0xb3, FROM_DEVICE,0,20,0x70,0x74,
    59,0,4,0,0,0,11,4,0,1,0,1
};
static struct s16_oca_udp service = {
    .mac = {2,0,0,0,0,16}, .ip = 0xc0000210, .peer_ip = 0xc0000201,
    .port = 65000, .peer_port = 50000
};
static uint8_t frame[S16_PACKET_MAX + 1], reply[S16_PACKET_MAX];
static size_t reply_len;

static bool run(const uint8_t *f, size_t n, unsigned port)
{
    reply_len = SIZE_MAX;
    return s16_oca_udp_dispatch(&service, f, n, port, reply, sizeof reply, &reply_len);
}

/* Recalculate valid checksums after a mutation so higher-layer tests do not
 * accidentally pass just because the old checksum rejects the packet. */
static unsigned sum_bytes(const uint8_t *p, size_t n)
{
    unsigned sum = 0;
    for (size_t i = 0; i < n; ++i) sum += (unsigned)p[i] << (i % 2 ? 0 : 8);
    return sum;
}
static uint16_t complement(unsigned sum) { return (uint16_t)(65535 - sum % 65535); }
static void fix_ip(void)
{
    frame[24] = frame[25] = 0;
    uint16_t v = complement(sum_bytes(frame + 14, 20));
    frame[24] = v >> 8; frame[25] = (uint8_t)v;
}
static void fix_udp(size_t n)
{
    frame[40] = frame[41] = 0;
    uint16_t v = complement(sum_bytes(frame + 26, 8) + 17 + (unsigned)n + sum_bytes(frame + 34, n));
    frame[40] = v >> 8; frame[41] = (uint8_t)v;
}

static void filters(void)
{
    for (size_t n = 0; n < sizeof set; ++n) {
        (void)run(set, n, 0);
        assert(!reply_len && !calls);
    }
    assert(!run(set, sizeof set, 2) && !reply_len);
    assert(!run(frame, sizeof frame, 1) && !reply_len);
    assert(s16_oca_udp_dispatch(&service, set, sizeof set, 0, reply, sizeof reply - 1, &reply_len));
    assert(!reply_len && !calls);
    /* Alter IP fields with an otherwise valid IP checksum. Both PTP UDP
     * ports are declined even under endpoint misconfiguration. */
    const uint8_t declined[][2] = {{0,0xff},{5,17},{6,1},{12,0x88},{12,0x81},
        {14,0x46},{17,24},{17,57},{20,0x20},{20,0x80},{21,1},{22,0},{23,6},
        {29,3},{33,3},{34,0},{36,0}};
    for (size_t i = 0; i < sizeof declined / sizeof declined[0]; ++i) {
        memcpy(frame, set, sizeof set); frame[declined[i][0]] = declined[i][1];
        fix_ip(); fix_udp(36);
        assert(!run(frame, sizeof set, 0) && !reply_len);
    }
    for (uint16_t port = 319; port <= 320; ++port) {
        memcpy(frame, set, sizeof set); service.port = port;
        frame[36] = 1; frame[37] = (uint8_t)port; fix_udp(36);
        assert(!run(frame, sizeof set, 1) && !reply_len);
    }
    service.port = 65000;
    memcpy(frame, set, sizeof set); frame[24] ^= 1;
    assert(!run(frame, sizeof set, 0) && !reply_len);
    const uint8_t silent[][2] = {{39,35},{39,37},{40,0},{69,10}};
    for (size_t i = 0; i < sizeof silent / sizeof silent[0]; ++i) {
        memcpy(frame, set, sizeof set); frame[silent[i][0]] = silent[i][1];
        if (silent[i][0] == 40) frame[41] = 0;
        fix_ip();
        assert(run(frame, sizeof set, 0) && !reply_len);
    }
    memcpy(frame, set, sizeof set);
    assert(run(frame, sizeof frame - 1, 0) && !reply_len);
    const uint8_t bad_ocp[][2] = {{42,0},{44,5},{48,28},{49,0},{49,3},{51,2},{55,19}};
    for (size_t i = 0; i < sizeof bad_ocp / sizeof bad_ocp[0]; ++i) {
        memcpy(frame, set, sizeof set); frame[bad_ocp[i][0]] = bad_ocp[i][1];
        fix_udp(36);
        assert(run(frame, sizeof set, 1) && !reply_len);
    }
    assert(!calls && !service.request_len);
}

static void exchange(void)
{
    assert(run(set, sizeof set, 1) && reply_len == sizeof expected);
    assert(!memcmp(reply, expected, reply_len) && calls == 1 && gain == 9);
    memcpy(frame, alive, sizeof alive); memset(frame + sizeof alive, 0xab, 60 - sizeof alive);
    assert(run(frame, 60, 0) && reply_len == sizeof alive_reply);
    assert(!memcmp(reply, alive_reply, reply_len)); /* Ethernet padding isn't OCP. */
    memcpy(frame, set, sizeof set); frame[69]++; fix_udp(36);
    assert(run(frame, sizeof set, 0) && !reply_len && gain == 9);
    assert(run(set, sizeof set, 0) && reply_len == sizeof expected);
    assert(!memcmp(reply, expected, reply_len) && calls == 1);
    assert(run(get, sizeof get, 0) && reply_len == 65 && calls == 2 && reply[62] == 9);
    assert((sum_bytes(reply + 26, 8) + 17 + 31 + sum_bytes(reply + 34, 31)) % 65535 == 0);
    gain = 17; /* Model changed after result was lost in transit. */
    assert(run(get, sizeof get, 1) && reply_len == 65 && calls == 2 && reply[62] == 9);
    assert(run(set, sizeof set, 1) && !reply_len && calls == 2 && gain == 17);
}

int main(void)
{
    filters();
    exchange();
    return 0;
}
