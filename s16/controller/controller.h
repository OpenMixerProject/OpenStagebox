#ifndef S16_CONTROLLER_H
#define S16_CONTROLLER_H

#include <stdbool.h>
#include <stdint.h>

enum s16_identity_status {
    S16_ID_NOT_CHECKED = 1,
    S16_ID_NO_TRANSPORT,
    S16_ID_MATCH,
    S16_ID_MISMATCH,
    S16_ID_READ_FAILED,
};

/* Receives a register selector, not a wire command. False means no valid word. */
typedef bool (*s16_read_register)(void *context, uint32_t selector, uint32_t *word);
enum s16_identity_status s16_check_identity(s16_read_register read, void *context);

enum s16_monitor_source {
    S16_MONITOR_ANALOG,
    S16_MONITOR_AES50_A,
    S16_MONITOR_AES50_B,
};

struct s16_monitor {
    enum s16_monitor_source source;
    uint32_t channel;  /* One-based. */
};

enum s16_monitor_event {
    S16_MONITOR_PRESS,
    S16_MONITOR_NEXT,
    S16_MONITOR_PREVIOUS,
};

struct s16_monitor s16_monitor_default(void);
/* Normalized, unmodified knob events only. No hardware state is changed. */
void s16_monitor_step(struct s16_monitor *monitor, enum s16_monitor_event event);

enum { S16_PREAMP_CHANNELS = 16, S16_PHANTOM_BIT = 0x80, S16_PHANTOM_SPACING = 100 };

struct s16_preamp {
    volatile uint8_t applied[S16_PREAMP_CHANNELS]; /* SRAM-only output, zero-based channels. */
    uint32_t last_enable;
    bool has_enabled;
};

/* Start with zeroed state. Desired holds gain 0–19 plus optional phantom bit 7.
 * Supply chronological nominal 1 ms ticks, with uint32_t wrap. No hardware I/O. */
void s16_preamp_poll(struct s16_preamp *state, uint32_t now,
                     const uint8_t desired[static S16_PREAMP_CHANNELS]);

/* send returns only after the complete card frame, updating finished_ms on
 * success. The cache records transmitted commands, not analog measurements. */
typedef bool (*s16_preamp_send)(unsigned channel, uint8_t word, uint32_t *finished_ms);
bool s16_preamp_service(struct s16_preamp *state, uint32_t now,
                        const uint8_t desired[static S16_PREAMP_CHANNELS], s16_preamp_send send);

#endif
