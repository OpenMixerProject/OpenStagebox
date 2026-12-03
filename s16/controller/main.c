#include "board.h"
#include "controller.h"
#include "net.h"
#include "oca_model.h"
#include "oca_udp.h"
#include "panel.h"

/* The FPGA image selects the transport. AES67 adds the IP control plane;
 * both images use SPIBone routing and the same preamps and panel. */

enum {
    CSR_CORE_INFO = 0x800, CSR_CORE_STATUS = 0x80c,
    CORE_INFO_AES67 = 0x03100707, CORE_INFO_AES50 = 0x03020f0f,
    ROUTING = 0x80000000u,
    AES50_A_ACTIVE = 1 << 0, AES50_B_ACTIVE = 1 << 1,
    AES67_STATUS = 0x9001000c, AES67_CTRL = 0x90010018, AES67_MAC_LO = 0x9001001c,
    AES67_MAC_HI = 0x90010020, AES67_IP = 0x90010024, AES67_LEADER_LO = 0x90010028,
    AES67_LEADER_HI = 0x9001002c, AES67_TIME_SOURCE = 0x90010030,
    AES67_LOG_SYNC = 0x90010034, AES67_LOG_ANNOUNCE = 0x90010038,
    AES67_GM_PRIO1 = 0x9001003c, AES67_GM_PRIO2 = 0x90010040, AES67_GM_CLASS = 0x90010044,
    AES67_GM_ACCURACY = 0x90010048, AES67_RESET = 0x90010058,
    ETH_RX_MEM = 0x90000000u, ETH_TX_MEM = 0x90002000u,
    TX_STREAM_CFG = 0x90004000u, RX_STREAM_CFG = 0x90005000u,
    ETH_RX_LEN = 0x9001100c, ETH_RX_READY = 0x90011010, ETH_RX_ACK = 0x90011014,
    ETH_TX_LEN = 0x90011018, ETH_BYTES_PER_WORD = 0x9001101c,

    ST_LOCKED = 1 << 0, ST_LINK = 1 << 4, ST_TX_DONE = 1 << 7, CTRL_TX_REQUEST = 1 << 3,
    ST_AUDIO_CLOCK_TRUSTWORTHY = 1 << 11,
    OCA_PORT = 65000, RTP_PORT = 5004,
    SAMPLES_PER_PACKET = 48, PLAYOUT_DELAY = 48,
};

static struct net_config cfg;
static struct s16_oca_udp oca;
static struct s16_ui ui;
static unsigned bytes_per_word = 1;
static bool tx_started;
static uint8_t frame[NET_MAX_FRAME];
static uint32_t words[(NET_MAX_FRAME + 3) / 4];

static void fail(unsigned code)
{
    board_unmute(false);
    panel_set_digits(0x79 /* E */, panel_digit(code));
    for (;;) __asm__ volatile ("wfi");
}

/* ---- eth_buf frame transport --------------------------------------------- */

static bool eth_read(unsigned offset, uint8_t *dst, unsigned n)
{
    if (bytes_per_word == 4) {
        unsigned first = offset / 4, count = (offset + n + 3) / 4 - first;
        if (!spibone_read_burst(ETH_RX_MEM + first * 4, words, count)) return false;
        for (unsigned i = 0; i < n; ++i) {
            unsigned b = offset + i - first * 4;
            dst[i] = (uint8_t)(words[b / 4] >> (8 * (b % 4)));
        }
        return true;
    }
    if (!spibone_read_burst(ETH_RX_MEM + offset * 4, words, n)) return false;
    for (unsigned i = 0; i < n; ++i) dst[i] = (uint8_t)words[i];
    return true;
}

static void eth_poll(uint32_t now)
{
    uint32_t ready, raw;
    if (!spibone_read(ETH_RX_READY, &ready) || !(ready & 1)) return;
    if (spibone_read(ETH_RX_LEN, &raw)) {
        unsigned len = (raw & 0xffff) - 4;         /* the MAC keeps the FCS */
        unsigned head = len < 64 ? len : 64, need;
        if (len >= 14 && len <= 1518 && eth_read(0, frame, head) &&
            (need = net_rx_need(frame, len)) != 0 &&
            (need <= head || eth_read(head, frame + head, need - head)))
            net_rx(frame, len, now);
    }
    spibone_write(ETH_RX_ACK, 1);
    spibone_write(ETH_RX_ACK, 0);
}

bool net_send(const uint8_t *f, unsigned len)
{
    uint32_t status, ctrl;
    if (len > NET_MAX_FRAME) return false;
    for (unsigned i = 0; tx_started && i < 64; ++i)
        if (!spibone_read(AES67_STATUS, &status) || (status & ST_TX_DONE)) break;
    unsigned padded = len < 60 ? 60 : len, count;
    if (bytes_per_word == 4) {
        count = (padded + 3) / 4;
        for (unsigned i = 0; i < count; ++i) words[i] = 0;
        for (unsigned i = 0; i < len; ++i) words[i / 4] |= (uint32_t)f[i] << (8 * (i % 4));
    } else {
        count = padded;
        for (unsigned i = 0; i < count; ++i) words[i] = i < len ? f[i] : 0;
    }
    if (!spibone_write_burst(ETH_TX_MEM, words, count) ||
        !spibone_write(ETH_TX_LEN, padded) || !spibone_read(AES67_CTRL, &ctrl) ||
        !spibone_write(AES67_CTRL, ctrl | CTRL_TX_REQUEST) ||
        !spibone_write(AES67_CTRL, ctrl & ~(uint32_t)CTRL_TX_REQUEST)) return false;
    tx_started = true;
    return true;
}

/* ---- AES70 (OCP.1 over UDP) ---------------------------------------------- */

unsigned net_app_udp(const uint8_t src_mac[6], uint32_t src_ip, uint16_t src_port,
                     const uint8_t *payload, unsigned len, uint8_t *reply, unsigned cap)
{
    return (unsigned)s16_oca_udp_request(&oca, src_mac, src_ip, src_port, payload, len,
                                         reply, cap);
}

static void oca_events(void)
{
    static uint8_t buf[S16_OCA_UDP_PAYLOAD_MAX];
    size_t n = s16_oca_udp_event(&oca, buf, sizeof buf);
    if (n) (void)net_app_send(oca.peer_mac, oca.peer_ip, oca.peer_port, buf, (unsigned)n);
}

/* ---- FPGA setup ---------------------------------------------------------- */

static bool write_bytes(uint32_t base, const uint8_t *bytes, unsigned n)
{
    for (unsigned i = 0; i < n; ++i) words[i] = bytes[i];
    return spibone_write_burst(base, words, n);
}

static bool routes(unsigned first, unsigned end)
{
    for (unsigned dest = first; dest < end; ++dest)
        if (!spibone_write(ROUTING + dest * 4, s16_route(dest, &ui)))
            return false;
    return true;
}

/* Two senders of eight inputs each, one eight-channel receiver for line
 * outputs 1..8 (AES67 channels 1..8 of the matrix). Groups follow the UID. */
static bool streams(uint32_t uid)
{
    uint32_t base = 0xef450000u | (uid & 0xfefe);      /* 239.69.x.y */
    for (unsigned k = 0; k < NET_TX_STREAMS; ++k) {
        uint32_t group = base + k;
        uint32_t ssrc = uid * 2654435761u + k;
        uint8_t rec[20] = {(uint8_t)k, group >> 24, group >> 16, group >> 8, (uint8_t)group,
            8, SAMPLES_PER_PACKET};
        for (unsigned i = 0; i < 8; ++i) rec[7 + i] = (uint8_t)(k * 8 + i);
        rec[16] = ssrc >> 24; rec[17] = ssrc >> 16; rec[18] = ssrc >> 8; rec[19] = (uint8_t)ssrc;
        if (!write_bytes(TX_STREAM_CFG + k * 32 * 4, rec, sizeof rec)) return false;
        cfg.tx[k] = (struct net_stream){group, RTP_PORT, 8, (uint8_t)(1 + 8 * k)};
    }
    uint32_t rx = cfg.groups[0];
    uint8_t rec[17] = {rx >> 24, rx >> 16, rx >> 8, (uint8_t)rx, RTP_PORT >> 8, RTP_PORT & 0xff,
        0, 1, 2, 3, 4, 5, 6, 7, 8, PLAYOUT_DELAY + 2 * SAMPLES_PER_PACKET, SAMPLES_PER_PACKET};
    return write_bytes(RX_STREAM_CFG, rec, sizeof rec);
}

static bool aes67_setup(uint32_t uid)
{
    const uint8_t *m = cfg.mac;
    return spibone_write(AES67_MAC_LO, (uint32_t)m[2] << 24 | m[3] << 16 | m[4] << 8 | m[5]) &&
           spibone_write(AES67_MAC_HI, (uint32_t)m[0] << 8 | m[1]) &&
           spibone_write(AES67_TIME_SOURCE, 0xa0) &&          /* internal oscillator */
           spibone_write(AES67_LOG_SYNC, (uint8_t)-3) &&
           spibone_write(AES67_LOG_ANNOUNCE, 0) &&
           spibone_write(AES67_GM_PRIO1, 128) && spibone_write(AES67_GM_PRIO2, 128) &&
           spibone_write(AES67_GM_CLASS, 248) && spibone_write(AES67_GM_ACCURACY, 0xfe) &&
           streams(uid) &&
           spibone_write(AES67_RESET, 0);                     /* release PTP/TX/RX/ETH */
}

/* ---- input cards --------------------------------------------------------- */

static bool card_gain(unsigned ch, uint8_t word, uint32_t *finished)
{
    unsigned gain = word & ~S16_PHANTOM_BIT;
    const uint8_t cmd[] = {'*', ch < 8 ? '1' : '0', 'G', (uint8_t)('7' - (ch & 7)),
        '0', (uint8_t)('0' + gain / 10), (uint8_t)('0' + gain % 10),
        (word & S16_PHANTOM_BIT) ? '1' : '0', '#'};
    if (!board_uart_send(cmd, sizeof cmd)) return false;
    *finished = board_millis();
    return true;
}

static void cards_init(void)
{
    static const uint8_t init0[] = "*0R:W018B#", init1[] = "*1R:W018B#";
    board_delay_ms(250);
    if (!board_uart_send(init0, sizeof init0 - 1) || !board_uart_send(init1, sizeof init1 - 1))
        fail(3);
    uint32_t finished;
    for (unsigned ch = 0; ch < S16_PREAMP_CHANNELS; ++ch)
        if (!card_gain(ch, 0, &finished)) fail(3);
}

/* ---- main loop ----------------------------------------------------------- */

static void hex4(char *p, unsigned v)
{
    for (int i = 3; i >= 0; --i, v >>= 4) p[i] = "0123456789ABCDEF"[v & 15];
}

static void update_panel(uint32_t now, uint32_t status)
{
    uint8_t d[4];
    s16_ui_display(&ui, s16_oca_preamps(), now, d);
    panel_set_text(d);
    /* Each port gets a link/clock pair of bits in the stock LED table. */
    unsigned nibble = !!(status & ST_LINK) | (status & ST_LOCKED ? 2 : 0);
    if (ui.aes50_image)
        nibble = (status & AES50_A_ACTIVE ? 3 : 0) | (status & AES50_B_ACTIVE ? 12 : 0);
    panel_set_row(0, panel_status_leds(nibble, (now / 100) & 1));
    panel_set_row(1, s16_oca_preamps()[ui.channel] & S16_PHANTOM_BIT ? 2 : 0);
}

int s16_controller_main(void)
{
    board_init();
    panel_init();
    __asm__ volatile ("cpsie i" ::: "memory");
    panel_set_digits(0x40, 0x40);                           /* "--" */

    if (!board_fpga_boot()) fail(1);
    uint32_t info;
    /* Only these standalone images have the matrix and status layout below. */
    if (!spibone_read(CSR_CORE_INFO, &info) ||
        (info != CORE_INFO_AES67 && info != CORE_INFO_AES50))
        fail(2);
    unsigned lines_out = (info >> 8) & 0xff;
    const bool aes50 = info == CORE_INFO_AES50;
    ui.aes50_image = aes50;

    uint32_t uid = board_uid();
    if (!aes50) {
        uint32_t bpw;
        if (spibone_read(ETH_BYTES_PER_WORD, &bpw) && bpw == 4) bytes_per_word = 4;
        const uint8_t mac[6] = {0x02, 0x16, uid >> 24, uid >> 16, uid >> 8, (uint8_t)uid};
        for (unsigned i = 0; i < 6; ++i) cfg.mac[i] = mac[i]; /* locally administered */
        char name[] = "S16-0000";
        hex4(name + 4, uid & 0xffff);
        for (unsigned i = 0; i < sizeof name; ++i) cfg.name[i] = name[i];
        cfg.groups[0] = 0xef455310u;                        /* RX 239.69.83.16 */
        cfg.app_port = OCA_PORT;
        if (!aes67_setup(uid)) fail(2);
    }
    if (!routes(0, lines_out * 8)) fail(2);
    s16_oca_reset();
    s16_oca_board_profile(false);
    cards_init();
    if (!aes50) net_init(&cfg, uid);

    uint32_t status = 0, ip = 0, last_status = 0, gm_check = 0;
    struct s16_audio_mute audio_mute = {0};
    bool muted = true;
    for (;;) {
        uint32_t now = board_millis();
        if (now - last_status >= 10) {
            last_status = now;
            if (!spibone_read(aes50 ? CSR_CORE_STATUS : AES67_STATUS, &status)) status = 0;
            bool unmute = s16_audio_unmute(&audio_mute, now,
                status & (aes50 ? AES50_A_ACTIVE : ST_AUDIO_CLOCK_TRUSTWORTHY));
            if (muted == unmute) { board_unmute(unmute); muted = !unmute; }
        }
        if (!aes50) {
            eth_poll(now);
            net_poll(now, status & ST_LINK);
            if (net_ip() != ip) {
                ip = net_ip();
                spibone_write(AES67_IP, ip);
            }
        }
        if (!aes50 && now - gm_check >= 1000) {           /* SDP ts-refclk */
            gm_check = now;
            uint32_t lo, hi;
            uint8_t gm[8];
            if (spibone_read(AES67_LEADER_LO, &lo) && spibone_read(AES67_LEADER_HI, &hi)) {
                for (unsigned i = 0; i < 4; ++i) {
                    gm[i] = (uint8_t)(hi >> (24 - 8 * i));
                    gm[4 + i] = (uint8_t)(lo >> (24 - 8 * i));
                }
                bool changed = false;
                for (unsigned i = 0; i < 8; ++i) {
                    changed |= cfg.ptp_gm[i] != gm[i];
                    cfg.ptp_gm[i] = gm[i];
                }
                if (changed) net_config_changed();
            }
        }

        unsigned channel = ui.channel;
        if (s16_ui_event(&ui, s16_oca_preamps(), now, panel_encoder(), panel_pressed(),
                         panel_released(), panel_held())) {
            board_unmute(false);
            muted = true;
            audio_mute = (struct s16_audio_mute){0};
            if (!routes(0, 8)) fail(2);                     /* don't touch either cascade direction */
        }
        if (ui.channel != channel)                         /* headphones follow the selection */
            routes(S16_LINE_HP * 8, S16_LINE_HP * 8 + 2);

        if (!s16_oca_service_preamps(now, card_gain)) fail(3);
        if (!aes50) oca_events();
        update_panel(now, status);
    }
}
