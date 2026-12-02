/* lwIP network interface on the Ethernet buffer of the AES67 core. */
#pragma once
#include "lwip/netif.h"

extern struct netif ethif;
extern uint32_t eth_rx_frames, eth_rx_dropped, eth_tx_frames, eth_tx_errors;

void ethif_start(const uint8_t mac[6]);   /* lwIP init, add interface, DHCP */
void ethif_poll(void);                    /* call from the main loop        */
void ethif_fpga_restarted(void);          /* after an FPGA reload           */
