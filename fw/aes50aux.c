/*
 * AES50 aux channel on the first AES50 port: what the stock firmware of the
 * stage boxes speaks with an X32 / M32 (taken from the stock S32 application
 * 3.1, port_tx 0x08003594, port_rx 0x0800375c and its main loop; the console
 * side is in OpenX32, software/omc/src/fpga.cpp).
 *
 * The bytes travel through the aux UART of the AES50 core, which the FPGA
 * puts on the control bus (rtl/core/aes50_aux_wb.vhd of OpenAudioFPGA): one
 * byte FIFO per direction. What is written without a pause leaves as one aux
 * packet.
 *
 * Message, all words little-endian:
 *   word 0   type | length in words << 8 | checksum << 16   (length with these two words)
 *   word 1   chain id: 3 characters of the boxes behind the sender | tag of the sender << 24
 *   ...      payload
 *   checksum = ~(fold(word 1) - fold(payload word) - ...), fold(w) = (w ^ w >> 16) & 0xFFFF
 *
 * The preamps have one setting each (preamp[] of dev.c), whoever sets it: console,
 * AES70 or the mixer on the other end. The mixer talks about the channels of the
 * AES50 link, so the routing table decides which preamp it means: AES50 TX channel n
 * that is fed by an A/D input stands for the preamp of that input. Channels fed by
 * something else, or by nothing, have no preamp for the mixer.
 *
 * Received:
 *   1     preamps, one byte per channel 1..48: gain step 0..19 (2.5 dB each), bit 7 = +48 V.
 *         A byte is taken over when it differs from the last one received for that
 *         channel or when the channel got another input: the mixer repeats its state,
 *         and that must not undo what was set here in between. Gain and phantom off
 *         are set at once, phantom on for one input per 100 ms, as the stock firmware
 *         does it. An input on several channels follows whichever changed last.
 *   5     block types of the sender, 6 characters; only shown
 *   0x10  name table of the sender; its first 16 bytes are the device name; only shown
 *   Everything else (MIDI, hop counter, bulk data for a second box) is ignored: there
 *   is no second AES50 port to forward it to.
 * Sent while the port has a link, once a second each:
 *   5     block types: '2' (remote controlled preamps) per 8 channels with an input, else ' '
 *   0x10  name table: model, then "IN n" for every channel with input n
 */
#include <string.h>
#include "board.h"
#include "hw.h"
#include "dev.h"
#include "regs.h"
#include "spibone.h"
#include "aes50aux.h"
#include "aes70_model.h"

#define AUX_STATUS  (OA_MEM_CLKCTL + 0x100u + 0x10u)    /* core 0 */
#define AUX_DATA    (OA_MEM_CLKCTL + 0x100u + 0x40u)    /* 48 words, all the same register */
#define AUX_WINDOW  48u
#define ST_PRESENT  (1u << 31)
#define ST_RX_LOST  (1u << 28)
#define ST_RX_COUNT 0x7FFu
#define DATA_VALID  0x100u

#define MSG_PREAMP  1u
#define MSG_BLOCKS  5u
#define MSG_NAMES   0x10u
#define LEN_PREAMP  15u             /* words, from the length table of the stock firmware (0x08004b88) */
#define LEN_BLOCKS  4u
#define LEN_NAMES   102u
#define KEEP        48u             /* payload bytes kept of a received message */

static uint8_t  present, link, remote;
static char     peer_name[17], peer_chain[5], peer_blocks[7];
static uint32_t rx_good, rx_bad, rx_lost, tx_count;

/* ---------------------------------------------------------------- receive */
static uint8_t  hdr[8], keep[KEEP];
static uint32_t pos, total, word, sum;      /* pos: bytes of the message so far, 0 = between two */
static uint32_t rx_time;                    /* of the last byte */

#define AES50_CH    48u
#define NOTHING     0xFFu
static uint8_t  seen[AES50_CH];             /* last byte of the mixer per channel, NOTHING = none yet */
static uint8_t  seen_in[AES50_CH];          /* and the input it was for */
static uint8_t  target[INPUTS];             /* what the mixer wants */
static uint8_t  pending[INPUTS];            /* target not reached yet */

/* input behind AES50 TX channel ch, NOTHING if it is not fed by an A/D */
static uint8_t input_of(uint32_t ch)
{
    uint32_t src = routing[DST_AES50 + ch];
    return src > SRC_AD && src <= SRC_AD + INPUTS ? (uint8_t)(src - SRC_AD - 1) : NOTHING;
}

static uint32_t fold(uint32_t w) { return (w ^ w >> 16) & 0xFFFFu; }

static void copy_text(char *d, const uint8_t *s, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) d[i] = s[i] >= ' ' && s[i] < 0x7F ? (char)s[i] : s[i] ? '?' : 0;
    d[n] = 0;
}

static void message(void)
{
    uint32_t type = hdr[0], len = hdr[1];
    char name[17];

    /* chain id as the stock firmware keeps it: the tag of the sender first */
    for (uint32_t i = 0; i < 4; i++) peer_chain[i] = hdr[7 - i] >= ' ' && hdr[7 - i] < 0x7F ? (char)hdr[7 - i] : ' ';
    if (type == MSG_PREAMP && len == LEN_PREAMP) {
        for (uint32_t ch = 0; ch < AES50_CH; ch++) {
            uint8_t in = input_of(ch), g = keep[ch] & 0x7F;
            if (g >= PREAMP_GAIN_STEPS) g = PREAMP_GAIN_STEPS - 1;
            g |= keep[ch] & PREAMP_PHANTOM;
            if (in != NOTHING && (g != seen[ch] || in != seen_in[ch])) {
                target[in] = g;
                pending[in] = 1;
            }
            seen[ch] = g;
            seen_in[ch] = in;
        }
        if (!remote) con_puts("aes50: the mixer sends preamp settings\n");
        remote = 1;
    } else if (type == MSG_BLOCKS && len == LEN_BLOCKS) {
        copy_text(peer_blocks, keep, 6);
    } else if (type == MSG_NAMES && len == LEN_NAMES) {
        copy_text(name, keep, 16);
        if (strcmp(name, peer_name)) {
            put_str(peer_name, name);
            con_puts("aes50: connected to "); con_puts(name); con_puts("\n");
        }
    }
}

static void rx_byte(uint8_t b)
{
    if (pos < 8) {
        hdr[pos++] = b;
        if (pos < 8) return;
        total = hdr[1] * 4u;
        if (total < 8) { pos = 0; rx_bad++; return; }
        sum = fold((uint32_t)hdr[4] | (uint32_t)hdr[5] << 8 | (uint32_t)hdr[6] << 16 | (uint32_t)hdr[7] << 24);
        word = 0;
    } else {
        if (pos - 8 < KEEP) keep[pos - 8] = b;
        word |= (uint32_t)b << 8 * (pos & 3);
        if ((++pos & 3) == 0) { sum = (sum - fold(word)) & 0xFFFFu; word = 0; }
    }
    if (pos < total) return;
    pos = 0;
    if ((~sum & 0xFFFFu) == ((uint32_t)hdr[2] | (uint32_t)hdr[3] << 8)) { rx_good++; message(); }
    else rx_bad++;
}

static void receive(void)
{
    uint32_t st, n, w[16];

    if (sb_read(AUX_STATUS, &st)) return;
    if (st & ST_RX_LOST) {              /* bytes are missing: start over between two messages */
        sb_write(AUX_STATUS, 1);
        rx_lost++;
        pos = 0;
        return;
    }
    n = st & ST_RX_COUNT;
    if (!n) {
        /* messages come in one piece: a pause inside one means it is broken */
        if (pos && millis - rx_time > 50) { pos = 0; rx_bad++; }
        return;
    }
    rx_time = millis;
    if (n > AUX_WINDOW) n = AUX_WINDOW;
    while (n) {
        uint32_t c = n > 16 ? 16 : n;
        if (sb_read_words(AUX_DATA, w, c)) return;
        for (uint32_t i = 0; i < c; i++) if (w[i] & DATA_VALID) rx_byte((uint8_t)w[i]);
        n -= c;
    }
}

/* ---------------------------------------------------------------- preamps */
static void preamp_follow(void)
{
    static uint32_t t;
    static uint8_t pass;
    int changed = 0;

    if (!remote || millis - t < 50) return;
    t = millis;
    for (uint32_t ch = 0; ch < INPUTS; ch++) {
        uint8_t w = target[ch], s = preamp[ch];
        if (!pending[ch]) continue;
        if ((w & 0x7F) != (s & 0x7F) || (s & PREAMP_PHANTOM & ~w)) {
            preamp[ch] = (uint8_t)((w & 0x7F) | (w & s & PREAMP_PHANTOM));
            changed = 1;
        }
        if (preamp[ch] == w) pending[ch] = 0;
    }
    if (++pass & 1) {
        for (uint32_t ch = 0; ch < INPUTS; ch++) {
            if (pending[ch]) {              /* only phantom on is left */
                preamp[ch] = target[ch];
                pending[ch] = 0;
                changed = 1;
                break;
            }
        }
    }
    if (changed) {
        preamp_apply(preamp);
        aes70_core_set_dirty();
    }
}

/* ------------------------------------------------------------------- send */
/* payload word i of our name table: 16 bytes model, then one entry of 8 bytes per
 * AES50 channel (type 2 = input with remote controlled preamp, "IN n") */
static uint32_t names_word(uint32_t i)
{
    uint8_t b[8], in;

    memset(b, 0, sizeof b);
    if (i < 4) {
        char m[17];
        memset(m, 0, sizeof m);
        put_str(m, dev_model);
        memcpy(b, m + 4 * i, 4);
        return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    }
    in = input_of(i / 2 - 2);
    if (in != NOTHING) {
        b[0] = 2;
        put_dec(put_str((char *)b + 1, "IN "), in + 1u);
    }
    i = (i & 1) * 4;
    return (uint32_t)b[i] | (uint32_t)b[i + 1] << 8 | (uint32_t)b[i + 2] << 16 | (uint32_t)b[i + 3] << 24;
}

static uint32_t blocks_word(uint32_t i)
{
    uint8_t b[8];
    for (uint32_t k = 0; k < 6; k++) {
        b[k] = ' ';
        for (uint32_t ch = 8 * k; ch < 8 * k + 8; ch++) if (input_of(ch) != NOTHING) b[k] = '2';
    }
    b[6] = b[7] = 0;
    i *= 4;
    return (uint32_t)b[i] | (uint32_t)b[i + 1] << 8 | (uint32_t)b[i + 2] << 16 | (uint32_t)b[i + 3] << 24;
}

static void send(uint32_t type, uint32_t len, uint32_t (*payload)(uint32_t))
{
    /* tag of the sender on port A, as the stock firmware of each box has it
     * (S32 / DL32 0x080035f8, S16 / DL16 0x08003838): 'W' S32, 'Y' DL32, 'A' S16,
     * 'N' DL16; nobody behind us, so the rest of the chain id is blank */
    uint32_t id = (uint32_t)(dev_model[0] == 'D' ? (dev_model[2] == '3' ? 'Y' : 'N')
                                                 : (dev_model[1] == '3' ? 'W' : 'A')) << 24 | 0x202020u;
    uint32_t cks = fold(id), st, w, n = 0;
    uint8_t b[AUX_WINDOW];

    /* only into an empty FIFO: bytes behind others would leave as part of their packet */
    if (sb_read(AUX_STATUS, &st) || (st >> 16 & 0x7FFu) < len * 4u || (st & (1u << 29))) {
        sb_write(AUX_STATUS, 2);
        return;
    }
    for (uint32_t i = 0; i < len - 2; i++) cks = (cks - fold(payload(i))) & 0xFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        w = i == 0 ? type | len << 8 | (~cks & 0xFFFFu) << 16 : i == 1 ? id : payload(i - 2);
        b[n++] = (uint8_t)w; b[n++] = (uint8_t)(w >> 8); b[n++] = (uint8_t)(w >> 16); b[n++] = (uint8_t)(w >> 24);
        if (n == AUX_WINDOW || i == len - 1) {
            sb_write_bytes(AUX_DATA, b, n);
            n = 0;
        }
    }
    tx_count++;
}

/* ------------------------------------------------------------------ public */
static void forget(void)
{
    remote = 0;
    pos = 0;
    memset(seen, NOTHING, sizeof seen);
    memset(pending, 0, sizeof pending);
    peer_name[0] = peer_chain[0] = peer_blocks[0] = 0;
}

void aes50aux_start(void)
{
    present = aes50_ports && (sb_get(AUX_STATUS) & ST_PRESENT);
    link = 0;
    forget();
    if (present) sb_write(AUX_STATUS, 3);
}

void aes50aux_poll(void)
{
    static uint32_t t_rx, t_link, t_cycle;
    static uint8_t names_due;

    if (!fpga_ok || !present) return;
    if (millis != t_rx) { t_rx = millis; receive(); }
    preamp_follow();

    if (millis - t_link >= 100) {
        uint8_t l = sb_get(AES50_STATUS(0)) & 1;
        t_link = millis;
        if (l != link) {
            link = l;
            con_puts(l ? "aes50: link up\n" : "aes50: link down\n");
            if (!l) forget();
            sb_write(AUX_STATUS, 3);
            t_cycle = millis;
            names_due = 0;
        }
    }
    if (!link) return;
    /* as the stock firmware: block types once a second, the names 320 ms later */
    if (millis - t_cycle >= 1000) {
        t_cycle += 1000;
        send(MSG_BLOCKS, LEN_BLOCKS, blocks_word);
        names_due = 1;
    } else if (names_due && millis - t_cycle >= 320) {
        names_due = 0;
        send(MSG_NAMES, LEN_NAMES, names_word);
    }
}

void aes50aux_status(void)
{
    con_puts("aes50  ");
    if (!aes50_ports) { con_puts("no AES50 core in this bitstream\n"); return; }
    con_puts(sb_get(AES50_STATUS(0)) & 1 ? "link up" : "link down");
    if (!present) { con_puts(", no aux channel in this bitstream\n"); return; }
    if (peer_name[0] || peer_chain[0]) {
        con_puts(", connected to \""); con_puts(peer_name);
        con_puts("\" chain \""); con_puts(peer_chain);
        con_puts("\" blocks \""); con_puts(peer_blocks); con_puts("\"");
    }
    if (remote) con_puts(", the mixer sends preamp settings");
    con_puts("\n       aux rx "); con_dec(rx_good);
    con_puts(" bad "); con_dec(rx_bad);
    con_puts(" overflows "); con_dec(rx_lost);
    con_puts("  tx "); con_dec(tx_count);
    con_puts("\n");
}
