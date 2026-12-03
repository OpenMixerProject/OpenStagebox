#include "net.h"
#include <stddef.h>

/* Provided by the runtime (no other libc). */
void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);

enum { ETH = 14, IPH = 20, UDP_DATA = ETH + IPH + 8, BOOTP = 240 };
enum { APP_CAP = NET_MAX_FRAME - UDP_DATA, NGROUPS = NET_MAX_GROUPS + 1 /* + mDNS */ };
enum { D_OFF, D_SELECT, D_REQUEST, D_BOUND, D_RENEW };    /* DHCP states */
enum { LL_BOUND = 6 };  /* ll_step: 0 off, 1-3 probes, 4-5 announces, 6 bound */
enum { N_LOCAL, N_SVC, N_INST, N_HOST, N_META };          /* mDNS names */
enum { R_PTR, R_SRV, R_TXT, R_A, R_META, R_N };           /* mDNS records (bits) */
#define BCAST 0xffffffffu
#define SAP_GROUP 0xefffffffu
#define MDNS_GROUP 0xe00000fbu
#define SAP_PORT 9875
#define MDNS_PORT 5353
#define DHCP_COOKIE 0x63825363u

static const struct net_config *cfg;
static uint8_t buf[NET_MAX_FRAME];
static uint8_t *mq;                     /* mDNS message being built, NULL: no compression */
static uint16_t noff[5];                /* offsets of names already in mq */
static struct {
    uint32_t rnd, addr, cand, offered, server, xid, version;
    uint32_t ddl, dexp, fallback, lldl, repdl, sapdl, qdl[NGROUPS];
    uint16_t ipid;
    uint8_t src, link, dstate, retry, ll_step, announce, repeat, qpend;
} s;

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)be16(p) << 16 | be16(p + 2); }
static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }
static bool due(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

static uint32_t rnd(void)
{
    uint32_t x = s.rnd;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return s.rnd = x;
}

/* Ones-complement checksum: 0 when the covered data (with its checksum) is valid. */
static unsigned csum(const uint8_t *p, unsigned n, uint32_t acc)
{
    for (; n > 1; n -= 2, p += 2) acc += be16(p);
    if (n) acc += (uint32_t)*p << 8;
    while (acc >> 16) acc = (acc & 0xffff) + (acc >> 16);
    return ~acc & 0xffff;
}

static void eth(const uint8_t *dmac, uint32_t dip, unsigned type)
{
    if (dmac) memcpy(buf, dmac, 6);
    else if (dip == BCAST) memset(buf, 0xff, 6);
    else { put32(buf, 0x01005e00 | (dip >> 16 & 0x7f)); put16(buf + 4, dip); }
    memcpy(buf + 6, cfg->mac, 6);
    put16(buf + 12, type);
}

static uint32_t pseudo(uint32_t src, uint32_t dst, unsigned len)
{
    return (src >> 16) + (src & 0xffff) + (dst >> 16) + (dst & 0xffff) + 17 + len;
}

static bool mdns_on(void) { return cfg->app_port && cfg->name[0]; }

static bool send_ip(const uint8_t *dmac, unsigned proto, uint32_t src, uint32_t dst,
                    unsigned ttl, unsigned hl, unsigned plen)
{
    uint8_t *h = buf + ETH;
    eth(dmac, dst, 0x0800);
    h[0] = (uint8_t)(0x40 | hl / 4); h[1] = 0;
    put16(h + 2, hl + plen); put16(h + 4, ++s.ipid);
    put32(h + 6, 0);                    /* flags/fragment, ttl, proto: below */
    h[8] = (uint8_t)ttl; h[9] = (uint8_t)proto; put16(h + 10, 0);
    put32(h + 12, src); put32(h + 16, dst);
    if (hl > IPH) put32(h + IPH, 0x94040000);   /* IP Router Alert */
    put16(h + 10, csum(h, hl, 0));
    return net_send(buf, ETH + hl + plen);
}

/* Payload is already at buf + UDP_DATA. dmac NULL: broadcast/multicast of dst. */
static bool send_udp(const uint8_t *dmac, uint32_t src, uint32_t dst, unsigned sport,
                     unsigned dport, unsigned ttl, unsigned plen)
{
    uint8_t *u = buf + ETH + IPH;
    unsigned c;
    plen += 8;
    put16(u, sport); put16(u + 2, dport); put16(u + 4, plen); put16(u + 6, 0);
    c = csum(u, plen, pseudo(src, dst, plen));
    put16(u + 6, c ? c : 0xffff);
    return send_ip(dmac, 17, src, dst, ttl, IPH, plen);
}

static void send_arp(unsigned op, const uint8_t *tha, uint32_t spa, uint32_t tpa)
{
    eth(tha, BCAST, 0x0806);
    put32(buf + 14, 0x00010800); put32(buf + 18, 0x06040000 | op);
    memcpy(buf + 22, cfg->mac, 6); put32(buf + 28, spa);
    if (tha) memcpy(buf + 32, tha, 6); else memset(buf + 32, 0, 6);
    put32(buf + 38, tpa);
    net_send(buf, 42);
}

static void set_addr(uint32_t a, unsigned src)
{
    s.addr = a;
    s.src = (uint8_t)src;
    s.version++;
    s.announce = a != 0;
    s.repeat = s.qpend = 0;
}

/* ---- DHCP ---- */

static void dhcp_send(void)
{
    uint8_t *p = buf + UDP_DATA, *q = p + BOOTP;
    const char *n = cfg->name;
    unsigned type = s.dstate == D_SELECT ? 1 : 3, renew = s.dstate == D_RENEW;
    memset(p, 0, BOOTP);
    put32(p, 0x01010600); put32(p + 4, s.xid); put16(p + 10, 0x8000);
    if (renew) put32(p + 12, s.addr);
    memcpy(p + 28, cfg->mac, 6);
    put32(p + 236, DHCP_COOKIE);
    *q++ = 53; *q++ = 1; *q++ = (uint8_t)type;
    *q++ = 61; *q++ = 7; *q++ = 1; memcpy(q, cfg->mac, 6); q += 6;
    if (*n) {
        uint8_t *l;
        *q++ = 12; l = q++;
        while (*n && q - l <= 23) *q++ = (uint8_t)*n++;
        *l = (uint8_t)(q - l - 1);
    }
    if (s.dstate == D_REQUEST) {
        *q++ = 50; *q++ = 4; put32(q, s.offered); q += 4;
        *q++ = 54; *q++ = 4; put32(q, s.server); q += 4;
    }
    memcpy(q, "\x37\x05\x01\x03\x06\x33\x36\xff", 8); q += 8;
    send_udp(NULL, renew ? s.addr : 0, BCAST, 68, 67, 64, (unsigned)(q - p));
}

static void dhcp_xmit(uint32_t now)     /* retransmit backoff 2, 4, 8, then 30 s */
{
    dhcp_send();
    s.ddl = now + (s.retry < 3 ? 2000u << s.retry : 30000u);
    if (s.retry < 3) s.retry++;
}

static void dhcp_start(uint32_t now)
{
    s.dstate = D_SELECT;
    s.xid = rnd();
    s.retry = 0;
    s.fallback = now + 10000;
    dhcp_xmit(now);
}

static void dhcp_rx(const uint8_t *b, unsigned n, uint32_t now)
{
    unsigned i = BOOTP, type = 0;
    uint32_t sid = 0, lease = BCAST, yi = be32(b + 16);
    if (b[0] != 2 || be32(b + 4) != s.xid || memcmp(b + 28, cfg->mac, 6) ||
        be32(b + 236) != DHCP_COOKIE)
        return;
    while (i < n && b[i] != 255) {
        const uint8_t *o = b + i + 2;
        unsigned c = b[i], l;
        if (!c) { i++; continue; }
        if (i + 2 > n || i + 2 + (l = b[i + 1]) > n) break;
        if (c == 53 && l) type = *o;
        else if (c == 54 && l >= 4) sid = be32(o);
        else if (c == 51 && l >= 4) lease = be32(o);
        i += 2 + l;
    }
    if (type == 2 && s.dstate == D_SELECT && yi && sid) {
        s.offered = yi;
        s.server = sid;
        s.dstate = D_REQUEST;
        s.retry = 0;
        dhcp_xmit(now);
    } else if (s.dstate == D_REQUEST || s.dstate == D_RENEW) {
        if (type == 5 && yi) {
            if (lease > 2000000) lease = 2000000;   /* keep deadlines comparable */
            if (sid) s.server = sid;
            s.dstate = D_BOUND;
            s.ddl = now + lease * 500;
            s.dexp = now + lease * 1000;
            s.ll_step = 0;
            if (s.addr != yi || s.src != NET_IP_DHCP) set_addr(yi, NET_IP_DHCP);
        } else if (type == 6) {
            if (s.src == NET_IP_DHCP) set_addr(0, NET_IP_NONE);
            dhcp_start(now);
        }
    }
}

/* ---- link-local (RFC 3927) ---- */

static void ll_restart(uint32_t now)
{
    uint32_t old = s.cand;
    do s.cand = 0xa9fe0100 + rnd() % 0xfe00; while (s.cand == old);
    s.ll_step = 1;
    s.lldl = now + rnd() % 1000;
}

static void arp_rx(const uint8_t *a, uint32_t now)
{
    unsigned op = be16(a + 6);
    uint32_t spa = be32(a + 14), tpa = be32(a + 24);
    if (be32(a) != 0x00010800 || be16(a + 4) != 0x0604 || !memcmp(a + 8, cfg->mac, 6))
        return;
    if (s.ll_step && s.ll_step <= 3 && (spa == s.cand || (op == 1 && !spa && tpa == s.cand)))
        ll_restart(now);
    else if (s.addr && spa == s.addr)
        send_arp(1, NULL, s.addr, s.addr);          /* minimal defence */
    else if (s.addr && op == 1 && tpa == s.addr)
        send_arp(2, a + 8, s.addr, spa);
}

/* ---- IGMP / SAP ---- */

static uint32_t group(unsigned i)       /* i == NET_MAX_GROUPS: mDNS */
{
    if (i < NET_MAX_GROUPS) return cfg->groups[i];
    return mdns_on() ? MDNS_GROUP : 0;
}

static void igmp_reports(unsigned mask)
{
    for (unsigned i = 0; i < NGROUPS; i++) {
        uint32_t g = group(i);
        uint8_t *p = buf + ETH + IPH + 4;
        if (!(mask >> i & 1) || g >> 28 != 0xe) continue;
        put32(p, 0x16000000); put32(p + 4, g);
        put16(p + 2, csum(p, 8, 0));
        send_ip(NULL, 2, s.addr, g, 1, IPH + 4, 8);
    }
}

static void igmp_rx(const uint8_t *p, unsigned n, uint32_t now)
{
    uint32_t g, max;
    if (n < 8 || p[0] != 0x11 || csum(p, n, 0)) return;
    g = be32(p + 4);
    max = (p[1] ? p[1] : 100) * 100u;   /* IGMPv1 query: 10 s */
    for (unsigned i = 0; i < NGROUPS; i++) {
        uint32_t t = now + rnd() % max;
        if (!group(i) || (g && g != group(i))) continue;
        if (!(s.qpend >> i & 1) || (int32_t)(t - s.qdl[i]) < 0) s.qdl[i] = t;
        s.qpend |= (uint8_t)(1u << i);
    }
}

__attribute__((noinline)) static uint8_t *txt(uint8_t *q, const char *t, unsigned max)
{
    while (max-- && *t) *q++ = (uint8_t)*t++;
    return q;
}
#define LIT(q, t) txt(q, t, ~0u)

__attribute__((noinline)) static uint8_t *dec(uint8_t *q, uint32_t v)
{
    uint8_t t[10];
    unsigned n = 0;
    do t[n++] = (uint8_t)('0' + v % 10); while (v /= 10);
    while (n) *q++ = t[--n];
    return q;
}

static uint8_t *dotted(uint8_t *q, uint32_t a)
{
    for (int sh = 24;; sh -= 8) {
        q = dec(q, a >> sh & 255);
        if (!sh) return q;
        *q++ = '.';
    }
}

static void sap_send(void)
{
    for (unsigned k = 0; k < NET_TX_STREAMS; k++) {
        const struct net_stream *t = &cfg->tx[k];
        uint8_t *p = buf + UDP_DATA, *sdp = p + 24, *q = sdp;
        unsigned h;
        if (!t->group) continue;
        q = LIT(q, "v=0\r\no=- ");
        q = dec(q, be32(cfg->mac + 2) + k); *q++ = ' ';
        q = dec(q, s.version);
        q = LIT(q, " IN IP4 "); q = dotted(q, s.addr);
        q = LIT(q, "\r\ns="); q = txt(q, cfg->name, sizeof cfg->name - 1); *q++ = ' ';
        q = dec(q, t->first_input); *q++ = '-';
        q = dec(q, t->first_input + t->channels - 1u);
        q = LIT(q, "\r\nc=IN IP4 "); q = dotted(q, t->group);
        q = LIT(q, "/32\r\nt=0 0\r\na=clock-domain:PTPv2 "); q = dec(q, cfg->ptp_domain);
        q = LIT(q, "\r\nm=audio "); q = dec(q, t->port);
        q = LIT(q, " RTP/AVP 96\r\na=rtpmap:96 L24/48000/"); q = dec(q, t->channels);
        q = LIT(q, "\r\na=ptime:1\r\n");
        if (be32(cfg->ptp_gm) | be32(cfg->ptp_gm + 4)) {    /* omitted while unknown */
            q = LIT(q, "a=ts-refclk:ptp=IEEE1588-2008:");
            for (unsigned i = 0; i < 8; i++) {
                if (i) *q++ = '-';
                *q++ = (uint8_t)"0123456789ABCDEF"[cfg->ptp_gm[i] >> 4];
                *q++ = (uint8_t)"0123456789ABCDEF"[cfg->ptp_gm[i] & 15];
            }
            *q++ = ':'; q = dec(q, cfg->ptp_domain);
            q = LIT(q, "\r\n");
        }
        q = LIT(q, "a=mediaclk:direct=0\r\na=recvonly\r\n");
        h = csum(sdp, (unsigned)(q - sdp), k);
        put32(p, 0x20000000 | (h ? h : 1));
        put32(p + 4, s.addr);
        memcpy(p + 8, "application/sdp", 16);
        send_udp(NULL, s.addr, SAP_GROUP, SAP_PORT, SAP_PORT, 15, (unsigned)(q - p));
    }
}

/* ---- mDNS / DNS-SD (RFC 6762/6763) ---- */

static const uint8_t rown[R_N] = {N_SVC, N_INST, N_INST, N_HOST, N_META};
static const uint8_t rtype[R_N] = {12, 33, 16, 1, 12};

/* Writes name k, compressed against earlier names when mq is set. */
static uint8_t *dname(uint8_t *q, unsigned k)
{
    static const char *const lab[] = {"\5local", "\4_oca\4_udp", "", "",
                                      "\x09_services\x07_dns-sd\4_udp"};
    static const uint8_t up[] = {0, N_LOCAL, N_SVC, N_LOCAL, N_LOCAL};
    if (mq) {
        if (noff[k]) { put16(q, 0xc000 | noff[k]); return q + 2; }
        noff[k] = (uint16_t)(q - mq);
    }
    if (k == N_INST || k == N_HOST) {
        uint8_t *l = q++;
        q = txt(q, cfg->name, sizeof cfg->name - 1);
        *l = (uint8_t)(q - l - 1);
    } else {
        q = LIT(q, lab[k]);
    }
    if (k == N_LOCAL) { *q++ = 0; return q; }
    return dname(q, up[k]);
}

static uint8_t *record(uint8_t *q, unsigned r)
{
    uint8_t *d;
    q = dname(q, rown[r]);
    put16(q, rtype[r]);
    put16(q + 2, r == R_PTR || r == R_META ? 1 : 0x8001);  /* cache-flush on unique */
    put32(q + 4, r == R_SRV || r == R_A ? 120 : 4500);
    d = q += 10;
    switch (r) {
    case R_PTR: q = dname(q, N_INST); break;
    case R_SRV: put32(q, 0); put16(q + 4, cfg->app_port); q = dname(q + 6, N_HOST); break;
    case R_TXT: q = LIT(q, "\x09txtvers=1\x0bprotovers=3"); break;
    case R_A: put32(q, s.addr); q += 4; break;
    default: q = dname(q, N_SVC);
    }
    put16(d - 2, (unsigned)(q - d));
    return q;
}

static void mdns_send(unsigned an, unsigned ar)
{
    uint8_t *q = buf + UDP_DATA + 12;
    mq = buf + UDP_DATA;
    memset(noff, 0, sizeof noff);
    memset(mq, 0, 12);
    mq[2] = 0x84;                                   /* response, authoritative */
    for (unsigned i = 0; i < 2 * R_N; i++) {
        unsigned r = i % R_N;
        if (!((i < R_N ? an : ar) >> r & 1)) continue;
        q = record(q, r);
        mq[i < R_N ? 7 : 11]++;
    }
    send_udp(NULL, s.addr, MDNS_GROUP, MDNS_PORT, MDNS_PORT, 255, (unsigned)(q - mq));
    mq = NULL;
}

static uint8_t lower(uint8_t c) { return (unsigned)(c - 'A') < 26 ? c | 0x20 : c; }

/* Flat lower-case copy (at most 64 bytes stored) of the name at m[*pos].
 * Returns its full length, 0 if malformed; *pos moves past the name. */
static unsigned qname(const uint8_t *m, unsigned n, unsigned *pos, uint8_t *out)
{
    unsigned i = *pos, len = 0, end = 0, hops = 0;
    for (;;) {
        unsigned c;
        if (i >= n) return 0;
        c = m[i];
        if (c >= 0xc0) {
            if (i + 1 >= n || ++hops > 8) return 0;
            if (!end) end = i + 2;
            i = (c & 63) << 8 | m[i + 1];
            continue;
        }
        if (c > 63 || i + c >= n) return 0;
        for (unsigned j = 0; j <= c; j++, len++)
            if (len < 64) out[len] = lower(m[i + j]);    /* lengths <= 63 stay */
        i += c + 1;
        if (!c) { *pos = end ? end : i; return len; }
    }
}

static void mdns_rx(const uint8_t *m, unsigned n)
{
    unsigned pos = 12, qd, an = 0, ar;
    uint8_t got[64], want[64];
    if (n < 12 || m[2] & 0xf8) return;              /* responses, non-QUERY opcodes */
    for (qd = be16(m + 4); qd; qd--) {
        unsigned len = qname(m, n, &pos, got), type, cls;
        if (!len || pos + 4 > n) break;
        type = be16(m + pos);
        cls = be16(m + pos + 2) & 0x7fff;
        pos += 4;
        if (cls != 1 && cls != 255) continue;
        for (unsigned k = N_SVC; k <= N_META; k++) {
            unsigned wl = (unsigned)(dname(want, k) - want);
            for (unsigned j = 0; j < wl; j++) want[j] = lower(want[j]);
            if (wl != len || memcmp(got, want, len)) continue;
            for (unsigned r = 0; r < R_N; r++)
                if (rown[r] == k && (type == 255 || type == rtype[r])) an |= 1u << r;
        }
    }
    ar = (an >> R_PTR & 1 ? 7u << R_SRV : 0) | (an >> R_SRV & 1 ? 1u << R_A : 0);
    if (an) mdns_send(an, ar & ~an);
}

/* ---- public API ---- */

void net_init(const struct net_config *c, uint32_t seed)
{
    cfg = c;
    memset(&s, 0, sizeof s);
    s.rnd = (seed ^ be32(c->mac + 2)) | 1;
}

void net_config_changed(void)
{
    s.version++;
    if (s.addr) s.announce = 1;
}

unsigned net_rx_need(const uint8_t *h, unsigned len)
{
    unsigned n = len < 64 ? len : 64, ihl;
    const uint8_t *ip = h + ETH;
    if (!cfg || n < 42) return 0;
    if (memcmp(h, cfg->mac, 6) && memcmp(h, "\xff\xff\xff\xff\xff\xff", 6) &&
        memcmp(h, "\x01\x00\x5e", 3))
        return 0;
    if (be16(h + 12) == 0x0800) {
        ihl = (ip[0] & 15) * 4u;
        if (ip[0] >> 4 != 4 || ihl < IPH || (be16(ip + 6) & 0x3fff)) return 0;
        switch (ip[9]) {
        case 1: if (!s.addr || be32(ip + 16) != s.addr || len > NET_MAX_FRAME) return 0; break;
        case 2: if (!s.addr) return 0; break;
        case 17: {
            unsigned dport;
            if (ETH + ihl + 4 > n) return 0;
            dport = be16(ip + ihl + 2);
            if (dport == 68) break;
            if (!s.addr || !cfg->app_port) return 0;
            if (dport == cfg->app_port ? be32(ip + 16) != s.addr
                : dport != MDNS_PORT || be32(ip + 16) != MDNS_GROUP || !mdns_on())
                return 0;
            break;
        }
        default: return 0;
        }
    } else if (be16(h + 12) != 0x0806) return 0;
    return len < NET_MAX_FRAME ? len : NET_MAX_FRAME;
}

void net_rx(const uint8_t *f, unsigned len, uint32_t now)
{
    const uint8_t *ip = f + ETH, *p;
    unsigned ihl, tot, plen, trunc = 0;
    if (!s.link || !net_rx_need(f, len)) return;
    if (be16(f + 12) == 0x0806) { arp_rx(ip, now); return; }
    ihl = (ip[0] & 15) * 4u;
    tot = be16(ip + 2);
    if (tot < ihl || ETH + ihl > len || csum(ip, ihl, 0)) return;
    if (tot > len - ETH) {
        if (ip[9] != 17) return;
        tot = len - ETH;            /* truncated DHCP reply: parse what is present */
        trunc = 1;
    }
    p = ip + ihl;
    plen = tot - ihl;
    if (ip[9] == 1) {
        if (plen < 8 || p[0] != 8 || csum(p, plen, 0)) return;
        memcpy(buf + ETH + IPH, p, plen);
        put32(buf + ETH + IPH, 0);
        put16(buf + ETH + IPH + 2, csum(buf + ETH + IPH, plen, 0));
        send_ip(f + 6, 1, s.addr, be32(ip + 12), 64, IPH, plen);
    } else if (ip[9] == 2) {
        igmp_rx(p, plen, now);
    } else if (plen >= 8) {
        uint32_t src = be32(ip + 12), dst = be32(ip + 16);
        unsigned sport = be16(p), dport = be16(p + 2), ul = be16(p + 4), r;
        if (!trunc) {
            if (ul < 8 || ul > plen || (be16(p + 6) && csum(p, ul, pseudo(src, dst, ul))))
                return;
            plen = ul;
        } else if (dport != 68) {
            return;
        }
        p += 8;
        plen -= 8;
        if (dport == 68) {
            if (sport == 67 && plen >= BOOTP && s.dstate != D_OFF) dhcp_rx(p, plen, now);
        } else if (dst == MDNS_GROUP) {
            if (sport == MDNS_PORT) mdns_rx(p, plen);   /* no legacy unicast replies */
        } else if ((r = net_app_udp(f + 6, src, (uint16_t)sport, p, plen,
                                    buf + UDP_DATA, APP_CAP)) && r <= APP_CAP) {
            send_udp(f + 6, s.addr, src, cfg->app_port, sport, 64, r);
        }
    }
}

bool net_app_send(const uint8_t mac[6], uint32_t ip, uint16_t port,
                  const uint8_t *payload, unsigned len)
{
    if (!cfg || !s.addr || !cfg->app_port || len > APP_CAP) return false;
    memcpy(buf + UDP_DATA, payload, len);
    return send_udp(mac, s.addr, ip, cfg->app_port, port, 64, len);
}

void net_poll(uint32_t now, bool link_up)
{
    if (!cfg) return;
    if (!link_up) {
        if (s.link) { s.link = 0; set_addr(0, NET_IP_NONE); s.dstate = D_OFF; s.ll_step = 0; }
        return;
    }
    if (!s.link) { s.link = 1; dhcp_start(now); }
    if (s.dstate >= D_BOUND && due(now, s.dexp)) {
        set_addr(0, NET_IP_NONE);
        dhcp_start(now);
    }
    if (due(now, s.ddl)) {
        if (s.dstate == D_REQUEST && s.retry >= 3) s.dstate = D_SELECT, s.retry = 0;
        if (s.dstate == D_BOUND) s.dstate = D_RENEW, s.retry = 0;
        dhcp_xmit(now);
    }
    if (!s.addr && !s.ll_step && due(now, s.fallback)) {
        if (s.cand) { s.ll_step = 1; s.lldl = now; }     /* retry the last address */
        else ll_restart(now);
    }
    if (s.ll_step && s.ll_step < LL_BOUND && due(now, s.lldl)) {
        uint32_t spa = s.ll_step > 3 ? s.cand : 0;
        send_arp(1, NULL, spa, s.cand);
        if (s.ll_step == 4) set_addr(s.cand, NET_IP_LINKLOCAL);
        s.lldl = now + (s.ll_step < 3 ? 1000 + rnd() % 1000 : 2000);
        s.ll_step++;
    }
    if (!s.addr) return;
    if (s.announce) {
        s.announce = 0;
        s.repeat = 1;
        s.repdl = now + 1000;
        s.sapdl = now;
        igmp_reports(~0u);
        if (mdns_on()) mdns_send(15, 0);    /* PTR, SRV, TXT, A */
    }
    if (s.repeat && due(now, s.repdl)) {
        s.repeat = 0;
        igmp_reports(~0u);
        if (mdns_on()) mdns_send(15, 0);
    }
    for (unsigned i = 0; i < NGROUPS; i++)
        if (s.qpend >> i & 1 && due(now, s.qdl[i])) {
            s.qpend &= (uint8_t)~(1u << i);
            igmp_reports(1u << i);
        }
    if (due(now, s.sapdl)) { s.sapdl = now + 30000; sap_send(); }
}

uint32_t net_ip(void) { return s.addr; }
enum net_ip_source net_ip_source(void) { return (enum net_ip_source)s.src; }
