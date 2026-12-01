#ifndef S16_PTP_SERVO_H
#define S16_PTP_SERVO_H

#include "s16_packet.h"

/* One selected parent, one physical port, and an already aligned PHC epoch.
 * The caller owns identity/sequence checks, replay rejection, and timestamp
 * pairing. Discard outstanding work on link/parent changes or a PHC step. */
struct s16_ptp_exchange {
    struct s16_packet_stamp t1, t2, t3, t4;
    /* Signed PTP correctionField units (2^-16 ns), combined per direction. */
    int64_t sync_correction, delay_correction;
};

struct s16_ptp_servo {
    const struct s16_packet_bus *bus;
    int64_t integral;
    int32_t ppb;
    uint32_t last_sync_ms, last_exchange_ms;
    unsigned good_samples;
    bool sync_fresh, exchange_fresh, sync_pending, locked;
};

/* Initialize with the audio lease revoked. Checks the board and packet ABI
 * IDs and resets PHC frequency to nominal on success. On failure do not use
 * this instance. The bus must outlive it. */
bool s16_ptp_servo_init(struct s16_ptp_servo *, const struct s16_packet_bus *);
/* Invalidate qualification on link loss, parent change, or PHC step. Hold rate. */
void s16_ptp_servo_reset_session(struct s16_ptp_servo *);
/* Use a PHC-independent monotonic millisecond tick (uint32_t wrap is OK).
 * Poll even with no traffic and before making any qualification decision. */
void s16_ptp_servo_poll(struct s16_ptp_servo *, uint32_t now_ms);
/* One call per new validated two-step Sync/Follow_Up pair. A new pair
 * supersedes any unfinished exchange for the older pair. */
void s16_ptp_servo_sync(struct s16_ptp_servo *, uint32_t now_ms);
/* Complete the latest pair, once, with a matched successful wire TX stamp and
 * Delay_Resp. Returns true only when a measurement drove the PHC servo.
 * `locked` describes the PHC alone, never converter phase or audio permit. */
bool s16_ptp_servo_update(struct s16_ptp_servo *, uint32_t now_ms,
                          const struct s16_ptp_exchange *);

#endif
