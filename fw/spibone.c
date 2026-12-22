/*
 * SPIBone master (LiteX spi_bone, 4-wire, mode 0, MSB first).
 *
 *   write        00 addr32 data32        .. FF* 00
 *   read         01 addr32               .. FF* 01 data32
 *   burst write  02 addr32 count16 data32*count   .. FF* 00
 *   burst read   03 addr32 count16       .. (FF* 01 data32)*count
 *
 * All big-endian. The FPGA samples the bus with its 50 MHz clock and needs
 * SCK <= clk/12; SPI1 runs at 72 MHz / 32 = 2.25 MHz.
 *
 * These are the pins of the stock FPGA bus, but not its protocol: the stock
 * fpga_bus_init()/fpga_read()/fpga_write() of s32hw.c must not be used with
 * this bitstream. PA0 (config flash /CS), PA4 and PC1 stay high.
 */
#include "spibone.h"
#include "board.h"

#define GPIOA_CRL  REG32(0x40010800u)
#define GPIOA_BSRR REG32(0x40010810u)
#define GPIOC_BSRR REG32(0x40011010u)
#define GPIOC_BRR  REG32(0x40011014u)
#define SPI1_CR1   REG16(0x40013000u)
#define SPI1_SR    REG16(0x40013008u)
#define SPI1_DR    REG16(0x4001300Cu)

#define WAIT_BYTES 32               /* answer must start within this many bytes */
#define CHUNK      240              /* words per burst */

uint32_t sb_errors;

static inline void cs(int low) { if (low) GPIOC_BRR = 1; else GPIOC_BSRR = 1; }

static uint8_t xfer(uint8_t b)
{
    while (!(SPI1_SR & 2)) { }      /* TXE  */
    SPI1_DR = b;
    while (!(SPI1_SR & 1)) { }      /* RXNE */
    return (uint8_t)SPI1_DR;
}

static void put32(uint32_t v)
{
    xfer((uint8_t)(v >> 24)); xfer((uint8_t)(v >> 16)); xfer((uint8_t)(v >> 8)); xfer((uint8_t)v);
}

static uint32_t get32(void)
{
    uint32_t v = (uint32_t)xfer(0xFF) << 24;
    v |= (uint32_t)xfer(0xFF) << 16;
    v |= (uint32_t)xfer(0xFF) << 8;
    return v | xfer(0xFF);
}

/* clock FF until the FPGA answers with `code` */
static int wait_for(uint8_t code)
{
    for (int i = 0; i < WAIT_BYTES; i++) {
        uint8_t r = xfer(0xFF);
        if (r == code) return 0;
        if (r != 0xFF) break;
    }
    sb_errors++;
    return -1;
}

static void start(uint8_t cmd, uint32_t addr)
{
    cs(1);
    xfer(cmd);
    put32(addr);
}

static int finish(int r)
{
    cs(0);
    return r;
}

void sb_init(void)
{
    GPIOC_BSRR = 3;                 /* PC0 /CS high, PC1 high */
    GPIOA_BSRR = 0x11;              /* PA0, PA4 high          */
    SPI1_CR1 = 0;
    /* PA5 SCK, PA7 MOSI alternate push-pull; PA6 MISO floating input */
    GPIOA_CRL = (GPIOA_CRL & 0x000FFFFFu) | 0xB4B00000u;
    SPI1_CR1 = 0x0364;              /* master, /32, mode 0, software NSS, enable */
}

int sb_write(uint32_t addr, uint32_t val)
{
    start(0x00, addr);
    put32(val);
    return finish(wait_for(0x00));
}

int sb_read(uint32_t addr, uint32_t *val)
{
    start(0x01, addr);
    int r = wait_for(0x01);
    if (!r) *val = get32();
    return finish(r);
}

uint32_t sb_get(uint32_t addr)
{
    uint32_t v = 0;
    return sb_read(addr, &v) ? 0 : v;
}

static void burst_start(uint8_t cmd, uint32_t addr, uint32_t words)
{
    start(cmd, addr);
    xfer((uint8_t)(words >> 8));
    xfer((uint8_t)words);
}

int sb_write_words(uint32_t addr, const uint32_t *w, uint32_t n)
{
    while (n) {
        uint32_t c = n > CHUNK ? CHUNK : n;
        burst_start(0x02, addr, c);
        for (uint32_t i = 0; i < c; i++) put32(w[i]);
        if (finish(wait_for(0x00))) return -1;
        addr += 4 * c; w += c; n -= c;
    }
    return 0;
}

int sb_read_words(uint32_t addr, uint32_t *w, uint32_t n)
{
    while (n) {
        uint32_t c = n > CHUNK ? CHUNK : n;
        burst_start(0x03, addr, c);
        for (uint32_t i = 0; i < c; i++) {
            if (wait_for(0x01)) return finish(-1);
            w[i] = get32();
        }
        finish(0);
        addr += 4 * c; w += c; n -= c;
    }
    return 0;
}

int sb_write_bytes(uint32_t addr, const uint8_t *b, uint32_t n)
{
    while (n) {
        uint32_t c = n > CHUNK ? CHUNK : n;
        burst_start(0x02, addr, c);
        for (uint32_t i = 0; i < c; i++) put32(b[i]);
        if (finish(wait_for(0x00))) return -1;
        addr += 4 * c; b += c; n -= c;
    }
    return 0;
}

int sb_write_packed(uint32_t addr, const uint8_t *b, uint32_t n)
{
    while (n) {
        uint32_t c = (n + 3) / 4;
        if (c > CHUNK) c = CHUNK;
        burst_start(0x02, addr, c);
        for (uint32_t i = 0; i < c; i++) {
            for (int k = 3; k >= 0; k--)    /* word MSB first = byte 4i+3 first */
                xfer((uint32_t)k < n ? b[k] : 0);
            b += 4;
            n = n > 4 ? n - 4 : 0;
        }
        if (finish(wait_for(0x00))) return -1;
        addr += 4 * c;
    }
    return 0;
}

int sb_read_packed(uint32_t addr, uint8_t *b, uint32_t n)
{
    while (n) {
        uint32_t c = (n + 3) / 4;
        if (c > CHUNK) c = CHUNK;
        burst_start(0x03, addr, c);
        for (uint32_t i = 0; i < c; i++) {
            if (wait_for(0x01)) return finish(-1);
            for (int k = 3; k >= 0; k--) {
                uint8_t v = xfer(0xFF);
                if ((uint32_t)k < n) b[k] = v;
            }
            b += 4;
            n = n > 4 ? n - 4 : 0;
        }
        finish(0);
        addr += 4 * c;
    }
    return 0;
}
