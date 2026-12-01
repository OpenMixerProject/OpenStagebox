#include "s16_ptp_servo.h"

enum {
    BOARD_ID = 0x01000000,
    PHC_RATE = 0x01000009,
    TIMEOUT_MS = 3000,
    MIN_INTERVAL_MS = 16,
    LOCK_SAMPLES = 4,
    LOCK_NS = 1000,
    UNLOCK_NS = 3000,
    MAX_PHASE_NS = 100000000,
    MAX_PATH_NS = 10000000,
    MAX_PPB = 500000,
    I_SCALE = 8000,
    NS_PER_SEC = 1000000000,
    CORRECTION_SCALE = 65536,
};

static void set_rate(struct s16_ptp_servo *s, int32_t ppb)
{
    s->bus->write(s->bus->context, PHC_RATE, (uint32_t)ppb & 0xfffffu);
    s->ppb = ppb;
}

bool s16_ptp_servo_init(struct s16_ptp_servo *s, const struct s16_packet_bus *bus)
{
    *s = (struct s16_ptp_servo){0};
    if (bus->read(bus->context, BOARD_ID) != 0x53313601u || !s16_packet_probe(bus))
        return false;
    s->bus = bus;
    set_rate(s, 0);
    return true;
}

static void unqualify(struct s16_ptp_servo *s)
{
    s->locked = false;
    s->good_samples = 0;
}

void s16_ptp_servo_reset_session(struct s16_ptp_servo *s)
{
    s->sync_fresh = false;
    s->sync_pending = false;
    s->exchange_fresh = false;
    unqualify(s);
}

void s16_ptp_servo_poll(struct s16_ptp_servo *s, uint32_t now_ms)
{
    if (s->sync_fresh && now_ms - s->last_sync_ms >= TIMEOUT_MS)
        s16_ptp_servo_reset_session(s);
    if (s->exchange_fresh && now_ms - s->last_exchange_ms >= TIMEOUT_MS) {
        s->exchange_fresh = false;
        unqualify(s);
    }
}

void s16_ptp_servo_sync(struct s16_ptp_servo *s, uint32_t now_ms)
{
    s16_ptp_servo_poll(s, now_ms);
    s->last_sync_ms = now_ms;
    s->sync_fresh = true;
    s->sync_pending = true;
}

/* Subtract before scaling: a full 48-bit PTP epoch in ns won't fit int64_t. */
static bool corrected_delta(struct s16_packet_stamp a, struct s16_packet_stamp b,
                            int64_t correction, int64_t *delta)
{
    const int64_t correction_limit = (int64_t)NS_PER_SEC * CORRECTION_SCALE;
    if (!a.valid || !b.valid || (a.seconds >> 48) || (b.seconds >> 48) ||
        a.nanoseconds >= NS_PER_SEC || b.nanoseconds >= NS_PER_SEC ||
        correction < -correction_limit || correction > correction_limit)
        return false;
    int64_t seconds = (int64_t)a.seconds - (int64_t)b.seconds;
    if (seconds < -1 || seconds > 1)
        return false;
    *delta = (seconds * NS_PER_SEC + (int64_t)a.nanoseconds - b.nanoseconds) *
             CORRECTION_SCALE - correction;
    return true;
}

bool s16_ptp_servo_update(struct s16_ptp_servo *s, uint32_t now_ms,
                          const struct s16_ptp_exchange *x)
{
    s16_ptp_servo_poll(s, now_ms);
    if (!s->sync_pending)
        return false;
    s->sync_pending = false;
    uint32_t dt = s->exchange_fresh ? now_ms - s->last_exchange_ms : 0;
    if (s->exchange_fresh && dt < MIN_INTERVAL_MS)
        return false;

    int64_t forward, reverse;
    const int64_t half_scale = 2 * CORRECTION_SCALE;
    if (!corrected_delta(x->t2, x->t1, x->sync_correction, &forward) ||
        !corrected_delta(x->t4, x->t3, x->delay_correction, &reverse) ||
        forward + reverse < 0 || forward + reverse > MAX_PATH_NS * half_scale ||
        forward - reverse < -MAX_PHASE_NS * half_scale ||
        forward - reverse > MAX_PHASE_NS * half_scale) {
        unqualify(s);
        return false;
    }

    /* Negative feedback: an ahead-of-parent PHC must be slowed down. Kp is
     * 1/2 s^-1 and Ki is 1/8 s^-2, using elapsed ms and an unrounded I term. */
    int64_t error = (reverse - forward) / half_scale;
    int64_t proportional = error * (I_SCALE / 2);
    int64_t candidate = s->integral + error * dt;
    const int64_t limit = (int64_t)MAX_PPB * I_SCALE;
    if (candidate > limit) candidate = limit;
    if (candidate < -limit) candidate = -limit;
    /* Do not wind up against the rate limit; always allow unwinding. */
    if ((candidate + proportional <= limit || candidate < s->integral) &&
        (candidate + proportional >= -limit || candidate > s->integral))
        s->integral = candidate;
    int64_t command = s->integral + proportional;
    bool saturated = command >= limit || command <= -limit;
    if (command > limit) command = limit;
    if (command < -limit) command = -limit;
    set_rate(s, (int32_t)(command / I_SCALE));
    s->last_exchange_ms = now_ms;
    s->exchange_fresh = true;

    if (saturated || error < -UNLOCK_NS || error > UNLOCK_NS)
        unqualify(s);
    else if (!s->locked) {
        if (error < -LOCK_NS || error > LOCK_NS)
            s->good_samples = 0;
        else if (++s->good_samples == LOCK_SAMPLES)
            s->locked = true;
    }
    return true;
}
