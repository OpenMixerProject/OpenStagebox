#ifndef S16_OCA_DISCOVERY_H
#define S16_OCA_DISCOVERY_H

#include "oca_udp.h"

/* Query-only DNS-SD and ARP for one fixed S16 on one isolated Ethernet /24.
 * No startup, clock/tick, probing, conflict defense, announcement, goodbye,
 * delayed/multipacket response or multicast rate limiting. Reserve s16.local
 * and S16._oca._udp.local on that link. No IPv6, IP options/fragments, VLANs
 * or routing. Provision the device's numeric OcaVersion for TXT protovers;
 * this is not the object class version. Never learns a peer or changes ACLs.
 *
 * Same receive arbiter contract as s16_oca_udp_dispatch: distinct FCS-free
 * RX/TX buffers (recommend S16_PACKET_MAX each); false = continue demux,
 * true = consumed. Send nonempty reply on ingress_port via the mailbox (it
 * supplies padding/FCS). Does not perform I/O. Enable reception of broadcast,
 * local unicast, and 01:00:5e:00:00:fb. Reserve UDP/5353 for discovery.
 */
bool s16_oca_discovery_dispatch(const struct s16_oca_udp *board, uint16_t oca_version,
                                const uint8_t *frame, size_t len, unsigned ingress_port,
                                uint8_t *reply, size_t cap, size_t *reply_len);

#endif
