#ifndef S16_OCA_UDP_H
#define S16_OCA_UDP_H

#include <stdbool.h>
#include "oca_wire.h"

/* Narrow OCP.1 UDP profile on top of net.c: one KeepAlive or one CommandRrq
 * per datagram, including the 0x3b sync byte. No batching or session timers.
 * One controller at a time: a CommandRrq from another endpoint takes the
 * session over (replay state and subscriptions start fresh). EV1 Normal
 * notifications go to that endpoint. Use on a trusted link: the endpoint
 * check is not authentication.
 * AES70.js efcb8343: retries resend the command with its original handle.
 * Use one outstanding command and strictly increasing handles. An exact retry
 * of the last command replays its original result; conflicting or older
 * handles are silent. KeepAlive never resets replay state. */
#define S16_OCA_UDP_REQUEST_MAX (48u + S16_OCA_CONTEXT_MAX)
#define S16_OCA_UDP_PAYLOAD_MAX 1472u

struct s16_oca_udp {
    uint8_t peer_mac[6];
    uint32_t peer_ip;
    uint16_t peer_port;
    /* Private replay state, including exact error responses. */
    uint16_t request_len, response_len;
    uint8_t request[S16_OCA_UDP_REQUEST_MAX], response[S16_OCA_UDP_PAYLOAD_MAX];
    struct s16_oca_session session;
};

/* UDP payload from mac/ip/port. Returns the reply payload length in out, 0 =
 * no reply. out must not overlap p; cap below S16_OCA_UDP_PAYLOAD_MAX can
 * drop large replies. */
size_t s16_oca_udp_request(struct s16_oca_udp *, const uint8_t mac[6], uint32_t ip,
                           uint16_t port, const uint8_t *p, size_t n,
                           uint8_t *out, size_t cap);

/* At most one pending notification for the session's endpoint; 0 = none. */
size_t s16_oca_udp_event(struct s16_oca_udp *, uint8_t *out, size_t cap);

#endif
