/*
 * AES70 transport: OCP.1 server on TCP (lwIP raw API) and the mDNS
 * announcement "_oca._tcp" (host name = device name).
 *
 * The protocol core answers synchronously through a send callback, while
 * lwIP can only take what fits into the TCP send buffer and frees it when
 * the main loop gets ACKs in. Received data therefore waits in its pbufs and
 * is fed to the core a few bytes at a time (at most two commands), only
 * while the send buffer has room for their responses.
 */
#include <string.h>
#include "aes70_net.h"
#include "aes70_model.h"
#include "dev.h"
#include "ethif.h"
#include "hw.h"
#include "lwip/tcp.h"
#include "lwip/apps/mdns.h"

#define FEED         32                             /* bytes per call into the core: < 2 commands */
#define FEED_MAX     512                            /* bytes per connection and main-loop pass    */
#define SND_RESERVE  (2 * AES70_TX_BUF_SIZE)        /* two responses of maximum size              */

struct conn {
    struct tcp_pcb *pcb;
    struct oca_session *s;
    struct pbuf *rx;                /* received, not yet fed to the core */
    int closing;
};

static struct conn conns[AES70_MAX_SESSIONS];
static s8_t mdns_slot = -1;
static char host[DEV_NAME_MAX];

int64_t aes70_now(void)
{
    static uint32_t last, high;
    uint32_t m = millis;
    if (m < last) high++;
    last = m;
    return (int64_t)high << 32 | m;
}

int aes70_net_sessions(void)
{
    int n = 0;
    for (int i = 0; i < AES70_MAX_SESSIONS; i++) n += conns[i].pcb != 0;
    return n;
}

/* ---- TCP ---- */
static int conn_send(struct oca_session *s, const uint8_t *buf, size_t len)
{
    struct conn *c = s->transport;
    if (!c->pcb || tcp_write(c->pcb, buf, (u16_t)len, TCP_WRITE_FLAG_COPY) != ERR_OK) return -1;
    return 0;
}

static void conn_drop(struct conn *c)               /* the pcb is gone or handed back */
{
    if (c->s) aes70_core_session_close(c->s);
    if (c->rx) pbuf_free(c->rx);
    memset(c, 0, sizeof *c);
}

static void conn_close(struct conn *c)
{
    struct tcp_pcb *pcb = c->pcb;
    tcp_arg(pcb, 0); tcp_recv(pcb, 0); tcp_err(pcb, 0);
    if (tcp_close(pcb) != ERR_OK) tcp_abort(pcb);
    conn_drop(c);
}

static err_t on_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    struct conn *c = arg;
    (void)pcb; (void)err;
    if (!p) { c->closing = 1; return ERR_OK; }      /* closed by the controller; done in the poll */
    if (c->rx) pbuf_cat(c->rx, p); else c->rx = p;  /* window opens again as the core consumes it */
    return ERR_OK;
}

static void on_err(void *arg, err_t err)            /* lwIP has freed the pcb already */
{
    struct conn *c = arg;
    (void)err;
    c->pcb = 0;
    conn_drop(c);
}

static err_t on_accept(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || !pcb) return ERR_VAL;
    for (int i = 0; i < AES70_MAX_SESSIONS; i++) {
        struct conn *c = &conns[i];
        if (c->pcb) continue;
        c->s = aes70_core_session_open(conn_send, c, aes70_now());
        if (!c->s) break;
        c->pcb = pcb;
        tcp_arg(pcb, c); tcp_recv(pcb, on_recv); tcp_err(pcb, on_err);
        tcp_nagle_disable(pcb);
        return ERR_OK;
    }
    tcp_abort(pcb);                                 /* all sessions in use */
    return ERR_ABRT;
}

/* ---- mDNS ---- */
static void txt(struct mdns_service *service, void *userdata)
{
    (void)userdata;
    mdns_resp_add_service_txtitem(service, "txtvers=1", 9);
    mdns_resp_add_service_txtitem(service, "protovers=3", 11);  /* AES70-2023 */
}

static void make_host(void)                         /* device name as a DNS label */
{
    char *h = host;
    for (const char *n = dev_name; *n; n++) {
        char c = *n;
        int ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        *h++ = ok ? c : '-';
    }
    *h = 0;
}

void aes70_net_renamed(void)
{
    make_host();
    mdns_resp_rename_netif(&ethif, host);
    if (mdns_slot >= 0) mdns_resp_rename_service(&ethif, (u8_t)mdns_slot, dev_name);
}

/* ---- start, poll ---- */
void aes70_net_start(void)
{
    struct tcp_pcb *l = tcp_new();

    aes70_dev_build();
    if (l && tcp_bind(l, IP_ADDR_ANY, AES70_PORT) == ERR_OK && (l = tcp_listen_with_backlog(l, 2)) != 0)
        tcp_accept(l, on_accept);

    make_host();
    mdns_resp_init();
    mdns_resp_add_netif(&ethif, host);
    mdns_slot = mdns_resp_add_service(&ethif, dev_name, "_oca", DNSSD_PROTO_TCP, AES70_PORT, txt, 0);
}

void aes70_net_poll(void)
{
    static uint32_t tick;
    static uint8_t buf[FEED];

    for (int i = 0; i < AES70_MAX_SESSIONS; i++) {
        struct conn *c = &conns[i];
        uint32_t fed = 0;

        if (!c->pcb) continue;
        /* Feed only while a response is sure to fit: room in the send buffer
         * and free entries in the segment queue. Each pass can add a segment,
         * and a controller that delays its ACKs leaves them queued; a failed
         * tcp_write() would make the core drop the session. */
        while (c->rx && fed < FEED_MAX && !c->closing && !c->s->close_pending
               && tcp_sndbuf(c->pcb) >= SND_RESERVE && tcp_sndqueuelen(c->pcb) < TCP_SND_QUEUELEN / 2) {
            u16_t n = c->rx->tot_len < FEED ? c->rx->tot_len : FEED;
            pbuf_copy_partial(c->rx, buf, n, 0);
            c->rx = pbuf_free_header(c->rx, n);
            tcp_recved(c->pcb, n);
            if (aes70_core_session_input(c->s, buf, n, aes70_now()) < 0) c->closing = 1;   /* protocol error */
            fed += n;
        }
        if (fed) tcp_output(c->pcb);
    }

    if (millis - tick >= 100) {                     /* keep-alive, PropertyChanged */
        tick = millis;
        aes70_core_tick(aes70_now());
        for (int i = 0; i < AES70_MAX_SESSIONS; i++)
            if (conns[i].pcb) tcp_output(conns[i].pcb);
    }
    for (int i = 0; i < AES70_MAX_SESSIONS; i++)
        if (conns[i].pcb && (conns[i].closing || conns[i].s->close_pending)) conn_close(&conns[i]);
}
