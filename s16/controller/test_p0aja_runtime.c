/* Host integration test: only the physical board I/O and clock are fakes. */
#include "p0aja_io.h"
#include "oca_model.h"
#include <assert.h>
#include <string.h>

void s16_controller_main(void);

enum { EXT = 0x01000000, ID = 1, PACKET = 2, HEADAMP = 4, ABI = 8, ALL = 15, NO_IO = 16 };
static unsigned missing, matched, io_calls, now, ready_at, baseline, init_frames;
static unsigned command, replies, rx_index, rx_len, tx_len, tx_event, failures;
static uint8_t rx[70], tx[S16_PACKET_MAX];

/* Object numbers here are one-based inputs 8 and 9, across the bank boundary.
 * GetApplied goes through the same network path as SetDesired. */
static const struct {
    unsigned ms, object, method, value;
} script[] = {
    {2,  S16_OCA_GAIN+7,            2, 11},
    {38, S16_OCA_GAIN_APPLIED+7,    1, 11},
    {45, S16_OCA_GAIN+8,            2, 17},
    {55, S16_OCA_PHANTOM+7,         2,  1},
    {65, S16_OCA_PHANTOM+8,         2,  1},
    {75, S16_OCA_PHANTOM+7,         2,  0},
    {88, S16_OCA_PHANTOM_APPLIED+7, 1,  0}, /* clear need not wait 100 ms */
    {95, S16_OCA_PHANTOM_APPLIED+8, 1,  0}, /* second enable is pending */
    {210,S16_OCA_PHANTOM_APPLIED+8, 1,  1},
    {220,S16_OCA_PHANTOM+8,         2,  0}, /* reject this clear and its recovery frame */
};
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static unsigned sum(const uint8_t *p, size_t n)
{
    unsigned v = 0;
    for (unsigned i = 0; i < n; ++i) v += (unsigned)p[i] << (i % 2 ? 0 : 8);
    return v;
}

static void offer_command(void)
{
    static const uint8_t request[] = {
        2,0,0,0,0,0x11, 2,0,0,0,0,1, 8,0,
        0x45,0,0,0,0,0,0x40,0,64,17,0,0, 192,168,1,1, 192,168,1,17,
        0xc3,0x50,0xfd,0xe8,0,0,0,0,
        59,0,4,0,0,0,0,1,0,1,     /* CommandRrq, one command */
        0,0,0,0, 0,0,0,0, 0,0,0,0, /* command size, handle, object */
        0,5, 0,0, 0,0              /* level, method, parameter count/value */
    };
    if (!ready_at || command != replies || command == COUNT(script) ||
        now - ready_at < script[command].ms) return;
    unsigned set = script[command].method == 2;
    rx_len = 69 + set;
    memcpy(rx, request, sizeof request);
    rx[17] = (uint8_t)(rx_len - 14); rx[39] = (uint8_t)(rx_len - 34);
    rx[48] = (uint8_t)(rx_len - 43); rx[55] = (uint8_t)(rx_len - 52);
    rx[59] = (uint8_t)(command + 1); put16(rx + 62, script[command].object);
    rx[67] = (uint8_t)script[command].method; rx[68] = (uint8_t)set;
    rx[69] = (uint8_t)script[command].value;
    put16(rx + 24, 65535 - sum(rx + 14, 20) % 65535);
    unsigned udp = sum(rx + 26, 8) + 17 + rx[39] + sum(rx + 34, rx[39]);
    put16(rx + 40, 65535 - udp % 65535);
    ++command;
}

static uint32_t capability(unsigned bit, uint32_t magic)
{
    if (bit == missing) return 0;
    matched |= bit;
    return magic;
}

static uint32_t read_reg(void *ctx, uint32_t selector)
{
    (void)ctx;
    ++io_calls;
    assert(io_calls < 100000);
    switch (selector) {
    case 0x10: return capability(ID, 0x80030002);
    case EXT: return capability(ABI, 0x53313601);
    case EXT+14: return capability(HEADAMP, 0x48413031);
    case EXT+16: return capability(PACKET, 0x504b5401);
    case EXT+17:
        offer_command();
        return (rx_len ? 0x101u : 0) | tx_event;
    case EXT+18: return rx_len;
    case EXT+20: assert(rx_index < rx_len); return rx[rx_index];
    default: assert(!"unexpected selector read"); return 0;
    }
}

static void write_reg(void *ctx, uint32_t selector, uint32_t v)
{
    (void)ctx;
    switch (selector) {
    case EXT+19: rx_index = v; break;
    case EXT+24: assert(v == 1); rx_len = 0; break;
    case EXT+17: assert(v == 2); break;
    case EXT+25: assert(tx_len < sizeof tx); tx[tx_len++] = (uint8_t)v; break;
    case EXT+26:
        if (v == 4) { tx_event = 0; break; }
        if (v == 2) { tx_len = 0; break; }
        assert(v == 0x101 && replies < command); /* reply on ingress port */
        assert(tx_len >= 62 && tx[49] == 3 && tx[59] == replies + 1 && tx[60] == 0);
        if (script[replies].method == 1) {
            assert(tx_len >= 63 && tx[61] && tx[62] == script[replies].value);
        }
        ++replies;
        tx_event = 0x230;
        break;
    default: assert(!"unexpected selector write");
    }
}

const struct s16_packet_bus p0aja_bus = {NULL, read_reg, write_reg};
bool p0aja_io_init(void) { return missing != NO_IO; }
uint32_t p0aja_millis(void)
{
    assert(now < 3000); /* bound the real polling loop on regressions */
    return ++now;
}

static const char *const zero_frames[] = {
    "*1G70000#", "*1G60000#", "*1G50000#", "*1G40000#",
    "*1G30000#", "*1G20000#", "*1G10000#", "*1G00000#",
    "*0G70000#", "*0G60000#", "*0G50000#", "*0G40000#",
    "*0G30000#", "*0G20000#", "*0G10000#", "*0G00000#"
};
static const char *const changes[] = {"*1G00110#", "*0G70170#", "*1G00111#",
                                      "*1G00110#", "*0G70171#"};
static unsigned times[COUNT(changes)], accepted, recovery;

bool p0aja_uart_send(const uint8_t *bytes, unsigned length)
{
    char frame[32];
    assert(matched == ALL && !missing && length < sizeof frame);
    memcpy(frame, bytes, length); frame[length] = 0;
    assert(strlen(frame) == length);
    if (init_frames < 2) {
        assert(!strcmp(frame, init_frames ? "*1R:W018B#" : "*0R:W018B#"));
        ++init_frames;
    } else if (baseline != 0xffff || failures) {
        unsigned *mask = failures ? &recovery : &baseline;
        unsigned ch = 0;
        while (ch < COUNT(zero_frames) && strcmp(frame, zero_frames[ch])) ++ch;
        assert(ch < COUNT(zero_frames) && !(*mask & (1u << ch)));
        *mask |= 1u << ch;
        if (failures) return ch != 8;
        if (baseline == 0xffff) ready_at = now;
    } else if (accepted == COUNT(changes)) {
        assert(command == COUNT(script) && !strcmp(frame, "*0G70170#"));
        ++failures;
        return false;
    } else {
        assert(!strcmp(frame, changes[accepted]));
        /* First enable takes time on the wire: measure the gap from its
         * completion to the next enable, not from when it was queued. */
        if (accepted == 2) now += 3;
        times[accepted++] = now;
    }
    return true;
}

static void run(unsigned absent)
{
    missing = absent;
    matched = io_calls = now = 0;
    s16_controller_main(); /* a probe or UART failure makes the runtime park */
}

int main(void)
{
    run(NO_IO); run(ID); run(ABI); run(PACKET); run(HEADAMP);
    run(0);
    assert(baseline == 0xffff && replies >= COUNT(script) - 1 && failures == 1);
    assert(recovery == 0xffff);
    assert(accepted == COUNT(changes));
    assert(times[3] - times[2] < 100 && times[4] - times[2] >= 100);
    /* The loop parked. Read its public OCA applied sensor directly: neither
     * the failed requested clear nor the failed recovery clear was applied. */
    uint8_t value = 0, count = 0;
    size_t written = 0;
    assert(s16_oca_call(S16_OCA_PHANTOM_APPLIED+8, 5, 1, 0, NULL, 0, &value,
                        sizeof value, &written, &count) == 0);
    assert(written == 1 && count == 1 && value == 1);
    return 0;
}
