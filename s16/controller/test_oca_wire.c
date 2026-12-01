#include "oca_wire.h"
#include <assert.h>
#include <string.h>

/* Wire-only fixture; link with oca_wire.c, without the real device model. */
static const uint32_t objects[] = { 1, 100, 0x01020304 };
static unsigned calls;
size_t s16_oca_count(void) { return sizeof(objects) / sizeof(objects[0]); }
uint32_t s16_oca_number(size_t i) { assert(i < s16_oca_count()); return objects[i]; }
const uint16_t *s16_oca_class(uint32_t ono, size_t *n)
{
    static const uint16_t manager[] = {1,3,1}, root[] = {1,1,3}, worker[] = {1,1,5,2};
    *n = ono == objects[2] ? 4 : 3;
    if (ono == 1) return manager;
    if (ono == 100) return root;
    return ono == objects[2] ? worker : NULL;
}
const char *s16_oca_role(uint32_t ono) { assert(ono == objects[2]); return "Pr\xc3\xa9"; }
uint8_t s16_oca_call(uint32_t ono, uint16_t level, uint16_t method,
                     uint8_t np, const uint8_t *args, size_t len,
                     uint8_t *out, size_t cap, size_t *written, uint8_t *nr)
{
    assert(ono == 100 && level == 2 && method == 7 && np == 1 && len == 1);
    assert(args[0] == 0x81);
    calls++;
    (void)out; (void)cap; *written = 0; *nr = 0;
    return 0;
}

/* Generated independently using AES70.js efcb8343: CommandRrq, Response,
 * OcaList(OcaObjectIdentification), OcaClassIdentification and OcaString. */
static const uint8_t discovery[] = {
    59,0,4,0,0,0,60,1,0,3,
    0,0,0,17,254,220,186,152,0,0,0,100,0,3,0,5,0,
    0,0,0,17,254,220,186,153,1,2,3,4,0,1,0,1,0,
    0,0,0,17,254,220,186,154,1,2,3,4,0,1,0,5,0,
};
static const uint8_t expected[] = {
    59,0,4,0,0,0,75,3,0,3,
    0,0,0,28,254,220,186,152,0,1,0,1,1,2,3,4,0,4,0,1,0,1,0,5,0,2,0,1,
    0,0,0,22,254,220,186,153,0,1,0,4,0,1,0,1,0,5,0,2,0,1,
    0,0,0,16,254,220,186,154,0,1,0,3,80,114,195,169,
};

static void test_discovery(void)
{
    uint8_t out[sizeof(expected) + 1];
    for (size_t cap = 0; cap <= sizeof(expected); cap++) {
        memset(out, 0xfe, sizeof(out));
        size_t n = s16_oca_pdu(discovery, sizeof(discovery), out, cap);
        assert(n <= cap && out[cap] == 0xfe);
        if (cap < 40) assert(!n); /* Cannot fit even three status responses. */
        if (cap == 40) {
            assert(n == 40 && out[18] == 14 && out[28] == 14 && out[38] == 14);
            assert(!out[19] && !out[29] && !out[39]);
        }
        if (cap == sizeof(expected)) assert(n == cap && !memcmp(out, expected, n));
    }
    for (size_t len = 0; len < sizeof(discovery); len++)
        assert(!s16_oca_pdu(discovery, len, out, sizeof(out)));
}

static void test_dispatch(void)
{
    uint8_t cmd[45] = {59,0,1,0,0,0,27,1,0,1, 0,0,0,18,0,0,0,9,0,0,0,100,0,2,0,7,1,0x81};
    uint8_t out[50];
    assert(s16_oca_pdu(cmd, 28, out, sizeof(out)) == 20 && calls == 1);
    assert(out[2] == 1 && out[17] == 9 && out[18] == 0 && out[19] == 0);
    cmd[7] = 0;
    assert(!s16_oca_pdu(cmd, 28, NULL, 0) && calls == 2);
    cmd[7] = 1; cmd[21] = 99;
    assert(s16_oca_pdu(cmd, 28, out, sizeof(out)) == 20 && out[18] == 5 && calls == 2);
    cmd[21] = 100; cmd[23] = 1; cmd[25] = 5;
    assert(s16_oca_pdu(cmd, 28, out, sizeof(out)) == 20 && out[18] == 6 && calls == 2);
    cmd[23] = 2; cmd[25] = 7; cmd[6] = 44; cmd[9] = 2;
    memcpy(cmd + 28, discovery + 10, 17);
    cmd[31] = 18; /* First command is valid, second extends past end. */
    assert(!s16_oca_pdu(cmd, sizeof(cmd), out, sizeof(out)) && calls == 2);
    cmd[31] = 17; cmd[9] = 1; /* Uncounted trailing command. */
    assert(!s16_oca_pdu(cmd, sizeof(cmd), out, sizeof(out)) && calls == 2);
}

static void test_keepalive(void)
{
    uint8_t ka[] = {59,0,1,0,0,0,11,4,0,1,0,5,0,1}, out[14];
    assert(s16_oca_pdu(ka, 12, out, sizeof(out)) == 12 && !memcmp(ka, out, 12));
    ka[2] = 4; ka[6] = 13;
    assert(s16_oca_pdu(ka, 14, out, sizeof(out)) == 14 && !memcmp(ka, out, 14));
    ka[9] = 2;
    assert(!s16_oca_pdu(ka, 14, out, sizeof(out)));
    ka[9] = 1; ka[6] = 12;
    assert(!s16_oca_pdu(ka, 13, out, sizeof(out)));
}

int main(void)
{
    test_discovery();
    test_dispatch();
    test_keepalive();
    return 0;
}
