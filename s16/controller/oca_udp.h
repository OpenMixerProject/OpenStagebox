#ifndef S16_OCA_UDP_H
#define S16_OCA_UDP_H

#include "../firmware/board-control/s16_packet.h"
#include "oca_wire.h"

/* Narrow OCP.1 unicast profile: one KeepAlive or one CommandRrq per UDP
 * datagram, including the 0x3b sync byte. No batching, command-without-reply,
 * or session timers. EV1 Normal subscriptions to 1e1 use the same endpoint,
 * never a caller-supplied destination. Response payload fits IPv4 MTU 1500.
 * Untagged Ethernet II only, no IPv4 options or fragments, valid IP header
 * checksum and nonzero valid UDP checksum required. Provision dedicated ports
 * other than 0/319/320; no ARP, DNS-SD, DHCP, or endpoint auto-learning here.
 * AES70.js efcb8343: src/OCP1/encode_message.js, src/controller/{abstract_udp_connection,
 * client_connection}.js: retries resend the command with its original handle.
 * Use one outstanding command, batch=0, strictly increasing unsigned handles
 * without wrap. Exact retry of the last command replays its original result;
 * conflicting/older handles are silent. KeepAlive never resets replay state.
 * These are profile restrictions, not general AES70 handle semantics. */
#define S16_OCA_UDP_REQUEST_MAX (48u + S16_OCA_CONTEXT_MAX)
#define S16_OCA_UDP_PAYLOAD_MAX 1472u

/* One serialized, caller-owned context per provisioned controller endpoint.
 * Zero-initialize in static storage; configure both unicast IPv4 addresses
 * (numeric 192.0.2.1 = 0xc0000201) and UDP ports. Use on a trusted isolated
 * link: address filtering is not authentication. Do NOT reset replay state
 * on network input, timeout, or TX failure. On restart/handle exhaustion use
 * a fresh peer endpoint so delayed datagrams from the old session cannot run. */
struct s16_oca_udp {
    uint8_t mac[6];
    uint32_t ip, peer_ip;
    uint16_t port, peer_port;
    /* Private replay state, including exact error responses. */
    uint16_t request_len, response_len;
    uint8_t request[S16_OCA_UDP_REQUEST_MAX], response[S16_OCA_UDP_PAYLOAD_MAX];
    struct s16_oca_session session;
    uint8_t event_mac[6], event_port; /* link return path pinned by first successful add */
};

/* The arbiter passes an already received, FCS-free frame; never receives,
 * discards, sends or acknowledges mailbox events here. false: declined,
 * continue demux (including PTP). true: addressed datagram consumed, possibly
 * silently rejected. *reply_len is zero unless there is a reply. Pass a
 * distinct S16_PACKET_MAX-byte reply buffer (no overlap with frame/context).
 * Arbiter may s16_packet_send(bus, reply, *reply_len, ingress_port), staging
 * or retrying busy TX itself. Adapter supplies min-frame padding and FCS. */
bool s16_oca_udp_dispatch(struct s16_oca_udp *, const uint8_t *frame, size_t len,
                          unsigned ingress_port, uint8_t *reply, size_t cap,
                          size_t *reply_len);

/* Call only with a free reply buffer. true: one event is now staged; retain
 * those bytes and *port until TX succeeds. false: *len=0, port unchanged. */
bool s16_oca_udp_event(struct s16_oca_udp *, uint8_t *reply, size_t cap,
                       size_t *len, unsigned *port);

#endif
