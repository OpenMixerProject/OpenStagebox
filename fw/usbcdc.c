/*
 * Second console on the USB port: CDC-ACM ("virtual COM port", ttyACM on
 * Linux, usbser on Windows, no driver needed).
 *
 * Optional: an app adds $(COMMON)/usbcdc.c to SRCS and calls usb_init()
 * after systick_init(). board.c then mirrors con_putc() to USB and
 * con_getc_nb() also returns what arrives there.
 *
 * Hardware, from the bootloader dump (dump/region_08000000.bin):
 *   - USB device peripheral at 0x40005C00, packet memory at 0x40006000 with
 *     one 16-bit word per 32-bit address (as STM32F103). 48 MHz from the
 *     72 MHz PLL / 1.5, clock already enabled in board.c.
 *   - PA10 high switches the D+ pull-up on (0x080007ba; off at 0x080007ec).
 *   - PA9 senses VBUS: the bootloader reads it at power-on (0x0800163c) and
 *     stays in the updater while it is high. With the cable plugged in at
 *     power-on this console therefore only appears after the updater got its
 *     finish command (`s32flash.py start`), or plug the cable in afterwards.
 *
 * Output is only queued while the host has the port open (DTR) and is
 * dropped when the queue is full: the console never waits for USB.
 */
#include "board.h"

#define USB(o)      REG16(0x40005C00u + (o))
#define EPR(n)      USB(4u * (n))
#define CNTR        USB(0x40)
#define ISTR        USB(0x44)
#define DADDR       USB(0x4C)
#define BTABLE      USB(0x50)
#define PMA(o)      REG16(0x40006000u + 2u * (o))   /* o = byte offset, even */

#define NVIC_ISER0  REG32(0xE000E100u)
#define NVIC_ICER0  REG32(0xE000E180u)
#define NVIC_IPR(n) (*(volatile uint8_t *)(0xE000E400u + (n)))
#define USB_IRQ     20u
#define GPIOA_BSRR  REG32(0x40010810u)

/* endpoint register: bits 15/7 CTR (write 0 clears), 14/6 DTOG and 13:12 /
 * 5:4 STAT (write 1 toggles), the rest plain read/write */
#define EP_CTR_RX   0x8000u
#define EP_CTR_TX   0x0080u
#define EP_SETUP    0x0800u
#define EP_KEEP     0x070Fu             /* type, kind, address */
#define EP_CONTROL  0x0200u
#define EP_INTR     0x0600u
#define RX_STALL    0x1000u
#define RX_VALID    0x3000u
#define TX_STALL    0x0010u
#define TX_NAK      0x0020u
#define TX_VALID    0x0030u

/* packet memory: buffer table (4 endpoints x 8 bytes), then the buffers */
#define BT_TX_ADDR(n)  PMA(8u * (n))
#define BT_TX_COUNT(n) PMA(8u * (n) + 2u)
#define BT_RX_ADDR(n)  PMA(8u * (n) + 4u)
#define BT_RX_COUNT(n) PMA(8u * (n) + 6u)
#define BUF_EP0_TX  0x020u
#define BUF_EP0_RX  0x060u
#define BUF_EP1_TX  0x0A0u              /* bulk IN: console output */
#define BUF_EP2_RX  0x0E0u              /* bulk OUT: console input */
#define BUF_EP3_TX  0x120u              /* interrupt IN, never sent */
#define RX_64       0x8400u             /* count field: 2 blocks of 32 bytes */

/* 1209:0001 is the pid.codes ID for private testing */
static const uint8_t dev_desc[18] = {
    18, 1, 0x00, 0x02, 2, 0, 0, 64, 0x09, 0x12, 0x01, 0x00, 0x00, 0x01, 1, 2, 0, 1
};
static const uint8_t cfg_desc[67] = {
    9, 2, 67, 0, 2, 1, 0, 0xC0, 0,              /* self powered */
    9, 4, 0, 0, 1, 2, 2, 1, 0,                  /* interface 0: CDC ACM */
    5, 0x24, 0, 0x10, 0x01,
    5, 0x24, 1, 0, 1,
    4, 0x24, 2, 2,
    5, 0x24, 6, 0, 1,
    7, 5, 0x83, 3, 8, 0, 16,
    9, 4, 1, 0, 2, 10, 0, 0, 0,                 /* interface 1: data */
    7, 5, 0x02, 2, 64, 0, 0,
    7, 5, 0x81, 2, 64, 0, 0
};
static const char *const strings[] = { "OpenStagebox", "OpenStagebox console" };

static uint8_t line_coding[7] = { 0x00, 0x96, 0, 0, 0, 0, 8 };   /* 38400 8N1 */
static uint8_t ep0_buf[64];
static const uint8_t *ep0_p;
static uint16_t ep0_n;
static uint8_t ep0_more, ep0_out, ep0_out_req, new_addr, config;

static uint8_t txq[256], rxq[128];
static volatile uint16_t tx_w, tx_r, rx_w, rx_r;
static volatile uint8_t tx_busy, rx_held, dtr;

static void ep_set(uint32_t n, uint16_t mask, uint16_t val)
{
    uint16_t r = EPR(n);
    EPR(n) = (uint16_t)((r & EP_KEEP) | EP_CTR_RX | EP_CTR_TX | ((r ^ val) & mask));
}

static void ep_config(uint32_t n, uint16_t type, uint16_t stat)
{
    EPR(n) = (uint16_t)(type | n | ((EPR(n) ^ stat) & 0x7070u));
}

static void pma_write(uint32_t off, const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i += 2)
        PMA(off + i) = (uint16_t)(p[i] | (i + 1 < n ? p[i + 1] << 8 : 0));
}

static void pma_read(uint32_t off, uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i += 2) {
        uint16_t w = PMA(off + i);
        p[i] = (uint8_t)w;
        if (i + 1 < n) p[i + 1] = (uint8_t)(w >> 8);
    }
}

/* ------------------------------------------------------------ console */
static void tx_kick(void)                   /* USB interrupt masked */
{
    uint8_t b[64];
    uint32_t n = 0;

    if (!config || tx_busy) return;
    /* at most 63 bytes: a short packet ends the transfer, no ZLP needed */
    while (n < 63 && tx_r != tx_w) { b[n++] = txq[tx_r]; tx_r = (tx_r + 1) & 255; }
    if (!n) return;
    pma_write(BUF_EP1_TX, b, n);
    BT_TX_COUNT(1) = (uint16_t)n;
    tx_busy = 1;
    ep_set(1, TX_VALID, TX_VALID);
}

static void rx_arm(void)                    /* USB interrupt masked */
{
    rx_held = (uint8_t)(127 - ((rx_w - rx_r) & 127) < 64);
    if (!rx_held) ep_set(2, RX_VALID, RX_VALID);
}

void usb_putc(char c)
{
    uint16_t next = (tx_w + 1) & 255;

    if (!dtr || next == tx_r) return;
    txq[tx_w] = (uint8_t)c;
    tx_w = next;
    if (!tx_busy) {
        NVIC_ICER0 = 1u << USB_IRQ;
        tx_kick();
        NVIC_ISER0 = 1u << USB_IRQ;
    }
}

int usb_getc(void)
{
    int c;

    if (rx_r == rx_w) return -1;
    c = rxq[rx_r];
    rx_r = (rx_r + 1) & 127;
    if (rx_held) {
        NVIC_ICER0 = 1u << USB_IRQ;
        if (rx_held) rx_arm();
        NVIC_ISER0 = 1u << USB_IRQ;
    }
    return c;
}

/* --------------------------------------------------------- endpoint 0 */
static void ep0_send(void)
{
    uint32_t n = ep0_n < 64 ? ep0_n : 64;

    pma_write(BUF_EP0_TX, ep0_p, n);
    BT_TX_COUNT(0) = (uint16_t)n;
    ep0_p += n;
    ep0_n = (uint16_t)(ep0_n - n);
    ep0_more = (n == 64);                   /* a full packet needs a successor */
    ep_set(0, RX_VALID | TX_VALID, RX_VALID | TX_VALID);
}

static void set_config(uint8_t c)
{
    config = c;
    tx_busy = 0;
    if (!c) {
        ep_config(1, 0, 0); ep_config(2, 0, 0); ep_config(3, 0, 0);
        return;
    }
    ep_config(1, 0, TX_NAK);
    ep_config(2, 0, 0);
    ep_config(3, EP_INTR, TX_NAK);
    rx_arm();
    tx_kick();
}

static void setup(const uint8_t *s)
{
    uint8_t req = s[1];
    uint16_t val = (uint16_t)(s[2] | s[3] << 8), len = (uint16_t)(s[6] | s[7] << 8);
    const uint8_t *d = ep0_buf;
    uint16_t n = 0;
    int ok = 1;

    ep0_out = 0;
    if ((s[0] & 0x60) == 0x00) {            /* standard */
        switch (req) {
        case 0: ep0_buf[0] = (s[0] & 0x1F) == 0; ep0_buf[1] = 0; n = 2; break;   /* GET_STATUS: self powered */
        case 1: case 3: case 11: break;     /* CLEAR/SET_FEATURE, SET_INTERFACE */
        case 5: new_addr = (uint8_t)(0x80 | (val & 0x7F)); break;
        case 6:
            if (val == 0x0100) { d = dev_desc; n = sizeof dev_desc; }
            else if (val == 0x0200) { d = cfg_desc; n = sizeof cfg_desc; }
            else if (val == 0x0300) { ep0_buf[0] = 4; ep0_buf[1] = 3; ep0_buf[2] = 0x09; ep0_buf[3] = 0x04; n = 4; }
            else if (val == 0x0301 || val == 0x0302) {
                const char *t = strings[val - 0x0301];
                for (n = 2; *t; t++) { ep0_buf[n++] = (uint8_t)*t; ep0_buf[n++] = 0; }
                ep0_buf[0] = (uint8_t)n; ep0_buf[1] = 3;
            }
            else ok = 0;
            break;
        case 8: ep0_buf[0] = config; n = 1; break;
        case 9: set_config((uint8_t)val); break;
        case 10: ep0_buf[0] = 0; n = 1; break;
        default: ok = 0;
        }
    } else if ((s[0] & 0x60) == 0x20) {     /* CDC class */
        switch (req) {
        case 0x20: break;                   /* SET_LINE_CODING: data follows */
        case 0x21: d = line_coding; n = sizeof line_coding; break;
        case 0x22:                          /* SET_CONTROL_LINE_STATE */
            dtr = val & 1;
            if (!dtr) tx_r = tx_w;          /* port closed: forget old output */
            break;
        case 0x23: break;                   /* SEND_BREAK */
        default: ok = 0;
        }
    } else ok = 0;

    if (!ok) { ep_set(0, 0x3030, RX_STALL | TX_STALL); return; }
    if (s[0] & 0x80) {                      /* data to the host */
        ep0_p = d; ep0_n = n < len ? n : len;
        ep0_send();
    } else if (len) {                       /* data from the host, then status */
        ep0_out = 1; ep0_out_req = req;
        ep_set(0, RX_VALID, RX_VALID);
    } else {                                /* status only */
        ep0_n = 0;
        ep0_send();
    }
}

static void ep0_event(uint16_t r)
{
    uint8_t b[8];

    if (r & EP_CTR_TX) {
        EPR(0) = (uint16_t)((EPR(0) & EP_KEEP) | EP_CTR_RX);
        if (new_addr) { DADDR = new_addr; new_addr = 0; }
        if (ep0_more) ep0_send();
    }
    if (r & EP_CTR_RX) {
        if (r & EP_SETUP) {
            pma_read(BUF_EP0_RX, b, 8);
            EPR(0) = (uint16_t)((EPR(0) & EP_KEEP) | EP_CTR_TX);
            ep0_more = 0;
            setup(b);
        } else {
            EPR(0) = (uint16_t)((EPR(0) & EP_KEEP) | EP_CTR_TX);
            if (ep0_out) {
                if (ep0_out_req == 0x20) pma_read(BUF_EP0_RX, line_coding, sizeof line_coding);
                ep0_out = 0;
                ep0_n = 0;
                ep0_send();                 /* status */
            } else {
                ep_set(0, RX_VALID, RX_VALID);
            }
        }
    }
}

static void bus_reset(void)
{
    BTABLE = 0;
    BT_TX_ADDR(0) = BUF_EP0_TX;
    BT_RX_ADDR(0) = BUF_EP0_RX; BT_RX_COUNT(0) = RX_64;
    BT_TX_ADDR(1) = BUF_EP1_TX;
    BT_RX_ADDR(2) = BUF_EP2_RX; BT_RX_COUNT(2) = RX_64;
    BT_TX_ADDR(3) = BUF_EP3_TX;
    config = 0; dtr = 0; tx_busy = 0; rx_held = 0; new_addr = 0; ep0_more = 0; ep0_out = 0;
    tx_r = tx_w;
    rx_r = rx_w;
    ep_config(0, EP_CONTROL, RX_VALID | TX_NAK);
    DADDR = 0x80;                           /* enabled, address 0 */
}

void USB_LP_IRQHandler(void)
{
    uint16_t is, r;
    uint8_t b[64];

    while ((is = ISTR) & 0x8400u) {
        if (is & 0x0400u) {                 /* bus reset */
            ISTR = (uint16_t)~0x0400u;
            bus_reset();
            continue;
        }
        r = EPR(is & 15);
        switch (is & 15) {
        case 0:
            ep0_event(r);
            break;
        case 1:
            EPR(1) = (uint16_t)((r & EP_KEEP) | EP_CTR_RX);
            tx_busy = 0;
            tx_kick();
            break;
        case 2: {
            uint32_t n = BT_RX_COUNT(2) & 0x3FFu;
            if (n > 64) n = 64;
            pma_read(BUF_EP2_RX, b, n);
            for (uint32_t i = 0; i < n; i++) { rxq[rx_w] = b[i]; rx_w = (rx_w + 1) & 127; }
            EPR(2) = (uint16_t)((r & EP_KEEP) | EP_CTR_TX);
            rx_arm();
            break;
        }
        default:
            EPR(is & 15) = (uint16_t)(r & EP_KEEP);
        }
    }
}

void usb_init(void)
{
    CNTR = 0x0001;                          /* power up, hold in reset */
    for (volatile int i = 0; i < 200; i++) { }
    CNTR = 0;
    ISTR = 0;
    bus_reset();
    CNTR = 0x8400;                          /* interrupts: transfer, bus reset */
    NVIC_IPR(USB_IRQ) = 0x80;
    NVIC_ISER0 = 1u << USB_IRQ;
    GPIOA_BSRR = 1u << 10;                  /* D+ pull-up on */
}
