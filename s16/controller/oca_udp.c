#include "oca_udp.h"
#include "oca_wire.h"

enum { ETH = 14, IP = 20, UDP = 8, HEADER = ETH + IP + UDP };

static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t be32(const uint8_t *p) { return ((uint32_t)be16(p) << 16) | be16(p + 2); }
static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }

static bool equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    while (n--) if (*a++ != *b++) return false;
    return true;
}

static void copy(uint8_t *dst, const uint8_t *src, size_t n)
{
    while (n--) *dst++ = *src++;
}

static bool unicast_mac(const uint8_t *a)
{
    return !(a[0] & 1) && (be32(a) || be16(a + 4));
}

static bool unicast_ip(uint32_t a)
{
    unsigned first = a >> 24;
    return first && first != 127 && first < 224;
}

static bool service_port(uint16_t p) { return p && p != 319 && p != 320; }

static uint16_t checksum(const uint8_t *p, size_t n, uint32_t sum)
{
    while (n >= 2) { sum += be16(p); p += 2; n -= 2; }
    if (n) sum += (unsigned)*p << 8;
    while (sum >> 16) sum = (sum & 0xffffu) + (sum >> 16);
    return (uint16_t)~sum;
}

static uint16_t udp_checksum(const uint8_t *ip, unsigned n)
{
    uint32_t sum = n + 17u;
    for (unsigned i = 12; i < 20; i += 2) sum += be16(ip + i);
    return checksum(ip + IP, n, sum);
}

static size_t respond(struct s16_oca_udp *s, const uint8_t *p, size_t n, uint8_t *out)
{
    if (n < 10 || be16(p + 8) != 1) return 0;
    if (p[7] == 4) return s16_oca_pdu(p, n, out, S16_OCA_UDP_PAYLOAD_MAX);
    if (p[7] != 1 || n < 27 || n > sizeof s->request) return 0;
    if (s->request_len) {
        uint32_t next = be32(p + 14), last = be32(s->request + 14);
        if (next < last) return 0;
        if (next == last) {
            if (n != s->request_len || !equal(p, s->request, n)) return 0;
            copy(out, s->response, s->response_len);
            return s->response_len;
        }
    }
    size_t bytes = s16_oca_session_pdu(&s->session, p, n, out, S16_OCA_UDP_PAYLOAD_MAX);
    if (bytes) {
        copy(s->request, p, n);
        copy(s->response, out, bytes);
        s->request_len = (uint16_t)n;
        s->response_len = (uint16_t)bytes;
    }
    return bytes;
}

static size_t frame_header(const struct s16_oca_udp *s, const uint8_t *dest_mac,
                           uint8_t *reply, size_t bytes)
{
    uint8_t *rip = reply + ETH, *ru = rip + IP;
    copy(reply, dest_mac, 6);
    copy(reply + 6, s->mac, 6);
    put16(reply + 12, 0x0800);
    rip[0] = 0x45; rip[1] = 0;
    put16(rip + 2, (unsigned)bytes + IP + UDP);
    put16(rip + 4, 0); put16(rip + 6, 0x4000); /* Atomic datagram, DF. */
    rip[8] = 64; rip[9] = 17;
    put16(rip + 10, 0);
    put32(rip + 12, s->ip); put32(rip + 16, s->peer_ip);
    put16(rip + 10, checksum(rip, IP, 0));
    put16(ru, s->port); put16(ru + 2, s->peer_port);
    put16(ru + 4, (unsigned)bytes + UDP); put16(ru + 6, 0);
    uint16_t check = udp_checksum(rip, (unsigned)bytes + UDP);
    put16(ru + 6, check ? check : 0xffff);
    return HEADER + bytes;
}

bool s16_oca_udp_dispatch(struct s16_oca_udp *s, const uint8_t *f, size_t len,
                          unsigned ingress_port, uint8_t *reply, size_t cap,
                          size_t *reply_len)
{
    if (!reply_len) return false;
    *reply_len = 0;
    if (!s || !f || ingress_port > 1 || len < HEADER || len > S16_PACKET_MAX ||
        be16(f + 12) != 0x0800 || !equal(f, s->mac, 6) || !unicast_mac(f) ||
        !unicast_mac(f + 6)) return false;
    const uint8_t *ip = f + ETH, *udp = ip + IP;
    /* Don't claim packets whose UDP endpoint cannot be established. */
    unsigned total = be16(ip + 2);
    if (ip[0] != 0x45 || !ip[8] || ip[9] != 17 || (be16(ip + 6) & 0xbfff) ||
        total < IP + UDP || total > 1500 || total + ETH > len ||
        checksum(ip, IP, 0) || !unicast_ip(s->ip) || !unicast_ip(s->peer_ip) ||
        be32(ip + 16) != s->ip || be32(ip + 12) != s->peer_ip ||
        !service_port(s->port) || !service_port(s->peer_port) ||
        be16(udp + 2) != s->port || be16(udp) != s->peer_port) return false;
    unsigned udplen = be16(udp + 4);
    if ((len != total + ETH && len != 60) || udplen != total - IP ||
        !be16(udp + 6) || udp_checksum(ip, udplen) || !reply || cap < S16_PACKET_MAX)
        return true;
    size_t bytes = respond(s, udp + UDP, udplen - UDP, reply + HEADER);
    if (!bytes) return true;
    if (!unicast_mac(s->event_mac) && s->session.sub[0].emitter) {
        copy(s->event_mac, f + 6, 6);
        s->event_port = (uint8_t)ingress_port;
    }
    *reply_len = frame_header(s, f + 6, reply, bytes);
    return true;
}

bool s16_oca_udp_event(struct s16_oca_udp *s, uint8_t *reply, size_t cap,
                       size_t *len, unsigned *port)
{
    if (!len) return false;
    *len = 0;
    if (!s || !port || !reply || cap < HEADER || !unicast_mac(s->event_mac)) return false;
    size_t bytes = s16_oca_notification(&s->session, reply + HEADER, cap - HEADER);
    if (!bytes) return false;
    *len = frame_header(s, s->event_mac, reply, bytes);
    *port = s->event_port;
    return true;
}
