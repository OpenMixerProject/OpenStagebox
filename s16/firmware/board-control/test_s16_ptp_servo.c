#include "s16_ptp_servo.h"

#include <assert.h>

struct fixture {
    uint32_t board_id, packet_id, rate_word;
    unsigned writes;
    int32_t rate_ppb;
};

static uint32_t read_reg(void *context, uint32_t address)
{
    struct fixture *f = context;
    if (address == 0x01000000u) return f->board_id;
    assert(address == 0x01000010u);
    return f->packet_id;
}

static void write_reg(void *context, uint32_t address, uint32_t value)
{
    struct fixture *f = context;
    assert(address == 0x01000009u && value < (1u << 20));
    f->rate_word = value;
    f->rate_ppb = value & (1u << 19) ? (int32_t)value - (1 << 20) : (int32_t)value;
    ++f->writes;
}

static struct s16_packet_stamp stamp(int64_t ns)
{
    /* t1 is just before rollover at an epoch that would overflow int64 ns. */
    const uint64_t second = UINT64_C(0xfedc12345678);
    assert(ns > -1000000000 && ns < 1000000000);
    if (ns < 0)
        return (struct s16_packet_stamp){second - 1, (uint32_t)(ns + 1000000000), true};
    return (struct s16_packet_stamp){second, (uint32_t)ns, true};
}

static struct s16_ptp_exchange measurement(int64_t offset)
{
    /* Symmetric 2.4 us cable/path plus asymmetric correctionField inputs. */
    return (struct s16_ptp_exchange){
        .t1 = stamp(-1000), .t2 = stamp(-1000 + 2710 + offset),
        .t3 = stamp(300000000), .t4 = stamp(300000000 + 2310 - offset),
        .sync_correction = 310 * 65536 + 32768, .delay_correction = -90 * 65536 - 32768,
    };
}

static void observe(struct s16_ptp_servo *s, uint32_t now, int64_t offset)
{
    struct s16_ptp_exchange x = measurement(offset);
    s16_ptp_servo_sync(s, now - 2);
    assert(s16_ptp_servo_update(s, now, &x));
}

static void check_measurement(struct s16_ptp_servo *s, struct fixture *f)
{
    assert(f->writes == 1 && f->rate_word == 0);
    /* Corrected arms 1199.5 and 3600.5 ns: phase error +1200.5 ns.
     * Truncate to whole ns before PI; first update has no integral. */
    struct s16_ptp_exchange x = measurement(-1200);
    assert(!s16_ptp_servo_update(s, 100, &x) && f->writes == 1);
    observe(s, 100, -1200);
    assert(f->rate_ppb == 600 && f->writes == 2);
    assert(!s16_ptp_servo_update(s, 105, &x) && f->writes == 2);
    s16_ptp_servo_sync(s, 109);
    assert(!s16_ptp_servo_update(s, 110, &x) && f->writes == 2);
    observe(s, 350, -1200); /* 250 ms integral = 37.5 ppb. */
    assert(f->rate_ppb == 637);
    observe(s, 850, -1200); /* 500 ms integral = another 75 ppb. */
    assert(f->rate_ppb == 712);

    observe(s, 1100, 8000); /* -7999 ns after truncating -7999.5 ns. */
    assert(f->rate_ppb == -4136 && f->rate_word == 0xfefd8);
}

static void check_qualification(struct s16_ptp_servo *s, struct fixture *f)
{
    uint32_t now = UINT32_MAX - 2000u;
    for (unsigned i = 0; i < 4; ++i, now += 125) {
        observe(s, now, 800);
        assert(s->locked == (i == 3));
    }
    observe(s, now, 1800);
    assert(s->locked); /* Hysteresis, not the acquisition bound. */
    observe(s, now += 125, 4000);
    assert(!s->locked);
    for (unsigned i = 0; i < 4; ++i)
        observe(s, now += 125, 0);
    assert(s->locked);

    unsigned writes = f->writes;
    int32_t held = f->rate_ppb;
    /* Sync deadline wraps; it expires 2 ms before the exchange deadline. */
    s16_ptp_servo_poll(s, now + 2997);
    assert(s->locked);
    s16_ptp_servo_poll(s, now + 2998);
    assert(!s->sync_fresh && !s->exchange_fresh && !s->locked);
    assert(f->writes == writes && f->rate_ppb == held);

    now += 3100;
    for (unsigned i = 0; i < 4; ++i) {
        observe(s, now += 125, 0);
        assert(s->locked == (i == 3));
    }
    /* Valid Sync continues, but Delay_Resp/completions are lost. */
    writes = f->writes;
    s16_ptp_servo_sync(s, now + 2495);
    s16_ptp_servo_poll(s, now + 2999);
    assert(s->locked);
    s16_ptp_servo_poll(s, now + 3000);
    assert(s->sync_fresh && !s->exchange_fresh && !s->locked && f->writes == writes);

    now += 3100;
    for (unsigned i = 0; i < 4; ++i)
        observe(s, now += 125, 0);
    assert(s->locked);
    writes = f->writes;
    s16_ptp_servo_sync(s, now + 100);
    s16_ptp_servo_reset_session(s);
    struct s16_ptp_exchange x = measurement(0);
    assert(!s16_ptp_servo_update(s, now + 125, &x));
    assert(!s->locked && !s->sync_fresh && !s->exchange_fresh && f->writes == writes);
}

static void check_bad_measurements(struct s16_ptp_servo *s, struct fixture *f)
{
    for (unsigned i = 1; i <= 4; ++i)
        observe(s, i * 125, 0);
    assert(s->locked);
    unsigned writes = f->writes;
    struct s16_ptp_exchange x = measurement(0);
    x.t3.valid = false; /* Missing/wrong terminal timestamp is not a sample. */
    s16_ptp_servo_sync(s, 650);
    assert(!s16_ptp_servo_update(s, 652, &x) && !s->locked && f->writes == writes);
    x = measurement(0);
    assert(!s16_ptp_servo_update(s, 654, &x)); /* Failed sample also consumes the pair. */
    x.t4.nanoseconds -= 5500; /* Negative corrected path. */
    s16_ptp_servo_sync(s, 750);
    assert(!s16_ptp_servo_update(s, 752, &x) && f->writes == writes);
    x = measurement(0);
    x.t4.nanoseconds += 21000000; /* Excessive path despite valid stamps. */
    s16_ptp_servo_sync(s, 875);
    assert(!s16_ptp_servo_update(s, 877, &x) && f->writes == writes);
    x = measurement(150000000); /* Epoch/phase is not ready for rate-only steering. */
    s16_ptp_servo_sync(s, 1000);
    assert(!s16_ptp_servo_update(s, 1002, &x) && f->writes == writes);
    x = measurement(0);
    x.sync_correction = INT64_MIN;
    s16_ptp_servo_sync(s, 1250);
    assert(!s16_ptp_servo_update(s, 1252, &x) && f->writes == writes);

    for (unsigned i = 0; i < 8; ++i) {
        observe(s, 1500 + i * 125, 2000000);
        assert(f->rate_ppb == -500000 && !s->locked);
    }
    observe(s, 2500, 0); /* Saturation must not store a large integral. */
    assert(f->rate_ppb == 0 && !s->locked);
    observe(s, 2625, -2000000);
    assert(f->rate_ppb == 500000 && !s->locked);
}

static void check_drift(struct s16_ptp_servo *s, struct fixture *f, int32_t drift_ppb)
{
    /* Independent time-domain plant: model the PHC behind a faster peer (or
     * ahead of a slower one), and apply the actual signed register word. */
    int64_t offset_milli_ns = drift_ppb > 0 ? 36200000 : -23000000;
    uint32_t now = 100;
    for (unsigned i = 0; i < 260; ++i) {
        unsigned interval_ms = i % 3 ? 125 : 250;
        now += interval_ms;
        offset_milli_ns += (f->rate_ppb - drift_ppb) * (int64_t)interval_ms;
        observe(s, now, offset_milli_ns / 1000);
        if (now > 30000) {
            assert(s->locked && offset_milli_ns < 50000 && offset_milli_ns > -50000);
            assert(f->rate_ppb > drift_ppb - 20 && f->rate_ppb < drift_ppb + 20);
        }
    }
}

int main(void)
{
    struct fixture f = {0};
    const struct s16_packet_bus bus = {&f, read_reg, write_reg};
    struct s16_ptp_servo servo;
    assert(!s16_ptp_servo_init(&servo, &bus) && f.writes == 0);
    f.board_id = 0x53313601u;
    assert(!s16_ptp_servo_init(&servo, &bus) && f.writes == 0);
    f.packet_id = 0x504b5401u;
    assert(s16_ptp_servo_init(&servo, &bus));
    check_measurement(&servo, &f);
    assert(s16_ptp_servo_init(&servo, &bus));
    check_qualification(&servo, &f);
    assert(s16_ptp_servo_init(&servo, &bus));
    check_bad_measurements(&servo, &f);
    assert(s16_ptp_servo_init(&servo, &bus));
    check_drift(&servo, &f, 10300);
    assert(s16_ptp_servo_init(&servo, &bus));
    check_drift(&servo, &f, -8300);
}
