#include "oca_discovery.h"

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t u32(const uint8_t *p) { return (uint32_t)u16(p) << 16 | u16(p + 2); }
static void put16(uint8_t *p, unsigned v) { p[0] = v >> 8; p[1] = v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }
static void copy(uint8_t *d, const uint8_t *s, size_t n) { while (n--) *d++ = *s++; }
static bool same(const uint8_t *a, const uint8_t *b, size_t n)
{
    while (n--) if (*a++ != *b++) return false;
    return true;
}

static bool unicast(const uint8_t *mac)
{
    return !(mac[0] & 1) && (u32(mac) || u16(mac + 4));
}

static bool host_ip(uint32_t ip)
{
    unsigned first = ip >> 24, last = ip & 255;
    return first && first != 127 && first < 224 && last && last < 255;
}

static bool arp(const struct s16_oca_udp *s, const uint8_t *f, size_t n,
                uint8_t *r, size_t cap, size_t *written)
{
    static const uint8_t broadcast[] = {255,255,255,255,255,255};
    if (n < 42 || !(same(f, broadcast, 6) || same(f, s->mac, 6)) ||
        u32(f + 14) != 0x00010800 || u32(f + 18) != 0x06040001 ||
        u32(f + 38) != s->ip) return false;
    if (!r || cap < 42 || n > 60 || !same(f + 6, f + 22, 6) ||
        (u32(f + 28) && !host_ip(u32(f + 28)))) return true;
    copy(r, f + 6, 6); copy(r + 6, s->mac, 6); copy(r + 12, f + 12, 8);
    put16(r + 20, 2); copy(r + 22, s->mac, 6); put32(r + 28, s->ip);
    copy(r + 32, f + 22, 10);
    *written = 42;
    return true;
}

/* IANA service-names-port-numbers, "oca"/udp: txtvers=1, protovers=x.
 * RFC 6763 §§4-6,12: PTR -> instance, SRV/TXT at instance, A at SRV target.
 * These strings are wire names: the implicit final NUL is the root label. */
#define SERVICE "\004_oca\004_udp\005local"
static const uint8_t service[] = SERVICE, instance[] = "\003S16" SERVICE,
                     host[] = "\003s16\005local";
enum { PTR, SRV, TXT, A, NRR };
struct rr { const uint8_t *name; uint8_t n, type; uint16_t ttl; };
static const struct rr records[NRR] = {
    {service, sizeof service, 12, 4500}, {instance, sizeof instance, 33, 120},
    {instance, sizeof instance, 16, 4500}, {host, sizeof host, 1, 120}
};

/* Return the record-owner mask (0 for a valid but unrelated name), or -1.
 * Each pointer shortens the accessible prefix, so even label/pointer cycles
 * cannot loop. Bound CPU as well as expanded length; no recursion. */
static int name(const uint8_t *d, size_t end, size_t *pos)
{
    uint8_t wire[sizeof instance];
    size_t at = *pos, n = 0;
    unsigned jumps = 0;
    while (at < end) {
        unsigned k = d[at++];
        if ((k & 0xc0) == 0xc0) {
            if (at == end || jumps == 32) return -1;
            size_t target = (k & 63) * 256u + d[at];
            if (!jumps++) *pos = at + 1;
            end = at - 1;
            if (target < 12 || target >= end) return -1;
            at = target;
            continue;
        }
        if (k > 63 || end - at < k || n + 1 + k > 255) return -1;
        if (n < sizeof wire) wire[n] = (uint8_t)k;
        n++;
        for (unsigned i = 0; i < k; ++i) {
            unsigned c = d[at++];
            if (n < sizeof wire) wire[n] = c >= 'A' && c <= 'Z' ? c + 32 : c;
            n++;
        }
        if (!k) {
            if (!jumps) *pos = at;
            if (n == sizeof service && same(wire, service, n)) return 1 << PTR;
            if (n == sizeof host && same(wire, host, n)) return 1 << A;
            if (n == sizeof instance && same(wire, (const uint8_t *)"\003s16" SERVICE, n))
                return (1 << SRV) | (1 << TXT);
            return 0;
        }
    }
    return -1;
}

static unsigned matching(unsigned owner, unsigned type)
{
    if (type == 255) return owner;
    for (unsigned i = 0; i < NRR; ++i)
        if (records[i].type == type) return owner & (1u << i);
    return 0;
}

static unsigned txt_data(uint8_t *p, uint16_t version)
{
    static const uint8_t keys[] = "\011txtvers=1\0protovers=";
    unsigned n = sizeof keys - 1, first = n;
    copy(p, keys, n);
    do { p[n++] = '0' + version % 10; version /= 10; } while (version);
    p[10] = (uint8_t)(n - 11);
    for (unsigned last = n - 1; first < last; ++first, --last) {
        uint8_t tmp = p[first]; p[first] = p[last]; p[last] = tmp;
    }
    return n;
}

struct data { uint8_t txt[26], ip[4]; unsigned txtlen, port; };

/* Validate the section envelopes; only interpret RDATA we actually use.
 * RFC 6762 §7.1 suppresses equal known answers with >= half their TTL. */
static bool read_rr(const struct data *v, const uint8_t *d, size_t n, size_t *pos,
                    unsigned *known)
{
    int owner = name(d, n, pos);
    size_t p = *pos;
    if (owner < 0 || n - p < 10) return false;
    unsigned type = u16(d + p), cls = u16(d + p + 2), len = u16(d + p + 8);
    uint32_t ttl = u32(d + p + 4);
    p += 10;
    if (len > n - p) return false;
    *pos = p + len;
    if (!known || (cls & 0x7fff) != 1) return true;
    unsigned mask = matching((unsigned)owner, type);
    for (unsigned i = 0; i < NRR; ++i) {
        if (!(mask & (1u << i)) || type != records[i].type) continue;
        bool equal;
        if (i == PTR || i == SRV) {
            bool srv = i == SRV;
            if (srv && len < 6) return false;
            equal = !srv || (!u32(d + p) && u16(d + p + 4) == v->port);
            p += srv ? 6 : 0;
            int target = name(d, *pos, &p);
            if (target < 0 || p != *pos) return false;
            equal = equal && (target & (1 << (srv ? A : SRV)));
        } else if (i == TXT) equal = len == v->txtlen && same(d + p, v->txt, len);
        else equal = len == 4 && same(d + p, v->ip, 4);
        if (equal && ttl >= records[i].ttl / 2u) *known |= 1u << i;
    }
    return true;
}

static size_t write_rr(uint8_t *r, size_t cap, unsigned i, const struct data *v, bool legacy)
{
    const struct rr *rr = &records[i];
    const uint8_t *data = i == PTR ? instance : i == SRV ? host : i == TXT ? v->txt : v->ip;
    unsigned len = i == PTR ? sizeof instance : i == SRV ? 6 + sizeof host : i == TXT ? v->txtlen : 4;
    size_t size = rr->n + 10 + len;
    if (size > cap) return 0;
    copy(r, rr->name, rr->n); r += rr->n;
    put16(r, rr->type); put16(r + 2, legacy || i == PTR ? 1 : 0x8001);
    put32(r + 4, legacy ? 10 : rr->ttl); put16(r + 8, len); r += 10;
    if (i == SRV) { put32(r, 0); put16(r + 4, v->port); r += 6; len -= 6; }
    copy(r, data, len);
    return size;
}

static size_t answer(const struct data *v, const uint8_t *d, size_t n,
                     uint8_t *r, size_t cap, bool legacy, bool *unicast_reply)
{
    /* RFC 6762 §18: ignore unused flags on reception. Reject QR, nonzero
     * opcode/rcode, truncated continuations and probe authority sections. */
    if (n < 12 || cap < 12 || (u16(d + 2) & 0xfa0f) || u16(d + 8)) return 0;
    unsigned qd = u16(d + 4), an = u16(d + 6), ar = u16(d + 10);
    unsigned wanted = 0, qm = 0, known = 0;
    size_t p = 12;
    for (unsigned q = 0; q < qd; ++q) {
        int owner = name(d, n, &p);
        if (owner < 0 || n - p < 4) return 0;
        unsigned cls = u16(d + p + 2), type = u16(d + p); p += 4;
        if ((cls & 0x7fff) != 1 && (cls & 0x7fff) != 255) continue;
        unsigned mask = matching((unsigned)owner, type);
        wanted |= mask;
        if (!(cls & 0x8000)) qm |= mask;
    }
    size_t qend = p;
    for (unsigned i = 0; i < an + ar; ++i)
        if (!read_rr(v, d, n, &p, i < an && !legacy ? &known : NULL)) return 0;
    wanted &= ~known;
    if (p != n || !wanted) return 0;
    *unicast_reply |= legacy || !(wanted & qm);
    unsigned extra = (wanted & (1 << PTR)) ? (1 << SRV) | (1 << TXT) | (1 << A) :
                     (wanted & (1 << SRV)) ? (1 << A) : 0;
    extra &= ~(wanted | known);
    p = 12;
    if (legacy) {
        if (cap > 512) cap = 512;
        if (qend > cap) return 0;
        copy(r + p, d + p, qend - p); p = qend;
    }
    unsigned flags = 0x8400 | (legacy ? u16(d + 2) & 0x0100 : 0);
    put16(r, legacy ? u16(d) : 0); put16(r + 2, flags); put16(r + 4, legacy ? qd : 0);
    put16(r + 8, 0);
    for (unsigned section = 0; section < 2; ++section) {
        unsigned count = 0;
        for (unsigned i = 0; i < NRR; ++i) {
            if (!((section ? extra : wanted) & (1u << i))) continue;
            size_t bytes = write_rr(r + p, cap - p, i, v, legacy);
            if (!bytes) {
                if (!legacy) return 0;
                if (!section) put16(r + 2, flags | 0x0200); /* TC */
                break;
            }
            p += bytes; count++;
        }
        put16(r + (section ? 10 : 6), count);
    }
    return p;
}

static uint16_t checksum(const uint8_t *p, size_t n, uint32_t sum)
{
    while (n >= 2) { sum += u16(p); p += 2; n -= 2; }
    if (n) sum += (unsigned)*p << 8;
    while (sum >> 16) sum = (sum & 65535) + (sum >> 16);
    return (uint16_t)~sum;
}

static uint16_t udp_checksum(const uint8_t *ip, unsigned n)
{
    unsigned sum = n + 17u;
    for (unsigned i = 12; i < 20; i += 2) sum += u16(ip + i);
    return checksum(ip + 20, n, sum);
}

bool s16_oca_discovery_dispatch(const struct s16_oca_udp *s, uint16_t oca_version,
                                const uint8_t *f, size_t len, unsigned ingress_port,
                                uint8_t *r, size_t cap, size_t *written)
{
    if (!written) return false;
    *written = 0;
    if (!s || !f || ingress_port > 1 || len < 14 || len > S16_PACKET_MAX ||
        !unicast(s->mac) || !unicast(f + 6) || same(f + 6, s->mac, 6) ||
        !host_ip(s->ip)) return false;
    if (u16(f + 12) == 0x0806) return arp(s, f, len, r, cap, written);
    if (u16(f + 12) != 0x0800 || len < 42) return false;
    static const uint8_t group[] = {1,0,0x5e,0,0,0xfb};
    const uint32_t group_ip = 0xe00000fb;
    const uint8_t *ip = f + 14, *udp = f + 34;
    bool direct = same(f, s->mac, 6) && u32(ip + 16) == s->ip;
    if (!(direct || (same(f, group, 6) && u32(ip + 16) == group_ip)) ||
        ip[0] != 0x45 || ip[9] != 17 || (u16(ip + 6) & 0xbfff) ||
        u16(udp + 2) != 5353) return false;
    unsigned total = u16(ip + 2), n = u16(udp + 4), src = u16(udp);
    uint32_t src_ip = u32(ip + 12);
    if (!ip[8] || !host_ip(src_ip) || src_ip == s->ip || (src_ip >> 8) != (s->ip >> 8) ||
        total < 28 || total > 1500 || total + 14 > len || (total + 14 != len && len != 60) ||
        n != total - 20 || !src || checksum(ip, 20, 0) || (u16(udp + 6) && udp_checksum(ip, n)) ||
        !s->port || s->port == 5353 || s->port == 319 || s->port == 320 || !r || cap < 42) return true;
    struct data v;
    v.txtlen = txt_data(v.txt, oca_version); v.port = s->port; put32(v.ip, s->ip);
    size_t bytes = answer(&v, f + 42, n - 8, r + 42, cap - 42, src != 5353, &direct);
    if (!bytes) return true;
    n = (unsigned)bytes + 8;
    copy(r, direct ? f + 6 : group, 6); copy(r + 6, s->mac, 6); put16(r + 12, 0x0800);
    uint8_t *rip = r + 14, *ru = r + 34;
    put16(rip, 0x4500); put16(rip + 2, n + 20); put32(rip + 4, 0x4000);
    put16(rip + 8, 0xff11); put16(rip + 10, 0);
    put32(rip + 12, s->ip); put32(rip + 16, direct ? src_ip : group_ip);
    put16(rip + 10, checksum(rip, 20, 0)); put16(ru, 5353); put16(ru + 2, direct ? src : 5353);
    put16(ru + 4, n); put16(ru + 6, 0);
    uint16_t c = udp_checksum(rip, n);
    put16(ru + 6, c ? c : 65535);
    *written = 34 + n;
    return true;
}
