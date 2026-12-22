/* Device state shared by console, SAP and AES70: identity, routing and the
 * stream tables, each with a shadow copy of what is in the FPGA. */
#pragma once
#include <stdint.h>
#include "model.h"                  /* channel layout, table sizes */

#define NET_CHANNELS 32             /* AES67 channels per direction */
#define RTP_PORT  5004
#define DEV_NAME_MAX  32

struct tx_stream {
    uint32_t group;                 /* destination address, network byte order */
    uint8_t  active, n, spp;        /* channels, samples per packet            */
    uint8_t  ch[8];                 /* TX channel of each stream channel       */
};

struct rx_stream {
    uint32_t group;                 /* address the stream is sent to           */
    uint16_t port;
    uint8_t  active, n, delay, spp; /* delay in samples                        */
    uint8_t  ch[8];                 /* RX channel of each stream channel       */
};

extern uint8_t  mac[6];
extern char     dev_model[5];           /* "S32", "DL32", "S16" ..: from the image header */
extern char     dev_name[DEV_NAME_MAX]; /* also the mDNS host name                 */
extern int      fpga_ok;
extern uint8_t  lines_in, lines_out;    /* TDM lines of the bitstream (core_info), at most MAX_LINES; 0 = not read yet */
extern uint8_t  aes50_ports;            /* AES50 cores with control registers (0 with bitstreams before core version 4) */
extern uint8_t  clk_source;             /* audio clock: CLK_AUTO, CLK_AES67, CLK_AES50 + core */
extern uint8_t  routing[MAX_CHANNELS];  /* per destination: 0 = off, else source + 1 */
extern struct tx_stream tx_streams[TX_SLOTS];
extern struct rx_stream rx_streams[RX_SLOTS];
extern uint8_t  ptp_prio[2];        /* priority1, priority2 */
extern uint8_t  sap_enabled;
extern uint8_t  preamp[INPUTS];     /* per input: gain step, | PREAMP_PHANTOM (hw.h) */

void dev_defaults(void);            /* fill the tables after power-up        */
void dev_defaults_aes50(void);      /* after dev_defaults, when the bitstream has an AES50 port: D/A from AES50 RX */
void dev_apply(void);               /* write all of it into a freshly loaded FPGA */
int  routing_set(uint32_t dst, uint32_t src);    /* -1: not in the matrix of this bitstream */
void tx_apply(uint32_t slot);       /* after changing tx_streams[slot]       */
void rx_apply(uint32_t slot);       /* after changing rx_streams[slot]: joins / leaves the group */
void ptp_apply(void);

/* Clock select and AES50 cores of the FPGA (window clkctl, rtl/core/clock_select.vhd
 * and aes50_ctrl_wb.vhd of OpenAudioFPGA) */
#define MAX_AES50       4
#define CLK_AUTO        0u          /* AES67 while its port receives, else the first AES50 port with a link */
#define CLK_AES67       1u
#define CLK_AES50       2u          /* + core */
#define CLKSEL_SELECT   (OA_MEM_CLKCTL + 0x0u)
#define CLKSEL_STATUS   (OA_MEM_CLKCTL + 0x4u)      /* bits 7..0: source in use, 0 = none */
#define AES50_STATUS(k) (OA_MEM_CLKCTL + 0x100u * ((k) + 1u) + 0x4u)   /* bit 0: sync signal good */
int  clk_source_set(uint32_t src);  /* -1: no such source */

/* small text helpers (no libc): all return the new end of the string */
char *put_str(char *p, const char *s);
char *put_dec(char *p, uint32_t v);
char *put_hex2(char *p, uint8_t v);
char *put_ipaddr(char *p, uint32_t a);          /* network byte order */
