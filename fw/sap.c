/*
 * SAP announcements (RFC 2974) with the AES67 SDP of every active TX stream,
 * to 239.255.255.255:9875.
 *
 * A stream is announced as soon as the box has an address, again every 30 s,
 * and at once when its description changes (address, channels, grandmaster);
 * the old description is deleted first. Nothing is received: RX streams are
 * set up by hand or over AES70.
 */
#include <string.h>
#include "sap.h"
#include "dev.h"
#include "regs.h"
#include "spibone.h"
#include "ethif.h"
#include "hw.h"
#include "lwip/udp.h"

#define SAP_PORT      9875
#define INTERVAL_MS   30000
#define PAYLOAD_TYPE  97
#define SDP_MAX       400

static struct udp_pcb *pcb;
static ip_addr_t sap_group;
static char sdp[SDP_MAX];

static struct {
    uint16_t hash;                  /* message ID of what is announced, 0 = nothing */
    uint32_t origin;                /* our address in that announcement            */
    uint32_t sent;                  /* millis of the last announcement             */
} ann[TX_SLOTS];

static char *origin_line(char *p, uint32_t slot, uint32_t ip)
{
    uint32_t id = ((uint32_t)mac[2] << 24 | (uint32_t)mac[3] << 16 | (uint32_t)mac[4] << 8 | mac[5]) + slot;
    p = put_str(p, "o=- "); p = put_dec(p, id);
    p = put_str(p, " ");    p = put_dec(p, id);
    p = put_str(p, " IN IP4 "); p = put_ipaddr(p, ip);
    return put_str(p, "\r\n");
}

/* Longest result: about 330 characters with a 31 character device name. */
static uint32_t build_sdp(uint32_t slot, uint32_t ip, uint32_t gm_hi, uint32_t gm_lo)
{
    const struct tx_stream *t = &tx_streams[slot];
    uint32_t us = (uint32_t)t->spp * 1000000u / 48000u;
    char *p = put_str(sdp, "v=0\r\n");

    p = origin_line(p, slot, ip);
    p = put_str(p, "s="); p = put_str(p, dev_name); p = put_str(p, " TX "); p = put_dec(p, slot + 1);
    p = put_str(p, "\r\nt=0 0\r\na=clock-domain:PTPv2 0\r\nm=audio "); p = put_dec(p, RTP_PORT);
    p = put_str(p, " RTP/AVP "); p = put_dec(p, PAYLOAD_TYPE);
    p = put_str(p, "\r\nc=IN IP4 "); p = put_ipaddr(p, t->group);
    p = put_str(p, "/32\r\na=rtpmap:"); p = put_dec(p, PAYLOAD_TYPE);
    p = put_str(p, " L24/48000/"); p = put_dec(p, t->n);
    p = put_str(p, "\r\na=ptime:"); p = put_dec(p, us / 1000);
    if (us % 1000) {
        *p++ = '.'; *p++ = (char)('0' + us / 100 % 10); *p++ = (char)('0' + us / 10 % 10); *p++ = (char)('0' + us % 10);
    }
    p = put_str(p, "\r\n");
    if (gm_hi | gm_lo) {
        p = put_str(p, "a=ts-refclk:ptp=IEEE1588-2008:");
        for (int i = 7; i >= 0; i--) {
            p = put_hex2(p, (uint8_t)((i > 3 ? gm_hi : gm_lo) >> (8 * (i & 3))));
            if (i) *p++ = '-';
        }
        p = put_str(p, ":0\r\n");
    }
    p = put_str(p, "a=mediaclk:direct=0\r\n");
    return (uint32_t)(p - sdp);
}

static void send(int del, uint16_t hash, uint32_t origin, uint32_t len)
{
    static const char type[] = "application/sdp";
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)(8 + sizeof type + len), PBUF_RAM);
    uint8_t *b;

    if (!p) return;
    b = p->payload;
    b[0] = del ? 0x24 : 0x20;       /* SAP version 1, IPv4, announce / delete */
    b[1] = 0;                       /* no authentication */
    b[2] = (uint8_t)(hash >> 8);
    b[3] = (uint8_t)hash;
    memcpy(&b[4], &origin, 4);
    memcpy(&b[8], type, sizeof type);
    memcpy(&b[8 + sizeof type], sdp, len);
    udp_sendto(pcb, p, &sap_group, SAP_PORT);
    pbuf_free(p);
}

void sap_init(void)
{
    IP4_ADDR(&sap_group, 239, 255, 255, 255);
    pcb = udp_new();
}

void sap_poll(void)
{
    static uint32_t t;
    uint32_t ip = netif_ip4_addr(&ethif)->addr, gm_hi, gm_lo;

    if (!pcb || millis - t < 1000) return;
    t = millis;
    if (!fpga_ok || !netif_is_link_up(&ethif)) return;
    gm_hi = sb_get(A67_AES67_CSR_PTP_LEADER_ID_HI);
    gm_lo = sb_get(A67_AES67_CSR_PTP_LEADER_ID_LO);

    for (uint32_t s = 0; s < TX_SLOTS; s++) {
        const struct tx_stream *x = &tx_streams[s];
        int want = sap_enabled && ip && x->active && x->group;
        uint32_t len = 0;
        uint16_t hash = 0;

        if (want) {
            uint32_t h = 2166136261u;
            len = build_sdp(s, ip, gm_hi, gm_lo);
            for (uint32_t i = 0; i < len; i++) h = (h ^ (uint8_t)sdp[i]) * 16777619u;
            hash = (uint16_t)(h ^ h >> 16);
            if (!hash) hash = 1;
        }
        if (ann[s].hash && ann[s].hash != hash) {   /* withdraw what no longer holds */
            uint32_t n = (uint32_t)(origin_line(sdp, s, ann[s].origin) - sdp);
            send(1, ann[s].hash, ann[s].origin, n);
            ann[s].hash = 0;
            if (want) len = build_sdp(s, ip, gm_hi, gm_lo);
        }
        if (want && (!ann[s].hash || millis - ann[s].sent >= INTERVAL_MS)) {
            send(0, hash, ip, len);
            ann[s].hash = hash;
            ann[s].origin = ip;
            ann[s].sent = millis;
        }
    }
}
