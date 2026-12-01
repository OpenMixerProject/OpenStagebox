#include "oca_model.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t result[96];
static size_t written;
static uint8_t nresult;

static uint8_t call(uint32_t ono, unsigned level, unsigned method, unsigned n,
                    const uint8_t *args, size_t len, size_t cap)
{
    assert(cap <= sizeof result);
    memset(result, 0xaa, sizeof result);
    written = 99;
    nresult = 99;
    uint8_t status = s16_oca_call(ono, level, method, n, args, len,
                                  cap ? result : NULL, cap, &written, &nresult);
    assert(written <= cap);
    if (status) assert(!written && !nresult);
    if (cap < sizeof result) assert(result[cap] == 0xaa);
    return status;
}

static uint8_t set(uint32_t ono, unsigned width, uint32_t value)
{
    const uint8_t b[] = {value >> 24, value >> 16, value >> 8, value};
    uint8_t status = call(ono, 5, 2, 1, b + 4 - width, width, 0);
    assert(!nresult && !written);
    return status;
}

static uint8_t read_byte(uint32_t ono, unsigned expected_params)
{
    assert(call(ono, 5, 1, 0, NULL, 0, sizeof result) == 0);
    assert(written == expected_params && nresult == expected_params);
    return result[0];
}

static void metadata(void)
{
    char roles[73][40];
    size_t n;
    assert(s16_oca_count() == 73 && S16_OCA_MONITOR_STEREO == 1072);
    for (unsigned ono = 1073; ono <= 1074; ++ono) {
        assert(!s16_oca_role(ono) && !s16_oca_class(ono, &n));
        assert(call(ono, 5, 1, 0, NULL, 0, sizeof result) == 5);
    }
    for (unsigned i = 0; i < s16_oca_count(); ++i) {
        uint32_t ono = s16_oca_number(i);
        assert(ono == 1000 + i);
        const char *role = s16_oca_role(ono);
        assert(role && strlen(role) < sizeof roles[i]);
        strcpy(roles[i], role);
        for (unsigned j = 0; j < i; ++j) assert(strcmp(roles[i], roles[j]));
        const uint16_t *c = s16_oca_class(ono, &n);
        assert(c && n == 5 && c[0] == 1 && c[1] == 1 && c[3] == 1);
        assert(c[2] == (i >= 32 && i < 64 ? 2 : 1));
        assert(c[4] == (i < 16 || (i >= 32 && i < 48) || i == 64 || i == 65 ? 6 :
                        i < 64 || i == 72 ? 1 : i % 2 ? 7 : 8));
    }
    assert(s16_oca_number(SIZE_MAX) == 0 && !s16_oca_role(999));
    assert(!s16_oca_class(0, &n) && !n);
    assert(s16_oca_class(100, &n)[2] == 3 && n == 3);
    assert(s16_oca_class(1, &n)[1] == 3 && n == 3);
    assert(call(1, 3, 4, 0, NULL, 0, sizeof result) == 0 && nresult == 1);
    assert(written == 19 && !memcmp(result, "\0\21S16 control model", 19));
    static const uint8_t managers[] = {0,2, 0,0,0,1, 0,13,
        'D','e','v','i','c','e','M','a','n','a','g','e','r', 0,3, 0,1, 0,3, 0,1, 0,1,
        0,0,0,4, 0,19, 'S','u','b','s','c','r','i','p','t','i','o','n','M','a','n','a','g','e','r',
        0,3, 0,1, 0,3, 0,4, 0,1};
    assert(call(1, 3, 19, 0, NULL, 0, sizeof managers - 1) == 14);
    assert(call(1, 3, 19, 0, NULL, 0, sizeof managers) == 0 && nresult == 1);
    assert(written == sizeof managers && !memcmp(result, managers, written));
    assert(call(1, 2, 10, 0, NULL, 0, 4) != 0);
    assert(call(4, 2, 10, 0, NULL, 0, 4) != 0);
    assert(call(1000, 2, 10, 0, NULL, 0, 4) == 0 && written == 4 && result[3] == 100);
    assert(call(999, 5, 2, 0, NULL, 0, 0) == 5);
}

static void preamps(void)
{
    for (unsigned i = 0; i < 16; ++i) {
        assert(set(S16_OCA_GAIN + i, 1, i + 4) == 0);
        assert(set(S16_OCA_PHANTOM + i, 1, 1) == 0);
        assert(read_byte(S16_OCA_GAIN + i, 3) == i + 4 && !result[1] && result[2] == 19);
        assert(read_byte(S16_OCA_GAIN_APPLIED + i, 3) == 0);
        assert(read_byte(S16_OCA_PHANTOM + i, 1) == 1);
        assert(read_byte(S16_OCA_PHANTOM_APPLIED + i, 1) == 0);
    }
    uint32_t tick = UINT32_MAX - 50;
    for (unsigned i = 0; i < 16; ++i, tick += 100) {
        s16_oca_poll(tick);
        s16_oca_poll(tick + 99);
        for (unsigned j = 0; j < 16; ++j) {
            assert(read_byte(S16_OCA_GAIN_APPLIED + j, 3) == j + 4);
            assert(read_byte(S16_OCA_PHANTOM_APPLIED + j, 1) == (j <= i));
        }
    }
    assert(set(S16_OCA_PHANTOM, 1, 0) == 0);
    assert(set(S16_OCA_GAIN + 1, 1, 19) == 0);
    s16_oca_poll(tick);
    assert(read_byte(S16_OCA_GAIN_APPLIED, 3) == 4);
    assert(read_byte(S16_OCA_PHANTOM_APPLIED, 1) == 0);
    assert(read_byte(S16_OCA_PHANTOM_APPLIED + 1, 1) == 1);
    assert(set(S16_OCA_PHANTOM_APPLIED, 1, 1) == 11);
    assert(set(S16_OCA_GAIN, 1, 20) == 7 && read_byte(S16_OCA_GAIN, 3) == 4);
    assert(set(S16_OCA_PHANTOM, 1, 2) == 7);
    uint8_t v = 3;
    assert(call(S16_OCA_GAIN, 4, 2, 1, &v, 1, 0) != 0);
    assert(call(S16_OCA_GAIN, 5, 2, 0, &v, 1, 0) == 6);
    assert(call(S16_OCA_GAIN, 5, 2, 1, NULL, 1, 0) == 6);
    assert(call(S16_OCA_GAIN, 5, 1, 0, NULL, 0, 2) == 14);
    assert(set(S16_OCA_GAIN, 2, 2) == 6 && read_byte(S16_OCA_GAIN, 3) == 4);
}

static void monitor(void)
{
    assert(read_byte(S16_OCA_MONITOR_SOURCE, 3) == 0 && result[2] == 1);
    assert(read_byte(S16_OCA_MONITOR_STEREO, 1) == 0);
    assert(read_byte(S16_OCA_MONITOR_CHANNEL, 3) == 1 && result[1] == 1 && result[2] == 16);
    assert(set(S16_OCA_MONITOR_CHANNEL, 1, 17) == 7);
    assert(set(S16_OCA_MONITOR_CHANNEL, 1, 16) == 0);
    assert(set(S16_OCA_MONITOR_STEREO, 1, 1) == 0);
    assert(read_byte(S16_OCA_MONITOR_CHANNEL, 3) == 15 && result[2] == 15);
    assert(s16_oca_desired_monitor().second == 16);
    assert(set(S16_OCA_MONITOR_SOURCE, 1, 2) == 7);
    assert(set(S16_OCA_MONITOR_SOURCE, 1, 1) == 0);
    assert(read_byte(S16_OCA_MONITOR_CHANNEL, 3) == 7 && result[2] == 7);
    assert(set(S16_OCA_MONITOR_CHANNEL, 1, 8) == 7);
    struct s16_oca_monitor m = s16_oca_desired_monitor();
    assert(m.source == 1 && m.first == 7 && m.second == 8);
    assert(set(S16_OCA_MONITOR_STEREO, 1, 0) == 0);
    assert(read_byte(S16_OCA_MONITOR_CHANNEL, 3) == 7 && result[2] == 8);
    assert(set(S16_OCA_MONITOR_CHANNEL, 1, 8) == 0);
    assert(s16_oca_desired_monitor().second == 0);
}

static void streams(void)
{
    const unsigned groups[] = {S16_OCA_TX_A_GROUP, S16_OCA_TX_B_GROUP, S16_OCA_RX_GROUP};
    uint32_t group;
    uint16_t port;
    for (unsigned i = 0; i < 3; ++i) {
        assert(s16_oca_stream(i, &group, &port) && group == 0 && port == 5004);
        assert(set(groups[i]+1, 2, 5010+i) == 0);
        assert(s16_oca_stream(i, &group, &port) && group == 0 && port == 5010+i);
        assert(set(groups[i], 4, 0xef010203+i) == 0);
    }
    for (unsigned i = 0; i < 3; ++i) {
        assert(set(groups[i], 4, 0xc0a80101) == 7);
        assert(set(groups[i]+1, 2, 0) == 7);
        assert(s16_oca_stream(i, &group, &port) && group == 0xef010203+i && port == 5010+i);
        assert(call(groups[i], 5, 1, 0, NULL, 0, 12) == 0 && nresult == 3 && written == 12);
        const uint8_t want[] = {239,1,2,3+i,0,0,0,0,239,255,255,255};
        assert(!memcmp(result, want, 12));
        assert(call(groups[i]+1, 5, 1, 0, NULL, 0, 6) == 0 && nresult == 3 && written == 6);
        const uint8_t ports[] = {19,146+i,0,1,255,255};
        assert(!memcmp(result, ports, 6));
        assert(set(groups[i], 4, 0) == 0);
        assert(s16_oca_stream(i, &group, &port) && group == 0 && port == 5010+i);
    }
    assert(!s16_oca_stream(3, &group, &port));
}

int main(void)
{
    s16_oca_reset();
    metadata();
    preamps();
    monitor();
    streams();
    s16_oca_reset();
    assert(read_byte(S16_OCA_GAIN_APPLIED + 15, 3) == 0);
    assert(read_byte(S16_OCA_PHANTOM + 15, 1) == 0);
    assert(read_byte(S16_OCA_MONITOR_CHANNEL, 3) == 1);
    puts("OCA model checks passed");
}
