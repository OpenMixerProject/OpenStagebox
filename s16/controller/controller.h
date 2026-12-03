#ifndef S16_CONTROLLER_H
#define S16_CONTROLLER_H

#include <stdbool.h>
#include <stdint.h>

/* Evaluate only on a fresh clock-status sample; a failed read is untrusted.
 * Zero initialization starts muted and discards any prior qualification. */
struct s16_audio_mute {
    uint32_t good_since;
    bool qualifying, unmuted;
};
bool s16_audio_unmute(struct s16_audio_mute *state, uint32_t now, bool trustworthy);

enum { S16_PREAMP_CHANNELS = 16, S16_PHANTOM_BIT = 0x80, S16_PHANTOM_SPACING = 100,
       S16_GAIN_MAX = 19 };

struct s16_preamp {
    volatile uint8_t applied[S16_PREAMP_CHANNELS]; /* zero-based channels */
    uint32_t last_enable;
    bool has_enabled;
};

/* send returns only after the complete card frame, updating finished_ms on
 * success. Gain and phantom-off changes go first; phantom enables are spaced
 * by at least S16_PHANTOM_SPACING ms. The cache records sent commands. */
typedef bool (*s16_preamp_send)(unsigned channel, uint8_t word, uint32_t *finished_ms);
bool s16_preamp_service(struct s16_preamp *state, uint32_t now,
                        const uint8_t desired[static S16_PREAMP_CHANNELS], s16_preamp_send send);
/* The same policy without hardware: updates the cache only. */
void s16_preamp_poll(struct s16_preamp *state, uint32_t now,
                     const uint8_t desired[static S16_PREAMP_CHANNELS]);

/* TDM8 matrix lanes: 0/1 converters, 2 headphones, 3+ network. */
enum { S16_LINE_HP = 2, S16_LINE_NET = 3, S16_AES50_BANKS = 6 };

enum s16_view { S16_VIEW_CHANNEL, S16_VIEW_GAIN };
enum { S16_BUTTON_PUSH = 1 << 0, S16_BUTTON_CONFIG = 1 << 1,
       S16_BUTTON_GAIN = 1 << 2, S16_BUTTON_PHANTOM = 1 << 4,
       S16_LONG_PRESS = 2000, S16_VIEW_TIMEOUT = 5000, S16_BANK_TIMEOUT = 30000 };

struct s16_scroll { const char *text; uint32_t since; uint8_t length; };
struct s16_ui {
    uint8_t channel, bank, pending_bank;
    enum s16_view view;
    bool aes50_image;                       /* fixed at boot */
    bool config_down, editing_bank;
    struct s16_scroll scroll;
    uint32_t config_at, last_input;
};

/* Matrix word for destination line * 8 + slot: 0 = off, else source + 1. */
uint32_t s16_route(unsigned dest, const struct s16_ui *ui);

/* Panel events since the last call: encoder detents, button bit masks
 * (bit b = button b + 1) and the debounced held state. desired holds the
 * preamp words (gain 0..19 | phantom bit), shared with AES70.
 * Returns true only when the live AES50 output bank changes. */
bool s16_ui_event(struct s16_ui *ui, uint8_t desired[static S16_PREAMP_CHANNELS],
                  uint32_t now, int detents, uint8_t pressed, uint8_t released, uint8_t held);
/* Text window, left to right. The high bit adds a decimal point. */
void s16_ui_display(struct s16_ui *ui, const uint8_t desired[static S16_PREAMP_CHANNELS],
                    uint32_t now, uint8_t out[4]);

#endif
