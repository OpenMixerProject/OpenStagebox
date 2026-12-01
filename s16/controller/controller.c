#include "controller.h"

enum s16_identity_status s16_check_identity(s16_read_register read, void *context)
{
    if (!read)
        return S16_ID_NO_TRANSPORT;

    /* Stock v3.1 repeats an identity read once on a valid but unequal word. */
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        uint32_t word;
        if (!read(context, 0x10, &word))
            return S16_ID_READ_FAILED;
        if (word == 0x80030002u)
            return S16_ID_MATCH;
    }
    return S16_ID_MISMATCH;
}

struct s16_monitor s16_monitor_default(void)
{
    return (struct s16_monitor){S16_MONITOR_ANALOG, 1};
}

void s16_monitor_step(struct s16_monitor *monitor, enum s16_monitor_event event)
{
    if (event == S16_MONITOR_PRESS) {
        monitor->source = monitor->source == S16_MONITOR_AES50_B
                              ? S16_MONITOR_ANALOG : monitor->source + 1;
    }

    uint32_t last = monitor->source == S16_MONITOR_ANALOG ? 16 : 48;
    if (monitor->channel > last)
        monitor->channel = last;
    if (event == S16_MONITOR_NEXT && monitor->channel < last)
        ++monitor->channel;
    if (event == S16_MONITOR_PREVIOUS && monitor->channel > 1)
        --monitor->channel;
}

bool s16_preamp_service(struct s16_preamp *state, uint32_t now,
                        const uint8_t desired[static S16_PREAMP_CHANNELS], s16_preamp_send send)
{
    for (unsigned ch = 0; ch < S16_PREAMP_CHANNELS; ++ch) {
        uint8_t applied = state->applied[ch];
        uint8_t reconciled = desired[ch] & (applied | ~S16_PHANTOM_BIT);
        if (reconciled != applied) {
            if (send && !send(ch, reconciled, &now)) return false;
            state->applied[ch] = reconciled;
        }
    }

    if (state->has_enabled && now - state->last_enable < S16_PHANTOM_SPACING)
        return true;

    for (unsigned ch = 0; ch < S16_PREAMP_CHANNELS; ++ch) {
        if ((desired[ch] & S16_PHANTOM_BIT) && !(state->applied[ch] & S16_PHANTOM_BIT)) {
            if (send && !send(ch, desired[ch], &now)) return false;
            state->applied[ch] = desired[ch];
            state->last_enable = now;
            state->has_enabled = true;
            break;
        }
    }
    return true;
}

void s16_preamp_poll(struct s16_preamp *state, uint32_t now,
                     const uint8_t desired[static S16_PREAMP_CHANNELS])
{
    s16_preamp_service(state, now, desired, 0);
}
