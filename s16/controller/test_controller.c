#include "controller.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>

struct script {
    uint32_t words[2];
    unsigned valid;
    unsigned reads;
};

static bool read_script(void *context, uint32_t selector, uint32_t *word)
{
    struct script *script = context;
    assert(selector == 0x10);
    assert(script->reads < 2);
    unsigned index = script->reads++;
    if (index >= script->valid)
        return false;
    *word = script->words[index];
    return true;
}

static void check_identity(void)
{
    assert(s16_check_identity(NULL, NULL) == S16_ID_NO_TRANSPORT);
    const struct {
        struct script script;
        enum s16_identity_status expected;
        unsigned reads;
    } cases[] = {
        {{{0x80030002, 0}, 1, 0}, S16_ID_MATCH, 1},
        {{{0x00030002, 0x80030002}, 2, 0}, S16_ID_MATCH, 2},
        {{{0x80030003, 0xffffffff}, 2, 0}, S16_ID_MISMATCH, 2},
        {{{0, 0}, 0, 0}, S16_ID_READ_FAILED, 1},
        {{{0x80030003, 0}, 1, 0}, S16_ID_READ_FAILED, 2},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        struct script script = cases[i].script;
        assert(s16_check_identity(read_script, &script) == cases[i].expected);
        assert(script.reads == cases[i].reads);
    }
}

static void check_monitor(void)
{
    struct s16_monitor m = s16_monitor_default();
    assert(m.source == S16_MONITOR_ANALOG && m.channel == 1);
    s16_monitor_step(&m, S16_MONITOR_PREVIOUS);
    assert(m.channel == 1);
    for (unsigned channel = 2; channel <= 16; ++channel) {
        s16_monitor_step(&m, S16_MONITOR_NEXT);
        assert(m.channel == channel);
    }
    s16_monitor_step(&m, S16_MONITOR_NEXT);
    assert(m.channel == 16);

    s16_monitor_step(&m, S16_MONITOR_PRESS);
    assert(m.source == S16_MONITOR_AES50_A && m.channel == 16);
    for (unsigned channel = 17; channel <= 48; ++channel) {
        s16_monitor_step(&m, S16_MONITOR_NEXT);
        assert(m.channel == channel);
    }
    s16_monitor_step(&m, S16_MONITOR_NEXT);
    assert(m.channel == 48);
    s16_monitor_step(&m, S16_MONITOR_PRESS);
    assert(m.source == S16_MONITOR_AES50_B && m.channel == 48);
    s16_monitor_step(&m, S16_MONITOR_PREVIOUS);
    assert(m.channel == 47);
    s16_monitor_step(&m, S16_MONITOR_PRESS);
    assert(m.source == S16_MONITOR_ANALOG && m.channel == 16);
}

int main(void)
{
    check_identity();
    check_monitor();
    puts("Controller policy checks passed");
}
