/*
 * openstagebox: housekeeping firmware for the S32 / DL32 running OpenAudioFPGA
 * (platform dls32_lattice: one AES67 port on AES50 A, PTP in the FPGA).
 *
 * The FPGA does audio, RTP and PTP on its own. This firmware
 *   - loads the FPGA and checks the control bus (SPIBone on SPI1),
 *   - releases and configures the converters,
 *   - writes MAC, PTP parameters, routing and stream tables,
 *   - runs lwIP on the Ethernet buffer of the AES67 core: DHCP with AutoIP
 *     fallback, ARP, ping, IGMP memberships for PTP and the RX streams,
 *   - announces the TX streams with SAP/SDP (sap.c) and is remote controlled
 *     with AES70 (aes70_dev.c, aes70_net.c; found through mDNS),
 *   - speaks the aux protocol of the X32 / M32 on the AES50 port: preamp gain
 *     and phantom power from the console (aes50aux.c),
 *   - shows the state on the LEDs and offers a console on the debug UART
 *     (PB6 TX / PB7 RX, 38400 8N1) and on the USB port (CDC-ACM, see
 *     usbcdc.c). Numbers on the console are hex unless
 *     noted, addresses dotted decimal.
 *
 * Nothing is stored: name, routing and streams are back at their defaults
 * after a power cycle.
 */
#include <string.h>
#include "board.h"
#include "hw.h"
#ifndef MODEL_S16
#include "s32hw.h"                  /* converters_init() for `cv` */
#endif
#include "regs.h"
#include "spibone.h"
#include "ethif.h"
#include "dev.h"
#include "sap.h"
#include "aes70_net.h"
#include "aes50aux.h"
#include "aes70_model.h"
#include "lwip/dhcp.h"
#include "lwip/autoip.h"
#include "lwip/igmp.h"
#include "lwip/ip4_addr.h"
#include "lwip/stats.h"

void port_rand_seed(uint32_t s);

/* ---- bitstream ---- */
#define ST_PTP_LOCKED    (1u << 0)
#define ST_LINK          (1u << 4)
#define ST_RX_OVERFLOW   (1u << 8)
#define ST_PTP_LEADER    (1u << 9)
#define ST_PTP_FOLLOWER  (1u << 10)

/* ---------------------------------------------------------------- output */
static void put_ip(uint32_t a)          /* network byte order */
{
    const uint8_t *b = (const uint8_t *)&a;
    for (int i = 0; i < 4; i++) { if (i) con_putc('.'); con_dec(b[i]); }
}

static void put_int(int32_t v)
{
    if (v < 0) { con_putc('-'); v = -v; }
    con_dec((uint32_t)v);
}

static void put_reg(const char *name, uint32_t v)
{
    con_puts(name); con_hex(v, 8);
}

/* ------------------------------------------------------------------ FPGA */
static void fpga_set_ip(void)
{
    sb_write(A67_AES67_CSR_IP_ADDR, lwip_ntohl(ip4_addr_get_u32(netif_ip4_addr(&ethif))));
}

static int mute_force = -1;             /* console: 0 / 1, -1 = automatic */
static int mute_now = 2;                /* state after board_init() */

/* Load the bitstream and configure everything in it. Returns 1 if it runs. */
static int fpga_bringup(void)
{
    uint32_t v = 0, info;

    fpga_ok = 0;
    if (mute_now != 2) { mute_set(2); mute_now = 2; }      /* no audio clock while it loads */
    fpga_load();                                    /* PROGRAMN, wait DONE */
    sb_init();
    for (uint32_t t0 = millis; millis - t0 < 3000;) {       /* PLLs lock, reset released */
        if (sb_write(OA_CTRL_SCRATCH, 0x5A32D167u) == 0 && sb_read(OA_CTRL_SCRATCH, &v) == 0
            && v == 0x5A32D167u) break;
        delay_ms(20);
    }
    if (v != 0x5A32D167u) {
        con_puts("FPGA: no answer on the control bus - is the OpenAudioFPGA " BITSTREAM " bitstream in the flash?\n");
        return 0;
    }
    info = sb_get(OA_CORE_INFO);
    put_reg("FPGA: core_info ", info);
    put_reg(" version ", sb_get(OA_CORE_VERSION));
    put_reg(" aes67 cfg ", sb_get(A67_AES67_CSR_SYSTEM_CFG_FLAGS));
    put_reg(" rx ", sb_get(A67_AES67_CSR_SYSTEM_CFG_RX));
    put_reg(" tx ", sb_get(A67_AES67_CSR_SYSTEM_CFG_TX));
    con_puts("\n");
    if (info >> 24 != PLATFORM_ID) con_puts("FPGA: warning, not the " BITSTREAM " platform\n");
    /* clock select and AES50 registers: since core version 4 */
    aes50_ports = sb_get(OA_CORE_VERSION) >= 0x00040000u ? (uint8_t)(info >> 16 & 0xF) : 0;
    if (aes50_ports > MAX_AES50) aes50_ports = MAX_AES50;
    /* default routing with an AES50 port, once: a reload keeps what was set since */
    static uint8_t defaults_done;
    if (!defaults_done && (info >> 16 & 0xF)) dev_defaults_aes50();
    defaults_done = 1;
    /* size of the routing matrix: TDM lines in / out of this bitstream */
    lines_in = (uint8_t)(info & 0xFF);
    lines_out = (uint8_t)(info >> 8 & 0xFF);
    if (lines_in > MAX_LINES || lines_out > MAX_LINES) {
        con_puts("FPGA: warning, more TDM lines than this firmware has room for - the rest is not routed\n");
        if (lines_in > MAX_LINES) lines_in = MAX_LINES;
        if (lines_out > MAX_LINES) lines_out = MAX_LINES;
    }
    if (sb_get(A67_AES67_CSR_SYSTEM_CFG_FLAGS) & 1)
        con_puts("FPGA: warning, bitstream expects PTP in software - no clock sync with this firmware\n");

    hw_fpga_started();                              /* converters */

    /* AES67 core: identity and PTP parameters, then out of reset */
    sb_write(A67_AES67_CSR_MAC_ADDR_LO, (uint32_t)mac[2] << 24 | (uint32_t)mac[3] << 16 | (uint32_t)mac[4] << 8 | mac[5]);
    sb_write(A67_AES67_CSR_MAC_ADDR_HI, (uint32_t)mac[0] << 8 | mac[1]);
    fpga_set_ip();
    sb_write(A67_AES67_CSR_PTP_TIME_SOURCE, 0xA0);              /* internal oscillator */
    sb_write(A67_AES67_CSR_PTP_LOG_MSG_INTERVAL, (uint8_t)-3);  /* sync 8/s   */
    sb_write(A67_AES67_CSR_PTP_ANNOUNCE_MSG_INTERVAL, 0);       /* announce 1/s */
    sb_write(A67_AES67_CSR_PTP_GM_CLOCK_CLASS, 248);
    sb_write(A67_AES67_CSR_PTP_GM_CLOCK_ACCURACY, 0xFE);
    dev_apply();                                    /* routing, streams, PTP priorities */
    sb_write(A67_AES67_CSR_RESET, 0);

    fpga_ok = 1;
    aes50aux_start();
    return 1;
}

/* ---------------------------------------------------------------- status */
static void net_status(struct netif *nif)
{
    if (fpga_ok) fpga_set_ip();
    con_puts("net: ");
    if (ip4_addr_isany_val(*netif_ip4_addr(nif))) { con_puts("no address\n"); return; }
    put_ip(netif_ip4_addr(nif)->addr);
    con_puts(" mask "); put_ip(netif_ip4_netmask(nif)->addr);
    con_puts(" gw ");   put_ip(netif_ip4_gw(nif)->addr);
    con_puts("\n");
}

static const char *ptp_role(uint32_t st)
{
    return st & ST_PTP_LEADER ? "leader" : st & ST_PTP_FOLLOWER ? "follower" : "listening";
}

static void status(void)
{
    uint32_t st = sb_get(A67_AES67_CSR_STATUS);

    con_puts("fpga   "); con_puts(fpga_ok ? "running" : "NOT RUNNING");
    put_reg("  info ", sb_get(OA_CORE_INFO));
    put_reg("  config ", sb_get(OA_CORE_CONFIG));
    con_puts("  bus errors fpga "); con_dec(sb_get(OA_CTRL_BUS_ERRORS));
    con_puts(" spi "); con_dec(sb_errors);
    con_puts("\nname   "); con_puts(dev_name);
    con_puts("   aes70 port "); con_dec(AES70_PORT);
    con_puts(", controllers "); con_dec((uint32_t)aes70_net_sessions());
    con_puts(", sap "); con_puts(sap_enabled ? "on" : "off");
    con_puts("\nmac    ");
    for (int i = 0; i < 6; i++) { if (i) con_putc(':'); con_hex(mac[i], 2); }
    con_puts("\nlink   "); con_puts(st & ST_LINK ? "up" : "down");
    con_puts("   rx "); con_dec(eth_rx_frames);
    con_puts(" dropped "); con_dec(eth_rx_dropped);
    con_puts("  tx "); con_dec(eth_tx_frames);
    con_puts(" errors "); con_dec(eth_tx_errors);
    con_puts("\nip     "); put_ip(netif_ip4_addr(&ethif)->addr);
    con_puts(" mask "); put_ip(netif_ip4_netmask(&ethif)->addr);
    con_puts(" gw "); put_ip(netif_ip4_gw(&ethif)->addr);
    con_puts(dhcp_supplied_address(&ethif) ? "  (dhcp)" : netif_dhcp_data(&ethif) ? "  (dhcp searching / autoip)" : "  (static)");
    con_puts("\nptp    "); con_puts(ptp_role(st));
    con_puts(st & ST_PTP_LOCKED ? ", locked" : ", not locked");
    con_puts("  offset "); put_int((int32_t)sb_get(A67_AES67_CSR_PTP_OFFSET));
    con_puts(" ns  path delay "); put_int((int32_t)sb_get(A67_AES67_CSR_PTP_PATH_DELAY));
    con_puts(" ns  leader "); con_hex(sb_get(A67_AES67_CSR_PTP_LEADER_ID_HI), 8);
    con_hex(sb_get(A67_AES67_CSR_PTP_LEADER_ID_LO), 8);
    con_puts("\n       own priority1 "); con_dec(sb_get(A67_AES67_CSR_PTP_GM_PRIORITY1));
    con_puts(" class "); con_dec(sb_get(A67_AES67_CSR_PTP_GM_CLOCK_CLASS));
    con_puts(" accuracy "); con_hex(sb_get(A67_AES67_CSR_PTP_GM_CLOCK_ACCURACY), 2);
    con_puts(" priority2 "); con_dec(sb_get(A67_AES67_CSR_PTP_GM_PRIORITY2));
    con_puts("  (as read from the FPGA)");
    put_reg("\nstatus ", st);
    con_puts("  rx mute "); con_hex(st >> 20 & 0xFF, 2);
    if (st & ST_RX_OVERFLOW) con_puts("  host rx overflow");
    con_puts("\n");
    aes50aux_status();
}

/* Mute lines of the analog side, as the stock main loop: muted without a
 * running FPGA and while the MUTE switch is held. */

static void mute_poll(void)
{
    int want = !fpga_ok ? 2 : mute_force >= 0 ? mute_force : mute_switch();

    if (want == mute_now) return;
    if (!want) hw_before_unmute();
    mute_set(want);
    mute_now = want;
    con_puts(want ? "audio muted\n" : "audio unmuted\n");
}

/* LEDs: FPGA running, link, address, PTP locked. Changes go to the console. */
static void housekeeping(void)
{
    static uint32_t t, last = ~0u;
    uint32_t st, m;

    if (millis - t < 500) return;
    t = millis;
    mute_poll();
    if (!fpga_ok) { leds(millis & 512 ? 1 : 0); return; }
    st = sb_get(A67_AES67_CSR_STATUS);
    m = 1 | (st & ST_LINK ? 2 : 0) | (ip4_addr_isany_val(*netif_ip4_addr(&ethif)) ? 0 : 4)
          | (st & ST_PTP_LOCKED ? 8 : 0);
    leds(m);
    st &= ST_LINK | ST_PTP_LOCKED | ST_PTP_LEADER | ST_PTP_FOLLOWER;
    if (st != last) {
        last = st;
        con_puts("link "); con_puts(st & ST_LINK ? "up" : "down");
        con_puts(", ptp "); con_puts(ptp_role(st));
        con_puts(st & ST_PTP_LOCKED ? ", locked\n" : ", not locked\n");
    }
}

/* --------------------------------------------------------------- console */
static const char help[] =
    "s                               status\n"
    "i addr                          FPGA register read\n"
    "o addr data                     FPGA register write\n"
    "rt [dst src]                    routing: show / set (src 0 = off, else source + 1)\n"
#ifdef MODEL_S16
    "                                  dst 00..07 D/A, 08..0f aux connector, 10 11 phones, 18..47 AES50 TX, 48..67 AES67 TX\n"
    "                                  src 01..10 A/D, 19..48 AES50 RX, 49..68 AES67 RX\n"
#else
    "                                  dst 00..0f D/A, 10..1f UltraNet, 20..3f AES67 TX, 40..6f AES50 TX\n"
    "                                  src 01..20 A/D, 21..40 AES67 RX, 41..70 AES50 RX\n"
#endif
    "tx slot group first n           TX stream: n channels from TX channel first, 1 ms packets\n"
    "tx slot off\n"
    "rx slot group first n [delay]   RX stream (port 5004) to RX channel first, delay in samples\n"
    "rx slot off\n"
    "st                              streams\n"
    "mem                             RAM: stack and lwIP heap / pool high-water marks\n"
    "ip [addr mask gw]               show / static address\n"
    "dhcp                            back to DHCP\n"
    "ha [in step [48]]               preamps: input and gain step (hex, from 0), 48 = phantom on (* in the list)\n"
    "mute [0|1]                      analog mute lines off / on, without argument: automatic (FPGA, MUTE switch)\n"
#ifndef MODEL_S16
    "cv bits                         converter resets: bit0 A/D, bit1 D/A (1 = released), then their register setup\n"
#endif
    "fpga                            reload and reconfigure the FPGA\n"
    "reset                           reboot (with USB plugged in: bootloader updater)\n";

static char line[80];
static char *tok_p;

static char *next_tok(void)
{
    while (*tok_p == ' ') tok_p++;
    if (!*tok_p) return 0;
    char *t = tok_p;
    while (*tok_p && *tok_p != ' ') tok_p++;
    if (*tok_p) *tok_p++ = 0;
    return t;
}

static int hex(uint32_t *v)
{
    const char *s = next_tok();
    uint32_t r = 0;
    int n = 0;
    if (!s) return 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    for (; *s; s++, n++) {
        char c = *s;
        if (c >= '0' && c <= '9') r = r << 4 | (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') r = r << 4 | (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') r = r << 4 | (uint32_t)(c - 'A' + 10);
        else return 0;
    }
    if (!n || n > 8) return 0;
    *v = r;
    return 1;
}

static int addr(ip4_addr_t *a)
{
    const char *s = next_tok();
    return s && ip4addr_aton(s, a);
}

/* Stack: startup.c painted everything between .bss and the stack pointer,
 * the first word that lost the pattern is the deepest the stack went. */
static void show_mem(void)
{
    extern uint32_t _sdata, _ebss, _estack;
    const uint32_t *p = &_ebss;
    while (p < &_estack && *p == STACK_PAINT) p++;
    con_puts("static  "); con_dec((uint32_t)((char *)&_ebss - (char *)&_sdata));
    con_puts("\nstack   max "); con_dec((uint32_t)((char *)&_estack - (char *)p));
    con_puts(" of "); con_dec((uint32_t)((char *)&_estack - (char *)&_ebss));
    con_puts("\nheap    now "); con_dec(lwip_stats.mem.used);
    con_puts(" max "); con_dec(lwip_stats.mem.max);
    con_puts(" of "); con_dec(lwip_stats.mem.avail);
    con_puts(" failed "); con_dec(lwip_stats.mem.err);
    con_puts("\npbufs   now "); con_dec(lwip_stats.memp[MEMP_PBUF_POOL]->used);
    con_puts(" max "); con_dec(lwip_stats.memp[MEMP_PBUF_POOL]->max);
    con_puts(" of "); con_dec(lwip_stats.memp[MEMP_PBUF_POOL]->avail);
    con_puts(" failed "); con_dec(lwip_stats.memp[MEMP_PBUF_POOL]->err);
    con_puts("\n");
}

static int cmd_stream(int rx)
{
    uint32_t slot, first, n, delay = 96;
    ip4_addr_t g;
    const char *t;

    if (!hex(&slot) || slot >= (rx ? RX_SLOTS : TX_SLOTS) || !(t = next_tok())) return 0;
    if (!strcmp(t, "off")) {
        if (rx) { rx_streams[slot].active = 0; rx_apply(slot); }
        else { tx_streams[slot].active = 0; tx_apply(slot); }
        return 1;
    }
    if (!ip4addr_aton(t, &g) || !hex(&first) || !hex(&n) || !n || n > 8 || first + n > 32) return 0;
    if (rx) {
        struct rx_stream *r = &rx_streams[slot];
        hex(&delay);
        r->group = g.addr; r->port = RTP_PORT; r->active = 1; r->n = (uint8_t)n; r->delay = (uint8_t)delay;
        for (uint32_t i = 0; i < 8; i++) r->ch[i] = (uint8_t)(i < n ? first + i : 0);
        rx_apply(slot);
    } else {
        struct tx_stream *x = &tx_streams[slot];
        x->group = g.addr; x->active = 1; x->n = (uint8_t)n;
        for (uint32_t i = 0; i < 8; i++) x->ch[i] = (uint8_t)(i < n ? first + i : 0);
        tx_apply(slot);
    }
    aes70_core_set_dirty();
    return 1;
}

static void show_streams(void)
{
    char b[48];
    for (uint32_t s = 0; s < TX_SLOTS; s++) {
        const struct tx_stream *x = &tx_streams[s];
        con_puts("tx "); con_dec(s); con_puts(x->active ? "  on   " : "  off  ");
        put_ipaddr(b, x->group); con_puts(b);
        con_puts("  channels");
        for (uint32_t i = 0; i < x->n; i++) { con_putc(' '); con_hex(x->ch[i], 2); }
        con_puts("\n");
    }
    for (uint32_t s = 0; s < RX_SLOTS; s++) {
        const struct rx_stream *r = &rx_streams[s];
        if (!r->group) continue;
        con_puts("rx "); con_dec(s); con_puts(r->active ? "  on   " : "  off  ");
        put_ipaddr(b, r->group); con_puts(b); con_putc(':'); con_dec(r->port);
        con_puts("  channels");
        for (uint32_t i = 0; i < r->n; i++) { con_putc(' '); con_hex(r->ch[i], 2); }
        con_puts("  delay "); con_dec(r->delay);
        con_puts("\n");
    }
}

static void execute(void)
{
    uint32_t a, d;
    ip4_addr_t ip, mask, gw;
    char *c;

    tok_p = line;
    c = next_tok();
    if (!c) return;
    if (!strcmp(c, "s")) status();
    else if (!strcmp(c, "i") && hex(&a)) {
        if (sb_read(a, &d)) con_puts("no answer\n"); else { con_hex(d, 8); con_puts("\n"); }
    }
    else if (!strcmp(c, "o") && hex(&a) && hex(&d)) { if (sb_write(a, d)) con_puts("no answer\n"); }
    else if (!strcmp(c, "rt")) {
        if (hex(&a) && hex(&d)) {
            if (routing_set(a, d)) con_puts("not in the matrix of this bitstream\n"); else aes70_core_set_dirty();
        }
        else for (a = 0; a < lines_out * 8u; a++) {
            if (!(a & 15)) { con_hex(a, 2); con_putc(':'); }
            con_putc(' '); con_hex(routing[a], 2);
            if ((a & 15) == 15 || a == lines_out * 8u - 1) con_puts("\n");
        }
    }
    else if (!strcmp(c, "tx") && cmd_stream(0)) { }
    else if (!strcmp(c, "rx") && cmd_stream(1)) { }
    else if (!strcmp(c, "st")) show_streams();
    else if (!strcmp(c, "mem")) show_mem();
    else if (!strcmp(c, "ip")) {
        if (addr(&ip) && addr(&mask) && addr(&gw)) {
            dhcp_release_and_stop(&ethif);
            netif_set_addr(&ethif, &ip, &mask, &gw);
        } else net_status(&ethif);
    }
    else if (!strcmp(c, "dhcp")) dhcp_start(&ethif);
    else if (!strcmp(c, "mute")) {
        mute_force = hex(&d) && d < 2 ? (int)d : -1;
        mute_poll();
        con_puts(mute_now ? "muted" : "not muted");
        con_puts(mute_force >= 0 ? " (forced)\n" : mute_switch() ? " (automatic, MUTE switch active)\n" : " (automatic)\n");
    }
    else if (!strcmp(c, "ha")) {
        if (hex(&a) && hex(&d) && a < INPUTS && d < PREAMP_GAIN_STEPS) {
            const char *t = next_tok();
            preamp[a] = (uint8_t)(d | (t && !strcmp(t, "48") ? PREAMP_PHANTOM : 0));
            preamp_apply(preamp);
            aes70_core_set_dirty();
        }
        for (a = 0; a < INPUTS; a++) {
            if (!(a & 15)) { con_hex(a, 2); con_putc(':'); }
            con_putc(' '); con_hex(preamp[a] & 0x7F, 2); con_putc(preamp[a] & PREAMP_PHANTOM ? '*' : ' ');
            if ((a & 15) == 15) con_puts("\n");
        }
    }
#ifndef MODEL_S16
    else if (!strcmp(c, "cv") && hex(&d)) {
        /* a reset clears the converter registers (back to their pin-strapped
         * mode, not TDM): always repeat the setup, as after power-on */
        sb_write(OA_CORE_CONFIG, d & 3);
        delay_ms(250);
        converters_init();
    }
#endif
    else if (!strcmp(c, "fpga")) {
        fpga_bringup();
        ethif_fpga_restarted();
    }
    else if (!strcmp(c, "reset")) system_reset();
    else con_puts(help);
}

static void console_poll(void)
{
    static uint32_t n;
    int ch = con_getc_nb();

    if (ch < 0) return;
    if (ch == '\r' || ch == '\n') {
        con_puts("\n");
        line[n] = 0;
        n = 0;
        execute();
        con_puts("> ");
    } else if (ch == 8 || ch == 127) {
        if (n) { n--; con_puts("\b \b"); }
    } else if (ch >= ' ' && n < sizeof line - 1) {
        line[n++] = (char)ch;
        con_putc((char)ch);
    }
}

/* ------------------------------------------------------------------ main */
static void make_mac(void)
{
    /* locally administered address from the 96-bit unique ID (FNV-1a) */
    const uint8_t *uid = (const uint8_t *)0x1FFFF7E8u;
    uint32_t h = 2166136261u;
    for (int i = 0; i < 12; i++) h = (h ^ uid[i]) * 16777619u;
    mac[0] = 0x02; mac[1] = 0x67;
    mac[2] = (uint8_t)(h >> 24); mac[3] = (uint8_t)(h >> 16); mac[4] = (uint8_t)(h >> 8); mac[5] = (uint8_t)h;
    port_rand_seed(h);
}

int main(void)
{
    ip4_addr_t ptp;

    board_init();
    systick_init();
    usb_init();
    make_mac();
    dev_defaults();
    con_puts("\nopenstagebox: "); con_puts(dev_model); con_puts(" housekeeping for OpenAudioFPGA\n");
    hw_start();

    fpga_bringup();
    ethif_start(mac);
    netif_set_status_callback(&ethif, net_status);
    sap_init();
    aes70_net_start();

    /* PTP runs in the FPGA; the membership is for switches with IGMP snooping */
    IP4_ADDR(&ptp, 224, 0, 1, 129);
    igmp_joingroup_netif(&ethif, &ptp);

    con_puts("> ");
    for (;;) {
        if (fpga_ok) ethif_poll();
        sap_poll();
        aes70_net_poll();
        console_poll();
        housekeeping();
        aes50aux_poll();
        hw_poll();
    }
}
