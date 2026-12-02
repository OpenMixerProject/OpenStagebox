/*
 * lwIP network interface on the Ethernet buffer of the AES67 core.
 *
 * The FPGA handles audio and PTP itself and hands every other frame to the
 * host through a small FIFO of packet buffers on the control bus:
 *
 *   RX  eth_buf_rx_head: bit 31 = frame waiting, bits 10..0 = length
 *       including the 4-byte FCS; frame at MEM_ETH_BUF (4 bytes per word);
 *       writing eth_buf_rx_pop releases it.
 *   TX  frame to MEM_ETH_BUF + 0x2000, length to eth_buf_tx_send;
 *       status.eth_tx_done when the MAC has sent it.
 *
 * No interrupt line from the FPGA to the MCU is known on this board, so the
 * main loop polls rx_head.
 */
#include <string.h>
#include "ethif.h"
#include "lwip/init.h"
#include "lwip/etharp.h"
#include "lwip/dhcp.h"
#include "lwip/igmp.h"
#include "lwip/timeouts.h"
#include "netif/ethernet.h"
#include "regs.h"
#include "spibone.h"
#include "hw.h"

#define ETH_RX_MEM  A67_MEM_ETH_BUF
#define ETH_TX_MEM  (A67_MEM_ETH_BUF + 0x2000u)
#define STATUS_LINK    (1u << 4)
#define STATUS_TX_DONE (1u << 7)
#define MAX_FRAME   1514
#define RX_PER_POLL 4               /* frames per main-loop pass */

struct netif ethif;
uint32_t eth_rx_frames, eth_rx_dropped, eth_tx_frames, eth_tx_errors;

static uint8_t frame[MAX_FRAME + 2];
static int tx_started;
static uint32_t link_t;

static err_t link_output(struct netif *nif, struct pbuf *p)
{
    (void)nif;
    uint32_t len = p->tot_len;
    if (len > MAX_FRAME) { eth_tx_errors++; return ERR_IF; }

    /* tx_done is low until the first transmit, so only wait after one */
    if (tx_started) {
        uint32_t t0 = millis, st = 0;
        while (!(sb_read(A67_AES67_CSR_STATUS, &st) == 0 && (st & STATUS_TX_DONE)))
            if (millis - t0 > 20) { eth_tx_errors++; break; }
    }
    pbuf_copy_partial(p, frame, (u16_t)len, 0);
    if (len < 60) { memset(frame + len, 0, 60 - len); len = 60; }
    if (sb_write_packed(ETH_TX_MEM, frame, len) || sb_write(A67_ETH_BUF_TX_SEND, len)) {
        eth_tx_errors++;
        return ERR_IF;
    }
    tx_started = 1;
    eth_tx_frames++;
    return ERR_OK;
}

static err_t igmp_filter(struct netif *nif, const ip4_addr_t *group, enum netif_mac_filter_action a)
{
    (void)nif; (void)group; (void)a;    /* the FPGA does not filter by MAC */
    return ERR_OK;
}

static err_t if_init(struct netif *nif)
{
    nif->name[0] = 'e'; nif->name[1] = 'n';
    nif->hostname = "openstagebox";
    nif->mtu = 1500;
    nif->hwaddr_len = 6;
    nif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;
    nif->output = etharp_output;
    nif->linkoutput = link_output;
    nif->igmp_mac_filter = igmp_filter;
    return ERR_OK;
}

void ethif_start(const uint8_t mac[6])
{
    lwip_init();
    memcpy(ethif.hwaddr, mac, 6);
    netif_add(&ethif, 0, 0, 0, 0, if_init, ethernet_input);
    netif_set_default(&ethif);
    netif_set_up(&ethif);
    dhcp_start(&ethif);
}

void ethif_fpga_restarted(void)
{
    tx_started = 0;
    netif_set_link_down(&ethif);        /* link poll brings it up again -> DHCP renew */
}

static void rx_one(uint32_t head)
{
    uint32_t len = (head & 0x7FFu) - 4;             /* strip the FCS */
    struct pbuf *p = 0;

    if (len >= 14 && len <= MAX_FRAME && sb_read_packed(ETH_RX_MEM, frame, len) == 0) {
        p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
        if (p) pbuf_take(p, frame, (u16_t)len);
    }
    sb_write(A67_ETH_BUF_RX_POP, 1);
    if (!p) { eth_rx_dropped++; return; }
    eth_rx_frames++;
    if (ethif.input(p, &ethif) != ERR_OK) pbuf_free(p);
}

void ethif_poll(void)
{
    for (int i = 0; i < RX_PER_POLL; i++) {
        uint32_t head;
        if (sb_read(A67_ETH_BUF_RX_HEAD, &head) || !(head & 0x80000000u)) break;
        rx_one(head);
    }

    if (millis - link_t >= 250) {
        uint32_t st;
        link_t = millis;
        if (sb_read(A67_AES67_CSR_STATUS, &st) == 0) {
            int up = (st & STATUS_LINK) != 0;
            if (up && !netif_is_link_up(&ethif)) netif_set_link_up(&ethif);
            if (!up && netif_is_link_up(&ethif)) netif_set_link_down(&ethif);
        }
    }
    sys_check_timeouts();
}
