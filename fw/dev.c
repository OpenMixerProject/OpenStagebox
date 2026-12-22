/* Routing and stream tables: shadow copies and their way into the FPGA. */
#include <string.h>
#include "hw.h"
#include "dev.h"
#include "regs.h"
#include "spibone.h"
#include "ethif.h"
#include "lwip/igmp.h"

#define SLOT_WORDS 32               /* stream tables: 32 words per slot */

uint8_t  mac[6];
char     dev_model[5];
char     dev_name[DEV_NAME_MAX];
int      fpga_ok;
uint8_t  lines_in, lines_out;
uint8_t  aes50_ports;
uint8_t  clk_source = CLK_AUTO;
uint8_t  routing[MAX_CHANNELS];
struct tx_stream tx_streams[TX_SLOTS];
struct rx_stream rx_streams[RX_SLOTS];
uint8_t  ptp_prio[2] = { 128, 128 };
uint8_t  sap_enabled = 1;
uint8_t  preamp[INPUTS];

static uint32_t rx_joined[RX_SLOTS];    /* group each slot is a member of */

char *put_str(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }

char *put_dec(char *p, uint32_t v)
{
    char b[10];
    int i = 0;
    do { b[i++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (i) *p++ = b[--i];
    *p = 0;
    return p;
}

char *put_hex2(char *p, uint8_t v)
{
    *p++ = "0123456789ABCDEF"[v >> 4];
    *p++ = "0123456789ABCDEF"[v & 15];
    *p = 0;
    return p;
}

char *put_ipaddr(char *p, uint32_t a)
{
    const uint8_t *b = (const uint8_t *)&a;
    for (int i = 0; i < 4; i++) { if (i) *p++ = '.'; p = put_dec(p, b[i]); }
    return p;
}

void dev_defaults(void)
{
    /* S32 and DL32 run the same binary: the model is the tag the image was
     * packed with (header word at 0x1C of the application, checked by the
     * bootloader, see tools/mcu_image.py) */
    const char *tag = (const char *)0x0800201Cu;
    int n = 0;
    while (n < 4 && tag[n] > ' ' && tag[n] < 0x7f) { dev_model[n] = tag[n]; n++; }
    dev_model[n] = 0;
    if (!n) put_str(dev_model, MODEL_FALLBACK);

    char *p = put_str(dev_name, dev_model);
    *p++ = '-';
    p = put_hex2(p, mac[3]); p = put_hex2(p, mac[4]); put_hex2(p, mac[5]);

#ifdef MODEL_S16
    for (int i = 0; i < 8; i++)  routing[DST_DA + i]  = (uint8_t)(SRC_NET + i + 1);       /* RX 1..8   -> D/A        */
    for (int i = 0; i < 2; i++)  routing[DST_HP + i]  = (uint8_t)(SRC_NET + i + 1);       /* RX 1, 2   -> headphones */
#else
    for (int i = 0; i < 16; i++) routing[DST_DA + i]  = (uint8_t)(SRC_NET + i + 1);       /* RX 1..16  -> D/A      */
    for (int i = 0; i < 16; i++) routing[DST_P16 + i] = (uint8_t)(SRC_NET + 16 + i + 1);  /* RX 17..32 -> UltraNet */
#endif
    for (int i = 0; i < INPUTS; i++) routing[DST_NET + i] = (uint8_t)(SRC_AD + i + 1);    /* A/D       -> TX       */
    for (int i = 0; i < INPUTS; i++) routing[DST_AES50 + i] = (uint8_t)(SRC_AD + i + 1);  /* A/D       -> AES50 TX */

    for (uint32_t s = 0; s < TX_SLOTS; s++) {       /* 8 channels each to 239.69.<mac5>.<slot+1> */
        struct tx_stream *t = &tx_streams[s];
        ip4_addr_t a;
        IP4_ADDR(&a, 239, 69, mac[5], s + 1);
        t->group = a.addr; t->active = 1; t->n = 8; t->spp = 48;
        for (uint32_t i = 0; i < 8; i++) t->ch[i] = (uint8_t)(s * 8 + i);
    }
    for (uint32_t s = 0; s < RX_SLOTS; s++) {
        struct rx_stream *r = &rx_streams[s];
        r->port = RTP_PORT; r->n = 8; r->delay = 96; r->spp = 48;
        for (uint32_t i = 0; i < 8; i++) r->ch[i] = (uint8_t)((s * 8 + i) % NET_CHANNELS);
    }
}

/* With an AES50 port the box is a stage box for the mixer on it: the D/A
 * outputs play AES50 RX 1:1, as the inputs go to AES50 TX 1:1. */
void dev_defaults_aes50(void)
{
    for (int i = 0; i < DA_OUTPUTS; i++) routing[DST_DA + i] = (uint8_t)(SRC_AES50 + i + 1);
}

/* S32 / DL32: the A/D converters put their eight channels on the TDM line
 * in reverse order (slot 0 = input 8 of the group). routing[] counts inputs
 * as on the front panel; this turns a source into what the FPGA has to be
 * told. */
static uint32_t route_hw(uint32_t src)
{
    if (src > lines_in * 8u) return 0;      /* default route to a source this bitstream does not have */
    if (AD_REVERSED && src > SRC_AD && src <= SRC_AD + INPUTS) return ((src - SRC_AD - 1) ^ 7) + SRC_AD + 1;
    return src;
}

int routing_set(uint32_t dst, uint32_t src)
{
    if (dst >= lines_out * 8u || src > lines_in * 8u) return -1;
    routing[dst] = (uint8_t)src;
    sb_write(OA_MEM_ROUTING + 4 * dst, route_hw(src));
    return 0;
}

void tx_apply(uint32_t slot)
{
    const struct tx_stream *t = &tx_streams[slot];
    uint8_t c[20] = { 0 };

    c[0] = (uint8_t)slot;
    if (t->active && t->group) {
        memcpy(&c[1], &t->group, 4);
        c[5] = t->n;
        c[6] = t->spp;
        memcpy(&c[7], t->ch, 8);
    }
    c[16] = mac[2]; c[17] = mac[3]; c[18] = mac[4]; c[19] = (uint8_t)(mac[5] + slot);  /* SSRC */
    sb_write_bytes(A67_MEM_TX_STREAM_CFG + slot * SLOT_WORDS * 4, c, sizeof c);
}

void rx_apply(uint32_t slot)
{
    const struct rx_stream *r = &rx_streams[slot];
    uint32_t group = r->active ? r->group : 0;
    ip4_addr_t g = { group }, old = { rx_joined[slot] };
    uint8_t c[17] = { 0 };

    if (group) {
        memcpy(&c[0], &group, 4);
        c[4] = (uint8_t)(r->port >> 8);
        c[5] = (uint8_t)r->port;
        memcpy(&c[6], r->ch, 8);
        c[14] = r->n;
        c[15] = r->delay;
        c[16] = r->spp;
    }
    sb_write_bytes(A67_MEM_RX_STREAM_CFG + slot * SLOT_WORDS * 4, c, sizeof c);

    if (!ip4_addr_ismulticast(&g)) g.addr = 0;
    if (old.addr == g.addr) return;
    rx_joined[slot] = g.addr;
    /* the membership belongs to the interface, other slots may share it */
    for (uint32_t s = 0; s < RX_SLOTS; s++) if (s != slot && rx_joined[s] == old.addr) old.addr = 0;
    if (old.addr) igmp_leavegroup_netif(&ethif, &old);
    if (g.addr) igmp_joingroup_netif(&ethif, &g);
}

void ptp_apply(void)
{
    sb_write(A67_AES67_CSR_PTP_GM_PRIORITY1, ptp_prio[0]);
    sb_write(A67_AES67_CSR_PTP_GM_PRIORITY2, ptp_prio[1]);
}

int clk_source_set(uint32_t src)
{
    if (src >= CLK_AES50 + aes50_ports) return -1;
    clk_source = (uint8_t)src;
    sb_write(CLKSEL_SELECT, src);
    return 0;
}

void dev_apply(void)
{
    if (aes50_ports) sb_write(CLKSEL_SELECT, clk_source);
    preamp_apply(preamp);
    for (uint32_t i = 0; i < lines_out * 8u; i++) sb_write(OA_MEM_ROUTING + 4 * i, route_hw(routing[i]));
    for (uint32_t s = 0; s < TX_SLOTS; s++) tx_apply(s);
    for (uint32_t s = 0; s < RX_SLOTS; s++) rx_apply(s);
    ptp_apply();
}
