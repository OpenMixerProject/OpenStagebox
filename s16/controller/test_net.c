#include "net.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Standalone host test: cc -std=c11 test_net.c net.c. Expected bytes and
 * checksums are computed here from the RFCs, not taken from net.c. */

enum { MAXF = 64 };
static uint8_t frames[MAXF][NET_MAX_FRAME];
static unsigned lens[MAXF], count;

bool net_send(const uint8_t *frame, unsigned len)
{
    assert(len >= 14 && len <= NET_MAX_FRAME && count < MAXF);
    memcpy(frames[count], frame, len);
    lens[count++] = len;
    return true;
}

/* Application hook: records the request and replies with it reversed. */
static struct {
    uint8_t mac[6], data[64];
    uint32_t ip;
    unsigned port, len, calls;
} app;

unsigned net_app_udp(const uint8_t src_mac[6], uint32_t src_ip, uint16_t src_port,
                     const uint8_t *payload, unsigned len, uint8_t *reply, unsigned cap)
{
    assert(cap == NET_MAX_FRAME - 42 && len <= sizeof app.data);
    memcpy(app.mac, src_mac, 6);
    app.ip = src_ip;
    app.port = src_port;
    memcpy(app.data, payload, len);
    app.len = len;
    app.calls++;
    for (unsigned i = 0; i < len; i++) reply[i] = payload[len - 1 - i];
    return len;
}

static const uint8_t MAC[6] = {0x02, 0x53, 0x31, 0x36, 0x00, 0x01};
static const uint8_t SRV_MAC[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
static const uint8_t PEER_MAC[6] = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01};
#define IP4(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (d))
static const uint32_t MY_IP = IP4(192, 168, 1, 50), SRV_IP = IP4(192, 168, 1, 1);
static const uint32_t PEER_IP = IP4(192, 168, 1, 10);

static unsigned g16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }
static uint32_t g32(const uint8_t *p) { return (uint32_t)g16(p) << 16 | g16(p + 2); }
static void s16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void s32(uint8_t *p, uint32_t v) { s16(p, v >> 16); s16(p + 2, v & 0xffff); }

/* RFC 1071 sum; returns the folded sum (0xffff for valid data incl. checksum). */
static unsigned sum(const uint8_t *p, unsigned n, unsigned long acc)
{
    for (unsigned i = 0; i + 1 < n; i += 2) acc += (unsigned long)p[i] << 8 | p[i + 1];
    if (n & 1) acc += (unsigned long)p[n - 1] << 8;
    while (acc > 0xffff) acc = (acc & 0xffff) + (acc >> 16);
    return (unsigned)acc;
}

static void check_ip(const uint8_t *f, unsigned len, unsigned proto)
{
    unsigned hl = (f[14] & 15) * 4u;
    assert(g16(f + 12) == 0x0800 && f[14] >> 4 == 4);
    assert(g16(f + 16) == len - 14 && f[23] == proto);
    assert(sum(f + 14, hl, 0) == 0xffff);
}

static void check_udp(const uint8_t *f, unsigned len)
{
    const uint8_t *u = f + 34;
    unsigned ul = len - 34;
    check_ip(f, len, 17);
    assert(g16(u + 4) == ul);
    unsigned long ph = g16(f + 26) + g16(f + 28) + g16(f + 30) + g16(f + 32) + 17 + ul;
    assert(g16(u + 6) == 0 || sum(u, ul, ph) == 0xffff);
}

/* DHCP option lookup in a frame built with a 20-byte IP header. */
static const uint8_t *dhcp_opt(const uint8_t *f, unsigned len, unsigned code)
{
    for (unsigned i = 42 + 240; i + 1 < len && f[i] != 255;) {
        if (!f[i]) { i++; continue; }
        if (f[i] == code) return f + i;
        i += 2 + f[i + 1];
    }
    return NULL;
}

static unsigned ipv4(uint8_t *f, const uint8_t *dmac, const uint8_t *smac, uint32_t src,
                     uint32_t dst, unsigned proto, unsigned ttl, unsigned plen)
{
    memcpy(f, dmac, 6); memcpy(f + 6, smac, 6); s16(f + 12, 0x0800);
    uint8_t *h = f + 14;
    memset(h, 0, 20);
    h[0] = 0x45; s16(h + 2, 20 + plen); h[8] = (uint8_t)ttl; h[9] = (uint8_t)proto;
    s32(h + 12, src); s32(h + 16, dst);
    s16(h + 10, ~sum(h, 20, 0) & 0xffff);
    return 34 + plen;
}

/* Server reply: 53=type, 54=server, 51=lease, 1=mask. UDP checksum 0. */
static unsigned dhcp_reply(uint8_t *f, uint32_t xid, unsigned type, uint32_t yiaddr)
{
    uint8_t *b = f + 42;
    memset(f, 0, NET_MAX_FRAME);
    b[0] = 2; b[1] = 1; b[2] = 6;
    s32(b + 4, xid); s32(b + 16, yiaddr); s32(b + 20, SRV_IP);
    memcpy(b + 28, MAC, 6);
    s32(b + 236, 0x63825363);
    uint8_t *o = b + 240;
    *o++ = 53; *o++ = 1; *o++ = (uint8_t)type;
    *o++ = 54; *o++ = 4; s32(o, SRV_IP); o += 4;
    *o++ = 51; *o++ = 4; s32(o, 3600); o += 4;
    *o++ = 1; *o++ = 4; s32(o, 0xffffff00); o += 4;
    *o++ = 255;
    unsigned blen = (unsigned)(o - b);
    uint8_t *u = f + 34;
    s16(u, 67); s16(u + 2, 68); s16(u + 4, 8 + blen);
    return ipv4(f, MAC, SRV_MAC, SRV_IP, yiaddr, 17, 64, 8 + blen);
}

static void deliver(const uint8_t *f, unsigned len, uint32_t now)
{
    unsigned need = net_rx_need(f, len);
    assert(need == (len < NET_MAX_FRAME ? len : NET_MAX_FRAME));
    net_rx(f, need, now);
}

static void check_discover(const uint8_t *f, unsigned len, uint32_t *xid)
{
    static const uint8_t bc[6] = {255, 255, 255, 255, 255, 255};
    const uint8_t *o;
    assert(!memcmp(f, bc, 6) && !memcmp(f + 6, MAC, 6));
    check_udp(f, len);
    assert(g32(f + 26) == 0 && g32(f + 30) == 0xffffffff);
    assert(g16(f + 34) == 68 && g16(f + 36) == 67);
    assert(f[42] == 1 && f[43] == 1 && f[44] == 6 && !memcmp(f + 42 + 28, MAC, 6));
    assert(g32(f + 42 + 236) == 0x63825363);
    assert((o = dhcp_opt(f, len, 53)) && o[1] == 1 && o[2] == 1);
    assert((o = dhcp_opt(f, len, 61)) && o[1] == 7 && o[2] == 1 && !memcmp(o + 3, MAC, 6));
    assert((o = dhcp_opt(f, len, 12)) && o[1] == 8 && !memcmp(o + 2, "S16-test", 8));
    assert((o = dhcp_opt(f, len, 55)) && o[1] == 5 && !memcmp(o + 2, "\x01\x03\x06\x33\x36", 5));
    *xid = g32(f + 46);
}

static struct net_config cfg = {
    .mac = {0x02, 0x53, 0x31, 0x36, 0x00, 0x01},
    .name = "S16-test",
    .groups = {IP4(239, 1, 2, 3)},
    .tx = {{IP4(239, 69, 1, 1), 5004, 8, 1}},
    .ptp_gm = {0x00, 0x1d, 0xc1, 0xff, 0xfe, 0x12, 0x34, 0x56},
    .ptp_domain = 0,
};

static bool is_igmp_report(unsigned i, uint32_t group)
{
    const uint8_t *f = frames[i];
    if (g16(f + 12) != 0x0800 || f[23] != 2) return false;
    uint8_t mac[6] = {1, 0, 0x5e, (group >> 16) & 0x7f, (group >> 8) & 255, group & 255};
    assert(lens[i] == 14 + 24 + 8);
    check_ip(f, lens[i], 2);
    assert((f[14] & 15) == 6 && f[22] == 1);                    /* 24-byte header, TTL 1 */
    assert(!memcmp(f + 34, "\x94\x04\x00\x00", 4));             /* Router Alert */
    assert(!memcmp(f, mac, 6) && g32(f + 30) == group && g32(f + 26) == net_ip());
    assert(f[38] == 0x16 && sum(f + 38, 8, 0) == 0xffff && g32(f + 42) == group);
    return true;
}

static bool is_sap(unsigned i)
{
    const uint8_t *f = frames[i];
    return g16(f + 12) == 0x0800 && f[23] == 17 && g16(f + 36) == 9875;
}

static void check_sap(unsigned i, uint32_t ip)
{
    static const uint8_t mac[6] = {1, 0, 0x5e, 0x7f, 0xff, 0xff};
    const uint8_t *f = frames[i];
    char sdp[NET_MAX_FRAME + 1], o[64];
    unsigned len = lens[i];
    check_udp(f, len);
    assert(!memcmp(f, mac, 6) && f[22] == 15 && g32(f + 30) == 0xefffffff);
    assert(g16(f + 34) == 9875 && g32(f + 26) == ip);
    assert(f[42] == 0x20 && f[43] == 0 && g16(f + 44) != 0 && g32(f + 46) == ip);
    assert(!memcmp(f + 50, "application/sdp", 16));
    memcpy(sdp, f + 66, len - 66);
    sdp[len - 66] = 0;
    snprintf(o, sizeof o, " IN IP4 %u.%u.%u.%u\r\ns=S16-test 1-8\r\n",
             (unsigned)(ip >> 24), (unsigned)(ip >> 16 & 255), (unsigned)(ip >> 8 & 255),
             (unsigned)(ip & 255));
    assert(!strncmp(sdp, "v=0\r\no=- ", 9));
    const char *p = strstr(sdp, o);
    assert(p);
    static const char rest[] =
        "c=IN IP4 239.69.1.1/32\r\n"
        "t=0 0\r\n"
        "a=clock-domain:PTPv2 0\r\n"
        "m=audio 5004 RTP/AVP 96\r\n"
        "a=rtpmap:96 L24/48000/8\r\n"
        "a=ptime:1\r\n"
        "a=ts-refclk:ptp=IEEE1588-2008:00-1D-C1-FF-FE-12-34-56:0\r\n"
        "a=mediaclk:direct=0\r\n"
        "a=recvonly\r\n";
    assert(!strcmp(p + strlen(o), rest));
    /* o= line: "<sessid> <version>" are decimal numbers */
    for (const char *c = sdp + 9; c < p; c++) assert((*c >= '0' && *c <= '9') || *c == ' ');
}

static uint8_t rx[NET_MAX_FRAME];

static void test_dhcp_and_services(void)
{
    uint32_t xid, xid2, t = 1000;
    const uint8_t *o;
    net_init(&cfg, 0x1234);
    count = 0;
    net_poll(t, false);
    assert(count == 0 && net_ip() == 0 && net_ip_source() == NET_IP_NONE);
    net_poll(t, true);
    assert(count == 1);
    check_discover(frames[0], lens[0], &xid);
    net_poll(t + 1999, true);
    assert(count == 1);
    net_poll(t + 2000, true);                          /* first retransmit after 2 s */
    assert(count == 2);
    check_discover(frames[1], lens[1], &xid2);
    assert(xid2 == xid);

    count = 0;
    deliver(rx, dhcp_reply(rx, xid ^ 1, 2, MY_IP), t + 2100);   /* wrong xid */
    assert(count == 0);
    deliver(rx, dhcp_reply(rx, xid, 2, MY_IP), t + 2100);       /* OFFER */
    assert(count == 1 && net_ip() == 0);
    const uint8_t *f = frames[0];
    check_udp(f, lens[0]);
    assert(g32(f + 26) == 0 && g32(f + 30) == 0xffffffff && g32(f + 46) == xid);
    assert((o = dhcp_opt(f, lens[0], 53)) && o[2] == 3);
    assert((o = dhcp_opt(f, lens[0], 50)) && o[1] == 4 && g32(o + 2) == MY_IP);
    assert((o = dhcp_opt(f, lens[0], 54)) && o[1] == 4 && g32(o + 2) == SRV_IP);
    assert(dhcp_opt(f, lens[0], 12) && dhcp_opt(f, lens[0], 61));

    count = 0;
    t += 2200;
    deliver(rx, dhcp_reply(rx, xid, 5, MY_IP), t);              /* ACK */
    assert(net_ip() == MY_IP && net_ip_source() == NET_IP_DHCP);
    net_poll(t, true);
    assert(count == 2 && is_igmp_report(0, IP4(239, 1, 2, 3)) && is_sap(1));
    check_sap(1, MY_IP);
    net_poll(t + 999, true);
    assert(count == 2);
    net_poll(t + 1000, true);                                   /* repeated report */
    assert(count == 3 && is_igmp_report(2, IP4(239, 1, 2, 3)));

    /* ARP request for our address -> reply, byte-exact. */
    count = 0;
    static const uint8_t req[42] = {
        255, 255, 255, 255, 255, 255, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01, 0x08, 0x06,
        0, 1, 8, 0, 6, 4, 0, 1, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01, 192, 168, 1, 10,
        0, 0, 0, 0, 0, 0, 192, 168, 1, 50};
    static const uint8_t rep[42] = {
        0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01, 0x02, 0x53, 0x31, 0x36, 0x00, 0x01, 0x08, 0x06,
        0, 1, 8, 0, 6, 4, 0, 2, 0x02, 0x53, 0x31, 0x36, 0x00, 0x01, 192, 168, 1, 50,
        0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01, 192, 168, 1, 10};
    deliver(req, 42, t + 1100);
    assert(count == 1 && lens[0] == 42 && !memcmp(frames[0], rep, 42));
    uint8_t other[42];
    memcpy(other, req, 42);
    other[41] = 51;                                             /* not for us */
    deliver(other, 42, t + 1100);
    assert(count == 1);

    /* ICMP echo request with an odd-length payload. */
    count = 0;
    unsigned plen = 8 + 37;
    uint8_t *ic = rx + 34;
    memset(rx, 0, sizeof rx);
    ic[0] = 8; s16(ic + 4, 0x4242); s16(ic + 6, 7);
    for (unsigned i = 8; i < plen; i++) ic[i] = (uint8_t)('a' + i);
    s16(ic + 2, ~sum(ic, plen, 0) & 0xffff);
    unsigned len = ipv4(rx, MAC, PEER_MAC, PEER_IP, MY_IP, 1, 64, plen);
    deliver(rx, len, t + 1200);
    assert(count == 1 && lens[0] == len);
    f = frames[0];
    check_ip(f, len, 1);
    assert(!memcmp(f, PEER_MAC, 6) && !memcmp(f + 6, MAC, 6));
    assert(g32(f + 26) == MY_IP && g32(f + 30) == PEER_IP);
    assert(f[34] == 0 && f[35] == 0 && sum(f + 34, plen, 0) == 0xffff);
    assert(!memcmp(f + 38, ic + 4, plen - 4));                  /* id, seq, payload */
    s32(rx + 30, MY_IP + 1);                                     /* other host: ignored */
    s16(rx + 24, 0); s16(rx + 24, ~sum(rx + 14, 20, 0) & 0xffff);
    assert(net_rx_need(rx, len) == 0);

    /* IGMPv2 general query (max resp 1 s) -> one report within 1 s. */
    count = 0;
    uint8_t *q = rx + 38;
    memset(rx, 0, sizeof rx);
    static const uint8_t allhosts[6] = {1, 0, 0x5e, 0, 0, 1};
    memcpy(rx, allhosts, 6); memcpy(rx + 6, SRV_MAC, 6); s16(rx + 12, 0x0800);
    rx[14] = 0x46; s16(rx + 16, 32); rx[22] = 1; rx[23] = 2;
    s32(rx + 26, SRV_IP); s32(rx + 30, IP4(224, 0, 0, 1)); s32(rx + 34, 0x94040000);
    s16(rx + 24, ~sum(rx + 14, 24, 0) & 0xffff);
    q[0] = 0x11; q[1] = 10;
    s16(q + 2, ~sum(q, 8, 0) & 0xffff);
    deliver(rx, 46, t + 2000);
    for (uint32_t ms = 0; ms <= 1000; ms += 10) net_poll(t + 2000 + ms, true);
    assert(count == 1 && is_igmp_report(0, IP4(239, 1, 2, 3)));

    /* PTP event message (UDP 319) and a foreign unicast MAC: not wanted. */
    memset(rx, 0, sizeof rx);
    static const uint8_t ptpmac[6] = {1, 0, 0x5e, 0, 1, 0x81};
    s16(rx + 34, 319); s16(rx + 36, 319); s16(rx + 38, 8 + 44);
    len = ipv4(rx, ptpmac, SRV_MAC, SRV_IP, IP4(224, 0, 1, 129), 17, 1, 8 + 44);
    assert(net_rx_need(rx, len) == 0);
    len = dhcp_reply(rx, xid, 5, MY_IP);
    assert(net_rx_need(rx, len) == len);
    memcpy(rx, PEER_MAC, 6);
    assert(net_rx_need(rx, len) == 0);

    /* Periodic SAP every 30 s. */
    count = 0;
    net_poll(t + 29999, true);
    assert(count == 0);
    net_poll(t + 30000, true);
    assert(count == 1 && is_sap(0));
    check_sap(0, MY_IP);

    /* Config change: immediate report and SAP with a new message id hash. */
    unsigned old_hash = g16(frames[0] + 44);
    count = 0;
    net_config_changed();
    net_poll(t + 30010, true);
    assert(count == 2 && is_igmp_report(0, IP4(239, 1, 2, 3)) && is_sap(1));
    assert(g16(frames[1] + 44) != old_hash);

    /* Renewal at T1 (1800 s): REQUEST with ciaddr, without options 50. */
    count = 0;
    net_poll(t + 1799999, true);
    for (unsigned i = 0; i < count; i++) assert(g16(frames[i] + 36) != 67);
    count = 0;
    net_poll(t + 1800000, true);
    assert(count == 1);
    f = frames[0];
    check_udp(f, lens[0]);
    assert((o = dhcp_opt(f, lens[0], 53)) && o[2] == 3 && !dhcp_opt(f, lens[0], 50));
    assert(g32(f + 42 + 12) == MY_IP && g32(f + 26) == MY_IP && g32(f + 46) == xid);
    deliver(rx, dhcp_reply(rx, xid, 5, MY_IP), t + 1800100);
    assert(net_ip() == MY_IP && net_ip_source() == NET_IP_DHCP);

    /* Link down drops the address. */
    net_poll(t + 1800200, false);
    assert(net_ip() == 0 && net_ip_source() == NET_IP_NONE);
}

static bool is_arp(unsigned i, uint32_t *spa, uint32_t *tpa)
{
    static const uint8_t bc[6] = {255, 255, 255, 255, 255, 255};
    const uint8_t *f = frames[i];
    if (g16(f + 12) != 0x0806) return false;
    assert(lens[i] == 42 && !memcmp(f, bc, 6) && !memcmp(f + 6, MAC, 6));
    assert(!memcmp(f + 14, "\x00\x01\x08\x00\x06\x04\x00\x01", 8) && !memcmp(f + 22, MAC, 6));
    assert(!memcmp(f + 32, "\0\0\0\0\0\0", 6));
    *spa = g32(f + 28);
    *tpa = g32(f + 38);
    return true;
}

static bool linklocal(uint32_t a)
{
    return a >= IP4(169, 254, 1, 0) && a <= IP4(169, 254, 254, 255);
}

static void test_linklocal(void)
{
    const uint32_t t0 = 0xfffff000u;                /* exercise clock wrap */
    uint32_t t = t0, xid, spa, tpa, cand1 = 0, cand2 = 0, last = 0;
    unsigned probes = 0, announces = 0, discovers = 0;

    net_init(&cfg, 0xdeadbeef);
    count = 0;
    net_poll(t, true);
    check_discover(frames[0], lens[0], &xid);
    for (;;) {                                      /* first probe */
        count = 0;
        net_poll(t += 10, true);
        if (count && is_arp(0, &spa, &tpa)) break;
        assert(t - t0 < 12000);
    }
    assert(t - t0 >= 10000 && spa == 0 && linklocal(tpa));
    cand1 = tpa;

    /* Another host already uses the candidate: ARP reply claiming it. */
    uint8_t c[42] = {0x02, 0x53, 0x31, 0x36, 0x00, 0x01, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x02,
                     8, 6, 0, 1, 8, 0, 6, 4, 0, 2, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x02};
    s32(c + 28, cand1);
    memcpy(c + 32, MAC, 6);
    deliver(c, 42, t);
    for (count = 0; !net_ip(); t += 10) {
        net_poll(t, true);
        for (unsigned i = 0; i < count; i++) {
            if (!is_arp(i, &spa, &tpa)) {           /* DISCOVER, or IGMP/SAP once bound */
                if (!net_ip()) check_discover(frames[i], lens[i], &xid);
                continue;
            }
            if (!cand2) { cand2 = tpa; assert(cand2 != cand1 && linklocal(cand2)); }
            assert(tpa == cand2);
            if (spa) {                              /* first announcement binds */
                assert(spa == cand2 && probes == 3 && t - last >= 2000);
                announces++;
                continue;
            }
            if (probes) assert(t - last >= 1000 && t - last <= 2010);
            last = t;
            probes++;
        }
        count = 0;
        assert(t - t0 < 30000);
    }
    assert(probes == 3 && announces == 1);
    assert(net_ip() == cand2 && net_ip_source() == NET_IP_LINKLOCAL);
    announces = 0;

    /* Second announcement, IGMP/SAP and background DISCOVERs every 30 s. */
    for (count = 0; t - t0 < 75000; t += 10) {
        net_poll(t, true);
        for (unsigned i = 0; i < count; i++) {
            if (is_arp(i, &spa, &tpa)) { assert(spa == cand2 && tpa == cand2); announces++; }
            else if (g16(frames[i] + 36) == 67) {
                check_discover(frames[i], lens[i], &xid); discovers++;
            }
        }
        count = 0;
    }
    assert(announces == 1 && discovers >= 2);   /* first announce came with binding */

    /* Bound: a conflicting ARP from another host -> gratuitous ARP. */
    count = 0;
    s32(c + 28, cand2);
    deliver(c, 42, t);
    assert(count == 1 && is_arp(0, &spa, &tpa) && spa == cand2 && tpa == cand2);

    /* A DHCP lease arriving later replaces the link-local address. */
    for (count = 0;; t += 10) {
        net_poll(t, true);
        if (count && g16(frames[count - 1] + 36) == 67) break;
        count = 0;
    }
    check_discover(frames[count - 1], lens[count - 1], &xid);
    deliver(rx, dhcp_reply(rx, xid, 2, MY_IP), t);
    deliver(rx, dhcp_reply(rx, xid, 5, MY_IP), t + 10);
    assert(net_ip() == MY_IP && net_ip_source() == NET_IP_DHCP);
    count = 0;
    net_poll(t + 20, true);
    assert(count == 2 && is_igmp_report(0, IP4(239, 1, 2, 3)) && is_sap(1));
    check_sap(1, MY_IP);
}

#define MDNS IP4(224, 0, 0, 251)

static unsigned udp_frame(uint8_t *f, const uint8_t *dmac, uint32_t src, uint32_t dst,
                          unsigned sport, unsigned dport, const void *data, unsigned n)
{
    uint8_t *u = f + 34;
    memset(f, 0, NET_MAX_FRAME);
    s16(u, sport); s16(u + 2, dport); s16(u + 4, 8 + n);
    memcpy(u + 8, data, n);
    unsigned long ph = (src >> 16) + (src & 0xffff) + (dst >> 16) + (dst & 0xffff) + 17 + 8 + n;
    unsigned c = ~sum(u, 8 + n, ph) & 0xffff;
    s16(u + 6, c ? c : 0xffff);
    return ipv4(f, dmac, PEER_MAC, src, dst, 17, 255, 8 + n);
}

/* Dotted, lower-cased name at m[i] (follows compression); returns the end. */
static unsigned tname(const uint8_t *m, unsigned i, char *out)
{
    unsigned end = 0;
    char *o = out;
    for (;;) {
        unsigned c = m[i];
        if (c >= 0xc0) {
            if (!end) end = i + 2;
            i = (c & 63) << 8 | m[i + 1];
            continue;
        }
        i++;
        if (!c) break;
        if (o != out) *o++ = '.';
        for (unsigned j = 0; j < c; j++) {
            char ch = (char)m[i + j];
            *o++ = ch >= 'A' && ch <= 'Z' ? ch + 32 : ch;
        }
        i += c;
    }
    *o = 0;
    return end ? end : i;
}

struct mdns { unsigned an, ar; bool ptr, meta, srv, txt, a; };

static void parse_mdns(unsigned i, struct mdns *r)
{
    static const uint8_t mac[6] = {1, 0, 0x5e, 0, 0, 0xfb};
    const uint8_t *f = frames[i], *m = f + 42;
    unsigned n = lens[i] - 42, pos = 12;
    char name[256], target[256];
    check_udp(f, lens[i]);
    assert(g16(f + 34 + 6) != 0);
    assert(!memcmp(f, mac, 6) && f[22] == 255 && g32(f + 26) == MY_IP && g32(f + 30) == MDNS);
    assert(g16(f + 34) == 5353 && g16(f + 36) == 5353);
    assert(g16(m) == 0 && (m[2] & 0x84) == 0x84 && g16(m + 4) == 0 && g16(m + 8) == 0);
    memset(r, 0, sizeof *r);
    r->an = g16(m + 6);
    r->ar = g16(m + 10);
    for (unsigned k = 0; k < r->an + r->ar; k++) {
        pos = tname(m, pos, name);
        unsigned type = g16(m + pos), cls = g16(m + pos + 2), rdl = g16(m + pos + 8);
        const uint8_t *d = m + pos + 10;
        assert((cls & 0x7fff) == 1 && g32(m + pos + 4) > 0);
        pos += 10 + rdl;
        assert(pos <= n);
        if (type == 12 && !strcmp(name, "_oca._udp.local")) {
            tname(m, (unsigned)(d - m), target);
            assert(!strcmp(target, "s16-test._oca._udp.local") && k < r->an);
            r->ptr = true;
        } else if (type == 12 && !strcmp(name, "_services._dns-sd._udp.local")) {
            tname(m, (unsigned)(d - m), target);
            assert(!strcmp(target, "_oca._udp.local"));
            r->meta = true;
        } else if (type == 33 && !strcmp(name, "s16-test._oca._udp.local")) {
            tname(m, (unsigned)(d + 6 - m), target);
            assert(g16(d + 4) == 50001 && cls == 0x8001 && !strcmp(target, "s16-test.local"));
            r->srv = true;
        } else if (type == 16 && !strcmp(name, "s16-test._oca._udp.local")) {
            /* RFC 6763 TXT: <len>"txtvers=1" <len>"protovers=3" */
            assert(rdl == 1 + 9 + 1 + 11 && d[0] == 9 && !memcmp(d + 1, "txtvers=1", 9));
            assert(d[10] == 11 && !memcmp(d + 11, "protovers=3", 11));
            r->txt = true;
        } else if (type == 1 && !strcmp(name, "s16-test.local")) {
            assert(rdl == 4 && g32(d) == MY_IP && cls == 0x8001);
            r->a = true;
        } else {
            assert(!"unexpected mDNS record");
        }
    }
    assert(pos == n);
}

static void test_app_mdns(void)
{
    uint32_t xid, t = 5000;
    struct mdns r;
    static const uint8_t mdns_mac[6] = {1, 0, 0x5e, 0, 0, 0xfb};
    static const uint8_t req[10] = {0x3b, 0, 1, 0, 0, 0, 10, 4, 0, 1};

    cfg.app_port = 50001;
    net_init(&cfg, 99);
    assert(!net_app_send(PEER_MAC, PEER_IP, 40000, req, sizeof req));
    count = 0;
    net_poll(t, true);
    check_discover(frames[0], lens[0], &xid);
    deliver(rx, dhcp_reply(rx, xid, 2, MY_IP), t);
    deliver(rx, dhcp_reply(rx, xid, 5, MY_IP), t);
    assert(net_ip() == MY_IP);

    /* Binding: IGMP joins incl. 224.0.0.251 and one mDNS announcement. */
    unsigned joined = 0, announced = 0;
    count = 0;
    net_poll(t, true);
    for (unsigned i = 0; i < count; i++) {
        if (frames[i][23] == 2 && is_igmp_report(i, g32(frames[i] + 30)))
            joined |= g32(frames[i] + 30) == MDNS ? 2 : 1;
        else if (g16(frames[i] + 36) == 5353) {
            parse_mdns(i, &r);
            assert(r.an == 4 && r.ar == 0 && r.ptr && r.srv && r.txt && r.a);
            announced++;
        }
    }
    assert(joined == 3 && announced == 1);
    count = 0;
    net_poll(t + 1000, true);                       /* repeated once */
    for (unsigned i = 0; i < count; i++) announced += g16(frames[i] + 36) == 5353;
    assert(announced == 2);

    /* OCP.1 request (padded to the 60-byte minimum frame) -> reply. */
    unsigned len = udp_frame(rx, MAC, PEER_IP, MY_IP, 40000, 50001, req, sizeof req);
    assert(len < 60);
    count = app.calls = 0;
    deliver(rx, 60, t + 1100);
    assert(app.calls == 1 && !memcmp(app.mac, PEER_MAC, 6) && app.ip == PEER_IP);
    assert(app.port == 40000 && app.len == sizeof req && !memcmp(app.data, req, sizeof req));
    assert(count == 1 && lens[0] == len);
    const uint8_t *f = frames[0];
    check_udp(f, len);
    assert(g16(f + 40) != 0);
    assert(!memcmp(f, PEER_MAC, 6) && !memcmp(f + 6, MAC, 6));
    assert(g32(f + 26) == MY_IP && g32(f + 30) == PEER_IP);
    assert(g16(f + 34) == 50001 && g16(f + 36) == 40000);
    for (unsigned i = 0; i < sizeof req; i++) assert(f[42 + i] == req[sizeof req - 1 - i]);

    rx[40] ^= 0x10;                                 /* bad UDP checksum: dropped */
    count = app.calls = 0;
    deliver(rx, 60, t + 1200);
    assert(app.calls == 0 && count == 0);
    s16(rx + 40, 0);                                /* no checksum: accepted */
    deliver(rx, 60, t + 1200);
    assert(app.calls == 1 && count == 1);
    s16(rx + 36, 50002);                            /* other port: not wanted */
    assert(net_rx_need(rx, 60) == 0);

    count = 0;
    assert(net_app_send(PEER_MAC, PEER_IP, 40000, req, sizeof req));
    assert(count == 1 && lens[0] == len);
    f = frames[0];
    check_udp(f, len);
    assert(!memcmp(f, PEER_MAC, 6) && g32(f + 30) == PEER_IP);
    assert(g16(f + 34) == 50001 && g16(f + 36) == 40000 && !memcmp(f + 42, req, sizeof req));

    /* mDNS: PTR _oca._udp.local (mixed case, QU bit) and a compressed
     * PTR _services._dns-sd._udp.local pointing at "_udp.local" of Q1. */
    static const uint8_t q1[] = {
        0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0,
        4, '_', 'O', 'C', 'A', 4, '_', 'u', 'd', 'p', 5, 'L', 'o', 'c', 'a', 'l', 0, 0, 12, 0x80, 1,
        9, '_', 's', 'e', 'r', 'v', 'i', 'c', 'e', 's', 7, '_', 'd', 'n', 's', '-', 's', 'd',
        0xc0, 17, 0, 12, 0, 1};
    count = 0;
    deliver(rx, udp_frame(rx, mdns_mac, PEER_IP, MDNS, 5353, 5353, q1, sizeof q1), t + 1300);
    assert(count == 1);
    parse_mdns(0, &r);
    assert(r.an == 2 && r.ptr && r.meta && r.ar == 3 && r.srv && r.txt && r.a);

    static const uint8_t q2[] = {        /* A s16-TEST.local */
        0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,
        8, 's', '1', '6', '-', 'T', 'E', 'S', 'T', 5, 'l', 'o', 'c', 'a', 'l', 0, 0, 1, 0, 1};
    count = 0;
    deliver(rx, udp_frame(rx, mdns_mac, PEER_IP, MDNS, 5353, 5353, q2, sizeof q2), t + 1400);
    assert(count == 1);
    parse_mdns(0, &r);
    assert(r.an == 1 && r.a && r.ar == 0);

    static const uint8_t q3[] = {        /* PTR _http._tcp.local: not ours */
        0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,
        5, '_', 'h', 't', 't', 'p', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l', 0, 0, 12, 0, 1};
    count = 0;
    deliver(rx, udp_frame(rx, mdns_mac, PEER_IP, MDNS, 5353, 5353, q3, sizeof q3), t + 1500);
    assert(count == 0);
    uint8_t resp[sizeof q1];                        /* a response is never answered */
    memcpy(resp, q1, sizeof q1);
    resp[2] = 0x84;
    deliver(rx, udp_frame(rx, mdns_mac, PEER_IP, MDNS, 5353, 5353, resp, sizeof resp), t + 1500);
    assert(count == 0);
}

int main(void)
{
    test_dhcp_and_services();
    test_linklocal();
    test_app_mdns();
    puts("test_net: ok");
    return 0;
}
