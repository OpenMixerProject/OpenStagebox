#include "oca_udp.h"

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static bool equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    while (n--) if (*a++ != *b++) return false;
    return true;
}

static void copy(uint8_t *dst, const uint8_t *src, size_t n)
{
    while (n--) *dst++ = *src++;
}

static void zero(void *dst, size_t n)
{
    uint8_t *d = dst;
    while (n--) *d++ = 0;
}

size_t s16_oca_udp_request(struct s16_oca_udp *s, const uint8_t mac[6], uint32_t ip,
                           uint16_t port, const uint8_t *p, size_t n,
                           uint8_t *out, size_t cap)
{
    if (!s || !p || !out || n < 10 || p[8] || p[9] != 1) return 0;
    if (p[7] == 4) return s16_oca_pdu(p, n, out, cap);
    if (p[7] != 1 || n < 27 || n > sizeof s->request || cap < S16_OCA_UDP_PAYLOAD_MAX)
        return 0;

    if (ip != s->peer_ip || port != s->peer_port || !equal(mac, s->peer_mac, 6)) {
        zero(&s->session, sizeof s->session);
        s->request_len = 0;
        copy(s->peer_mac, mac, 6);
        s->peer_ip = ip;
        s->peer_port = port;
    }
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

size_t s16_oca_udp_event(struct s16_oca_udp *s, uint8_t *out, size_t cap)
{
    if (!s || !out || !s->peer_ip) return 0;
    return s16_oca_notification(&s->session, out, cap);
}
