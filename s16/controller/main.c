#include "controller.h"
#include "oca_model.h"

/* RAM-only diagnostics, inspectable via ELF symbols. */
volatile enum s16_identity_status s16_identity = S16_ID_NOT_CHECKED;
volatile struct s16_monitor s16_monitor_selection;

#ifdef S16_P0AJA_RUNTIME
#include "oca_discovery.h"
#include "oca_udp.h"
#include "p0aja_io.h"

/* Isolated one-controller bench profile, matching the FPGA's LOCAL_MAC/IP. */
static struct s16_oca_udp peer = {.mac = {2,0,0,0,0,0x11}, .ip = 0xc0a80111,
    .peer_ip = 0xc0a80101, .port = 65000, .peer_port = 50000};
static uint8_t frame[S16_PACKET_MAX], reply[S16_PACKET_MAX];

static int receive_control(struct s16_packet_event *event)
{
    int n = s16_packet_receive(&p0aja_bus, frame, 14+20+8+S16_OCA_UDP_REQUEST_MAX, event);
    if (n < 0) {
        /* A DNS query with known answers can fill the MTU. Avoid copying
         * unrelated RTP through the GPIO mailbox. This is just a size/port
         * prefilter; the responder still validates the entire frame. */
        uint8_t port[2];
        if (s16_packet_peek(&p0aja_bus, port, 36, 2) && port[0] == 0x14 && port[1] == 0xe9)
            n = s16_packet_receive(&p0aja_bus, frame, sizeof frame, event);
        if (n < 0) s16_packet_discard(&p0aja_bus);
    }
    return n;
}

static bool cards_ready(void)
{
    return p0aja_bus.read(p0aja_bus.context, 0x0100000e) == 0x48413031u;
}

static bool card_gain(unsigned ch, uint8_t word, uint32_t *finished)
{
    unsigned gain = word & ~S16_PHANTOM_BIT;
    const uint8_t cmd[] = {'*', ch < 8 ? '1' : '0', 'G', '7' - (ch & 7),
        '0', '0' + gain / 10, '0' + gain % 10, (word & S16_PHANTOM_BIT) ? '1' : '0', '#'};
    if (!p0aja_uart_send(cmd, sizeof cmd)) return false;
    *finished = p0aja_millis();
    return true;
}

static bool cards_off(void)
{
    bool ok = true;
    uint32_t finished;
    for (unsigned ch = 0; ch < S16_PREAMP_CHANNELS; ++ch) {
        if (card_gain(ch, 0, &finished)) s16_preamp_state.applied[ch] = 0;
        else ok = false;
    }
    return ok;
}

#ifdef S16_P0AJA_ROUTES
#include "oca_stream.h"

enum { AUDIO_STATUS = 0x01000001, AUDIO_LEASE = 0x01000004 };
static struct s16_route_writer routes;
static bool lab_ready, armed;

static uint32_t audio_status(void)
{
    return p0aja_bus.read(p0aja_bus.context, AUDIO_STATUS);
}

static bool route_write(void *ctx, uint32_t selector, uint32_t value)
{
    (void)ctx;
    if (!p0aja_write_register(selector, value)) return false;
    if (selector == AUDIO_LEASE) {
        armed = false; /* writer only revokes; verify before the first config byte */
        if (audio_status() & 6) return false;
    }
    return true;
}

static bool service_routes(void)
{
    static const uint32_t ssrc[2] = {0xa1b2c301, 0xa1b2c302};
    /* A lost persistent lease or readiness can mean the FPGA restarted.
     * Never re-arm from cached config after that; require fresh startup. */
    uint32_t status = audio_status();
    if ((lab_ready && !(status & 1)) || (status & 6) != (armed ? 6u : 0u)) return false;
    if (!s16_oca_sync_routes(&routes, ssrc, route_write, NULL)) return false;
    if (!armed && lab_ready && (routes.group[0] || routes.group[1] || routes.group[2])) {
        if (!cards_ready() || audio_status() != 1 ||
            !p0aja_write_register(AUDIO_LEASE, 1) || audio_status() != 7) return false;
        armed = true;
    }
    return true;
}
#endif
#endif

void s16_controller_main(void)
{
    s16_monitor_selection = s16_monitor_default();
    s16_oca_reset();
#ifndef S16_P0AJA_RUNTIME
    s16_identity = s16_check_identity(0, 0);
    s16_oca_poll(0);
#else
    if (!p0aja_io_init()) { s16_identity = S16_ID_NO_TRANSPORT; return; }
    uint32_t start = p0aja_millis();
    while (p0aja_bus.read(p0aja_bus.context, 0x10) != 0x80030002u ||
           p0aja_bus.read(p0aja_bus.context, 0x01000000) != 0x53313601u) {
        if (p0aja_millis() - start >= 1000) { s16_identity = S16_ID_MISMATCH; return; }
    }
#ifdef S16_P0AJA_ROUTES
    /* A restarted MCU may inherit a live lease from its previous run. */
    if (!route_write(NULL, AUDIO_LEASE, 0)) return;
    lab_ready = audio_status() == 1;
    s16_oca_board_profile(true);
#else
    s16_oca_board_profile(false);
#endif
    while (!s16_packet_probe(&p0aja_bus) || !cards_ready()) {
        if (p0aja_millis() - start >= 1000) { s16_identity = S16_ID_MISMATCH; return; }
    }
#ifdef S16_P0AJA_ROUTES
    /* Clear all three pages even if the FPGA survived an MCU restart. */
    if (!service_routes()) return;
#endif
    /* Stock allows 25 countdowns (~250 ms) between releasing the cards
     * and sending their ADC setup. Do not send the output-card DAC setup. */
    start = p0aja_millis();
    while (p0aja_millis() - start < 250) {}
    if (!cards_ready()) { s16_identity = S16_ID_MISMATCH; return; }
    s16_identity = S16_ID_MATCH;
    static const uint8_t init0[] = "*0R:W018B#", init1[] = "*1R:W018B#";
    if (!p0aja_uart_send(init0, sizeof init0 - 1) || !p0aja_uart_send(init1, sizeof init1 - 1)) {
        (void)cards_off();
        return;
    }
    if (!cards_off()) return;

    size_t pending = 0;
    unsigned port = 0;
    bool recover = true;
    for (;;) {
        if (!cards_ready()) { recover = false; break; }
        struct s16_packet_event event;
        (void)s16_packet_completion(&p0aja_bus, &event);
        if (!pending) (void)s16_oca_udp_event(&peer, reply, sizeof reply, &pending, &port);
        if (!pending) {
            int n = receive_control(&event);
            if (n > 0) {
                port = event.port;
                if (!s16_oca_udp_dispatch(&peer, frame, (size_t)n, port, reply, sizeof reply, &pending))
                    (void)s16_oca_discovery_dispatch(&peer, 4, frame, (size_t)n, port, reply, sizeof reply, &pending);
            }
        }
#ifdef S16_P0AJA_ROUTES
        if (!service_routes()) break;
#endif
        if (!s16_oca_service_preamps(p0aja_millis(), card_gain)) break;
        if (pending && s16_packet_send(&p0aja_bus, reply, pending, port)) pending = 0;
    }
#ifdef S16_P0AJA_ROUTES
    (void)p0aja_write_register(AUDIO_LEASE, 0);
#endif
    /* A timed-out frame can have reached the AVR. Never retry a phantom
     * enable blindly. Attempt off before parking, unless the cards reset. */
    if (recover && cards_ready()) (void)cards_off();
#endif
}
