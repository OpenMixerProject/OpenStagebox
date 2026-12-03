#include "controller.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned sent, sent_ch[32];
static uint8_t sent_word[32];
static uint32_t clock_ms;

static bool record(unsigned ch, uint8_t word, uint32_t *finished)
{
    sent_ch[sent] = ch;
    sent_word[sent++] = word;
    *finished = clock_ms;
    return true;
}

static void check_audio_mute(void)
{
    struct s16_audio_mute state = {0};
    uint32_t t = UINT32_MAX - 300;
    assert(!s16_audio_unmute(&state, t, false));            /* boot without sync */
    assert(!s16_audio_unmute(&state, t + 10, true));
    assert(!s16_audio_unmute(&state, t + 259, true));       /* 249 ms good */
    assert(s16_audio_unmute(&state, t + 260, true));        /* 250 ms good */
    assert(!s16_audio_unmute(&state, t + 270, false));      /* mute on first loss */
    assert(!s16_audio_unmute(&state, t + 280, true));
    assert(!s16_audio_unmute(&state, t + 290, false));      /* flicker resets hold-off */
    assert(!s16_audio_unmute(&state, t + 300, true));
    assert(!s16_audio_unmute(&state, t + 549, true));       /* across tick wrap */
    assert(s16_audio_unmute(&state, t + 550, true));
    assert(s16_audio_unmute(&state, t + 560, true));
    assert(!s16_audio_unmute(&state, t + 570, false));
}

static void check_preamps(void)
{
    struct s16_preamp st = {0};
    uint8_t want[S16_PREAMP_CHANNELS] = {0};
    want[3] = 5 | S16_PHANTOM_BIT;
    want[7] = S16_PHANTOM_BIT;
    want[9] = 12;
    clock_ms = 1000;
    assert(s16_preamp_service(&st, clock_ms, want, record));
    /* Gains first (phantom still off), then exactly one phantom enable. */
    assert(sent == 3 && sent_ch[0] == 3 && sent_word[0] == 5 && sent_ch[1] == 9 &&
           sent_word[1] == 12 && sent_ch[2] == 3 && sent_word[2] == (5 | S16_PHANTOM_BIT));
    clock_ms = 1099;
    assert(s16_preamp_service(&st, clock_ms, want, record) && sent == 3);
    clock_ms = 1100;
    assert(s16_preamp_service(&st, clock_ms, want, record) && sent == 4 && sent_ch[3] == 7);
    want[3] = 5;                                      /* phantom off is immediate */
    clock_ms = 1101;
    assert(s16_preamp_service(&st, clock_ms, want, record) && sent == 5 && sent_word[4] == 5);
}

static void check_routes(void)
{
    struct s16_ui ui = {.channel = 4};
    assert(s16_route(0, &ui) == 25 && s16_route(15, &ui) == 40);
    assert(s16_route(24, &ui) == 1 && s16_route(39, &ui) == 16 && s16_route(40, &ui) == 0);
    assert(s16_route(16, &ui) == 5 && s16_route(17, &ui) == 5 && s16_route(18, &ui) == 0);

    ui.aes50_image = true;
    assert(s16_route(16, &ui) == 5 && s16_route(17, &ui) == 5 && s16_route(18, &ui) == 0);
    assert(s16_route(120, &ui) == 0);
    for (unsigned bank = 0; bank < S16_AES50_BANKS; ++bank) {
        ui.bank = bank;
        for (unsigned ch = 0; ch < 8; ++ch) {
            assert(s16_route(ch, &ui) == 25 + bank * 8 + ch);
            assert(s16_route(8 + ch, &ui) == 0);
        }
        for (unsigned ch = 0; ch < 16; ++ch)            /* A TX: local inputs */
            assert(s16_route(24 + ch, &ui) == 1 + ch);
        for (unsigned ch = 0; ch < 32; ++ch)            /* A TX: shifted B RX */
            assert(s16_route(40 + ch, &ui) == 73 + ch);
        for (unsigned ch = 0; ch < 48; ++ch)            /* B TX: all of A RX */
            assert(s16_route(72 + ch, &ui) == 25 + ch);
    }
}

static void check_ui(void)
{
    struct s16_ui ui = {0};
    uint8_t want[S16_PREAMP_CHANNELS] = {0}, d[4];
    uint32_t t = 0;

    s16_ui_event(&ui, want, t, 20, 0, 0, 0);
    assert(ui.channel == 15);
    s16_ui_display(&ui, want, t, d);
    assert(memcmp(d, "  16", 4) == 0);
    s16_ui_event(&ui, want, t, -30, 0, 0, 0);
    assert(ui.channel == 0);

    s16_ui_event(&ui, want, t, 2, 0, 0, 0);           /* channel 3 */
    s16_ui_event(&ui, want, t, 0, S16_BUTTON_PUSH, 0, S16_BUTTON_PUSH);
    s16_ui_event(&ui, want, t += 100, 0, 0, S16_BUTTON_PUSH, 0);
    assert(ui.view == S16_VIEW_GAIN);
    s16_ui_event(&ui, want, t, 25, S16_BUTTON_PHANTOM, 0, 0);
    assert(want[2] == (S16_GAIN_MAX | S16_PHANTOM_BIT) && !want[1] && !want[3]);
    s16_ui_display(&ui, want, t, d);
    assert(d[2] == '1' && d[3] == ('9' | 0x80));
    s16_ui_event(&ui, want, t, -4, 0, 0, 0);
    assert(want[2] == (15 | S16_PHANTOM_BIT));
    s16_ui_event(&ui, want, t += S16_VIEW_TIMEOUT, 0, 0, 0, 0);
    assert(ui.view == S16_VIEW_CHANNEL);

    s16_ui_event(&ui, want, t, 1, S16_BUTTON_GAIN, 0, S16_BUTTON_GAIN);
    assert(ui.view == S16_VIEW_GAIN && ui.channel == 2 && want[2] == (16 | S16_PHANTOM_BIT));
    s16_ui_event(&ui, want, t, 0, 0, S16_BUTTON_GAIN, 0);
    assert(ui.view == S16_VIEW_CHANNEL);

    const unsigned config = S16_BUTTON_CONFIG;
    s16_ui_event(&ui, want, t, 0, config, 0, config);
    assert(!s16_ui_event(&ui, want, t + S16_LONG_PRESS, 0, 0, config, 0));
    assert(!ui.editing_bank && ui.bank == 0);           /* AES67 has no bank edit */
}

static void check_bank_ui(void)
{
    struct s16_ui ui = {.aes50_image = true};
    uint8_t want[S16_PREAMP_CHANNELS] = {0}, d[4];
    const unsigned config = S16_BUTTON_CONFIG, push = S16_BUTTON_PUSH;
    uint32_t t = 0;

    s16_ui_event(&ui, want, t, 0, config, 0, config);
    assert(!s16_ui_event(&ui, want, t += S16_LONG_PRESS - 1, 0, 0, config, 0));
    assert(!ui.editing_bank);
    s16_ui_event(&ui, want, t, 0, config, 0, config);
    assert(!s16_ui_event(&ui, want, t += S16_LONG_PRESS, 0, 0, 0, config));
    assert(!ui.editing_bank);                          /* wait for release */
    assert(!s16_ui_event(&ui, want, ++t, 0, 0, config, 0));
    assert(ui.editing_bank && ui.bank == 0);
    s16_ui_event(&ui, want, t, -5, 0, 0, 0);
    s16_ui_display(&ui, want, t, d);
    assert(memcmp(d, "1-8 ", 4) == 0);
    assert(!s16_ui_event(&ui, want, t, 9, S16_BUTTON_PHANTOM, 0, S16_BUTTON_GAIN));
    assert(ui.bank == 0 && want[0] == 0 && ui.channel == 0); /* preview only */
    s16_ui_display(&ui, want, t, d);
    assert(memcmp(d, "41-4", 4) == 0);
    s16_ui_display(&ui, want, t + 1599, d);
    assert(memcmp(d, "1-48", 4) == 0);
    s16_ui_display(&ui, want, t += 1600, d);
    assert(memcmp(d, "41-4", 4) == 0);
    assert(s16_ui_event(&ui, want, t, 0, push, 0, push));
    assert(!ui.editing_bank && ui.bank == 5 && s16_route(0, &ui) == 65);
    assert(!s16_ui_event(&ui, want, ++t, 0, 0, push, 0));
    assert(ui.view == S16_VIEW_CHANNEL);

    s16_ui_event(&ui, want, t, 0, config, 0, config);
    s16_ui_event(&ui, want, t += S16_LONG_PRESS, 0, 0, config, 0);
    assert(ui.editing_bank && ui.pending_bank == 5);
    assert(!s16_ui_event(&ui, want, t, 0, push, 0, push));  /* unchanged */
    assert(!ui.editing_bank && ui.bank == 5);
    s16_ui_event(&ui, want, ++t, 0, 0, push, 0);

    s16_ui_event(&ui, want, t, 0, config, 0, config);
    s16_ui_event(&ui, want, t += S16_LONG_PRESS, 0, 0, config, 0);
    s16_ui_event(&ui, want, t, -1, 0, 0, 0);
    s16_ui_event(&ui, want, t, 0, config, 0, config);
    assert(!s16_ui_event(&ui, want, t += 30, 0, 0, config, 0));
    assert(!ui.editing_bank && ui.bank == 5);           /* CONFIG cancels */

    s16_ui_event(&ui, want, t, 0, config, 0, config);
    s16_ui_event(&ui, want, t += S16_LONG_PRESS, 0, 0, config, 0);
    s16_ui_event(&ui, want, t, -1, 0, 0, 0);
    s16_ui_event(&ui, want, t + S16_BANK_TIMEOUT - 1, 0, 0, 0, 0);
    assert(ui.editing_bank);
    assert(!s16_ui_event(&ui, want, t + S16_BANK_TIMEOUT, 0, 0, 0, 0));
    assert(!ui.editing_bank && ui.bank == 5);           /* inactivity cancels */
}

int main(void)
{
    check_audio_mute();
    check_preamps();
    check_routes();
    check_ui();
    check_bank_ui();
    puts("Controller policy checks passed");
}
