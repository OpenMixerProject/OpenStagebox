/* lwIP configuration: no OS, IPv4 only. Sized for the 48 KB of RAM of the
 * S32 / DL32; the S16 (MODEL_S16, 20 KB) gets smaller pools and TCP windows.
 * Measured on an S32 with a controller connected (`mem`): heap 1.4 KB, 3 pool
 * buffers. */
#pragma once

#define NO_SYS                      1
#define SYS_LIGHTWEIGHT_PROT        0     /* everything runs in the main loop */
#define LWIP_SOCKET                 0
#define LWIP_NETCONN                0
#define LWIP_STATS                  1     /* heap and pool high-water marks only (`mem`) */
#define MEM_STATS                   1
#define MEMP_STATS                  1
#define LINK_STATS                  0
#define ETHARP_STATS                0
#define IP_STATS                    0
#define IPFRAG_STATS                0
#define ICMP_STATS                  0
#define IGMP_STATS                  0
#define UDP_STATS                   0
#define TCP_STATS                   0
#define SYS_STATS                   0
#define LWIP_STATS_DISPLAY          0
#define LWIP_SINGLE_NETIF           1

#define MEM_ALIGNMENT               4
#ifdef MODEL_S16
#define MEM_SIZE                    (4 * 1024)
#define PBUF_POOL_SIZE              7     /* one full frame + what AES70 holds (TCP_WND) */
#define TCP_MSS                     536
#define MEMP_NUM_TCP_PCB            2
#else
#define MEM_SIZE                    (10 * 1024)
#define PBUF_POOL_SIZE              12
#define TCP_MSS                     1460
#define MEMP_NUM_TCP_PCB            3
#endif
#define MEMP_NUM_TCP_SEG            16    /* = TCP_SND_QUEUELEN */
#define MEMP_NUM_PBUF               8
#define MEMP_NUM_UDP_PCB            5     /* DHCP, mDNS, SAP */
#define PBUF_POOL_BUFSIZE           384   /* RX frames chain: 4 buffers for 1514 bytes */

#define LWIP_IPV4                   1
#define LWIP_IPV6                   0
#define LWIP_TCP                    1     /* AES70 */
#define TCP_WND                     (2 * TCP_MSS)
#define TCP_SND_BUF                 (4 * TCP_MSS) /* > 2 x AES70_TX_BUF_SIZE, see aes70_net.c */
#define TCP_QUEUE_OOSEQ             0
#define MEMP_NUM_TCP_PCB_LISTEN     1
#define LWIP_UDP                    1
#define LWIP_RAW                    0
#define LWIP_ICMP                   1
#define LWIP_ARP                    1
#define ARP_TABLE_SIZE              6
#define ARP_QUEUEING                0
#define IP_REASSEMBLY               0
#define IP_FRAG                     0

#define LWIP_DHCP                   1
#define LWIP_DHCP_DOES_ACD_CHECK    0
#define LWIP_AUTOIP                 1     /* 169.254.x.y while no DHCP server answers */
#define LWIP_DHCP_AUTOIP_COOP       1
#define LWIP_DHCP_AUTOIP_COOP_TRIES 3
#define LWIP_IGMP                   1

#define LWIP_NETIF_HOSTNAME         1
#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_EXT_STATUS_CALLBACK 1   /* mDNS follows address and link changes */

#define LWIP_MDNS_RESPONDER         1
#define MDNS_MAX_SERVICES           1
#define MDNS_MAX_STORED_PKTS        1
#define LWIP_MDNS_SEARCH            0
#define LWIP_NUM_NETIF_CLIENT_DATA  1
#define MEMP_NUM_SYS_TIMEOUT        (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 8)
