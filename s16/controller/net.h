#ifndef S16_NET_H
#define S16_NET_H

#include <stdbool.h>
#include <stdint.h>

/* Minimal IPv4 host for the S16 MCU: ARP, ICMP echo, DHCP with RFC 3927
 * link-local fallback, IGMPv2, SAP/SDP announcements of the RTP senders,
 * OCP.1 over UDP (net_app_udp) and an mDNS/DNS-SD responder for _oca._udp
 * (no name probing or conflict resolution; multicast answers only).
 * Frames travel through the FPGA eth_buf; PTP and RTP run in the FPGA.
 * Single foreground caller, no interrupts, no heap. */

enum { NET_MAX_FRAME = 1518, NET_MAX_GROUPS = 4, NET_TX_STREAMS = 2 };

/* Provided by the caller: transmit one Ethernet frame (no FCS, >= 14 bytes,
 * padded by the MAC). False on a bus failure. */
bool net_send(const uint8_t *frame, unsigned len);

/* Provided by the caller. Unicast UDP to our IP on cfg->app_port (OCP.1).
 * Write the reply payload into reply (cap bytes) and return its length,
 * 0 = no reply. net sends it back to the source MAC/IP/port. reply points
 * into net's TX frame, so do not call net_app_send from here. */
unsigned net_app_udp(const uint8_t src_mac[6], uint32_t src_ip, uint16_t src_port,
                     const uint8_t *payload, unsigned len, uint8_t *reply, unsigned cap);

struct net_stream {             /* one announced RTP sender (L24, 48 kHz) */
    uint32_t group;             /* multicast destination, host order; 0 = off */
    uint16_t port;
    uint8_t channels;
    uint8_t first_input;        /* 1-based input number of the first channel */
};

struct net_config {
    uint8_t mac[6];
    char name[24];                      /* NUL-terminated: DHCP hostname, SAP origin */
    uint32_t groups[NET_MAX_GROUPS];    /* IGMP memberships, host order, 0 = unused */
    struct net_stream tx[NET_TX_STREAMS];
    uint8_t ptp_gm[8];                  /* grandmaster identity for SDP, zeros = unknown */
    uint8_t ptp_domain;
    uint16_t app_port;                  /* OCP.1 UDP port and mDNS _oca._udp; 0 = off */
};

/* net keeps the pointer. After changing name, groups, tx, ptp_gm or app_port
 * call net_config_changed(); it re-joins and re-announces (IGMP, SAP, mDNS).
 * seed varies the link-local address choice and DHCP xid between units. */
void net_init(const struct net_config *cfg, uint32_t seed);
void net_config_changed(void);

/* The caller reads min(len, 64) bytes of a received frame (FCS stripped, total
 * length len) into hdr and asks how many bytes net_rx needs (0 = drop, at most
 * NET_MAX_FRAME). It then reads that many and calls net_rx. */
unsigned net_rx_need(const uint8_t *hdr, unsigned len);
void net_rx(const uint8_t *frame, unsigned len, uint32_t now_ms);

/* Call often (at least every 10 ms) with a wrapping millisecond clock. */
void net_poll(uint32_t now_ms, bool link_up);

enum net_ip_source { NET_IP_NONE, NET_IP_DHCP, NET_IP_LINKLOCAL };
uint32_t net_ip(void);                  /* host order, 0 while none */
enum net_ip_source net_ip_source(void);

/* Unsolicited unicast UDP from cfg->app_port (OCP.1 notifications) to a peer
 * the caller learned from net_app_udp. False while no address is bound. */
bool net_app_send(const uint8_t mac[6], uint32_t ip, uint16_t port,
                  const uint8_t *payload, unsigned len);

#endif
