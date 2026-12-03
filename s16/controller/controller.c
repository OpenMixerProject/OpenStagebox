#include "controller.h"

bool s16_audio_unmute(struct s16_audio_mute *state, uint32_t now, bool trustworthy)
{
    if (!trustworthy) {
        *state = (struct s16_audio_mute){0};
    } else if (!state->qualifying) {
        state->good_since = now;
        state->qualifying = true;
    } else if (now - state->good_since >= 250) {
        state->unmuted = true;
    }
    return state->unmuted;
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

uint32_t s16_route(unsigned dest, const struct s16_ui *ui)
{
    enum { A = S16_LINE_NET * 8, B = A + S16_AES50_BANKS * 8 };
    if (dest < 8) return A + dest + 1 + (ui->aes50_image ? ui->bank * 8 : 0);
    if (dest < 16) return ui->aes50_image ? 0 : A + dest + 1;
    if (dest < A) return dest - S16_LINE_HP * 8 < 2 ? ui->channel + 1 : 0;
    if (dest < A + 16) return dest - A + 1;
    if (ui->aes50_image) {
        if (dest < B) return B + (dest - A - 16) + 1;           /* B RX 1–32 -> A TX 17–48 */
        if (dest < B + 48) return A + (dest - B) + 1;           /* A RX 1–48 -> B TX 1–48 */
    }
    return 0;
}

static const char *const banks[S16_AES50_BANKS] = {"1-8", "09-16", "17-24",
                                                "25-32", "33-40", "41-48"};

static unsigned clamp(int value, unsigned max)
{
    return value < 0 ? 0 : (unsigned)value > max ? max : (unsigned)value;
}

bool s16_ui_event(struct s16_ui *ui, uint8_t desired[static S16_PREAMP_CHANNELS],
                  uint32_t now, int detents, uint8_t pressed, uint8_t released, uint8_t held)
{
    if (ui->editing_bank && now - ui->last_input >= S16_BANK_TIMEOUT) {
        ui->editing_bank = false;
        ui->config_down = false;
    }
    if (ui->view == S16_VIEW_GAIN && now - ui->last_input >= S16_VIEW_TIMEOUT)
        ui->view = S16_VIEW_CHANNEL;
    if (pressed | released | detents) ui->last_input = now;

    if (ui->aes50_image && (pressed & S16_BUTTON_CONFIG)) {
        ui->config_down = true;
        ui->config_at = now;
    }
    if ((released & S16_BUTTON_CONFIG) && ui->config_down) {
        ui->config_down = false;
        if (ui->editing_bank) ui->editing_bank = false;
        else if (now - ui->config_at >= S16_LONG_PRESS) {
            ui->pending_bank = ui->bank;
            ui->editing_bank = true;
            ui->view = S16_VIEW_CHANNEL;
            ui->scroll.text = 0;
        }
        return false;
    }

    if (ui->editing_bank) {
        if (ui->config_down) return false;
        ui->pending_bank = clamp(ui->pending_bank + detents, S16_AES50_BANKS - 1);
        if (pressed & S16_BUTTON_PUSH) {
            ui->editing_bank = false;
            if (ui->pending_bank != ui->bank) {
                ui->bank = ui->pending_bank;
                return true;
            }
        }
        return false;
    }

    if (pressed & S16_BUTTON_PUSH) ui->view = ui->view == S16_VIEW_CHANNEL ? S16_VIEW_GAIN : S16_VIEW_CHANNEL;
    if (held & S16_BUTTON_GAIN) ui->view = S16_VIEW_GAIN;
    if (released & S16_BUTTON_GAIN) ui->view = S16_VIEW_CHANNEL;
    if (pressed & S16_BUTTON_PHANTOM)
        desired[ui->channel] ^= S16_PHANTOM_BIT;
    if (ui->view == S16_VIEW_CHANNEL) ui->channel = clamp(ui->channel + detents, S16_PREAMP_CHANNELS - 1);
    else if (detents) {
        uint8_t *d = &desired[ui->channel];
        *d = (*d & S16_PHANTOM_BIT) | clamp((*d & ~S16_PHANTOM_BIT) + detents, S16_GAIN_MAX);
    }
    return false;
}

static unsigned scroll_cycle(unsigned length)
{
    return length <= 4 ? 800 : 1600 + 300 * (length - 5);
}

static void scroll(struct s16_scroll *s, const char *text, uint32_t now, uint8_t out[4])
{
    if (s->text != text) {
        *s = (struct s16_scroll){.text = text, .since = now};
        while (text[s->length]) ++s->length;
    }
    unsigned at = (now - s->since) % scroll_cycle(s->length);
    unsigned first = 0;
    if (s->length > 4 && at >= 800) {
        first = 1 + (at - 800) / 300;
        if (first > s->length - 4u) first = s->length - 4u;
    }
    for (unsigned i = 0; i < 4; ++i) out[i] = first+i < s->length ? (uint8_t)text[first+i] : ' ';
}

void s16_ui_display(struct s16_ui *ui, const uint8_t desired[static S16_PREAMP_CHANNELS],
                    uint32_t now, uint8_t out[4])
{
    if (ui->editing_bank) {
        scroll(&ui->scroll, banks[ui->pending_bank], now, out);
    } else {
        unsigned value = ui->view == S16_VIEW_GAIN ? desired[ui->channel] & ~S16_PHANTOM_BIT : ui->channel + 1u;
        out[0] = out[1] = ' ';
        out[2] = value >= 10 ? '0' + value / 10 : ' ';
        out[3] = ('0' + value % 10) | (ui->view == S16_VIEW_GAIN ? 128 : 0);
    }
}
