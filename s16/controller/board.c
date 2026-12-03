#include "board.h"

#define REG(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
enum {
    RCC = 0x40021000, FLASH_ACR = 0x40022000, SYST = 0xe000e010u,
    PA = 0x40010800, PB = 0x40010c00, PC = 0x40011000, UART2 = 0x40004400,
    CRL = 0, CRH = 4, IDR = 8, BSRR = 16,
    /* port A */
    FLASH_CS = 1 << 0, PANEL_PA1 = 1 << 1, SCK = 1 << 5, MISO = 1 << 6, MOSI = 1 << 7,
    /* port C */
    FPGA_CS = 1 << 0, SEL1 = 1 << 1, PROG_B = 1 << 13, DONE = 1 << 14,
    /* port B */
    MUTEOFF = 1 << 10,
};

static uint32_t hclk, apb1;
static volatile uint32_t ticks;

static void cfg_pin(uint32_t port, unsigned pin, uint32_t mode)
{
    uint32_t reg = port + (pin < 8 ? CRL : CRH), shift = (pin & 7) * 4;
    REG(reg) = (REG(reg) & ~(15u << shift)) | (mode << shift);
}

static bool wait_set(uint32_t addr, uint32_t mask, uint32_t want)
{
    for (unsigned n = 0; n < 200000; ++n)
        if ((REG(addr) & mask) == want) return true;
    return false;
}

/* Stock clock tree (0x08002168): HSE 12 MHz x6 = 72 MHz, APB1 /2. Falls back
 * to HSI/2 x16 = 64 MHz if the crystal does not start. */
static void clocks(void)
{
    REG(RCC) |= 1 | (1u << 16);                       /* HSION, HSEON */
    bool hse = wait_set(RCC, 1u << 17, 1u << 17);
    wait_set(RCC, 2, 2);
    REG(RCC + 4) &= ~3u;                              /* run from HSI while changing the PLL */
    wait_set(RCC + 4, 0xc, 0);
    REG(RCC) &= ~(1u << 24);
    wait_set(RCC, 1u << 25, 0);
    REG(FLASH_ACR) = 0x32;                            /* prefetch, 2 wait states */
    REG(RCC + 4) = hse ? 0x11c400 : 0x38c400;         /* PLL, ADC /8, APB1 /2 */
    REG(RCC) |= 1u << 24;
    if (!wait_set(RCC, 1u << 25, 1u << 25)) { hclk = 8000000; apb1 = hclk; return; }
    REG(RCC + 4) |= 2;
    wait_set(RCC + 4, 0xc, 8);
    hclk = hse ? 72000000 : 64000000;
    apb1 = hclk / 2;
}

void SysTick_Handler(void)
{
    ++ticks;
    panel_tick();
}

uint32_t board_millis(void) { return ticks; }

void board_delay_ms(uint32_t ms)
{
    uint32_t start = ticks;
    while (ticks - start < ms) {}
}

/* Shared flash/FPGA SPI nets released: the FPGA is the master while loading. */
static void release_bus(void)
{
    REG(PA + BSRR) = FLASH_CS | (SCK << 16) | (MISO << 16) | (MOSI << 16);
    cfg_pin(PA, 0, 8);                                /* flash CS: pull-up only */
    cfg_pin(PA, 5, 8); cfg_pin(PA, 6, 8); cfg_pin(PA, 7, 8);  /* pull-down inputs */
}

static void claim_bus(void)
{
    REG(PA + BSRR) = FLASH_CS | (SCK << 16) | (MOSI << 16);
    cfg_pin(PA, 0, 1);                                /* flash stays deselected */
    cfg_pin(PA, 5, 1); cfg_pin(PA, 7, 1);             /* push-pull, 10 MHz */
}

void board_init(void)
{
    clocks();
    REG(RCC + 0x18) |= (1u << 2) | (1u << 3) | (1u << 4) | 1;  /* IOPA/B/C, AFIO */
    REG(RCC + 0x1c) |= (1u << 14) | (1u << 17);                /* SPI2, USART2 */

    /* Analog outputs stay muted until the application releases them. */
    REG(PB + BSRR) = MUTEOFF << 16;
    cfg_pin(PB, 10, 1);
    REG(PA + BSRR) = PANEL_PA1;                       /* stock ODR 0x13 */
    cfg_pin(PA, 1, 1);
    REG(PC + BSRR) = FPGA_CS | SEL1;
    cfg_pin(PC, 0, 1); cfg_pin(PC, 1, 1);
    REG(PC + BSRR) = DONE << 16;
    cfg_pin(PC, 14, 8);                               /* DONE: pull-down input */

    REG(SYST) = 0;
    REG(SYST + 4) = hclk / 8000 - 1;                  /* HCLK/8, 1 ms */
    REG(SYST + 8) = 0;
    REG(SYST) = 3;
}

bool board_fpga_done(void) { return REG(PC + IDR) & DONE; }

bool board_fpga_boot(void)
{
    if (board_fpga_done()) {                          /* already configured by the loader */
        REG(PC + BSRR) = PROG_B;
        cfg_pin(PC, 13, 2);
        claim_bus();
        return true;
    }
    release_bus();
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        if (attempt) {
            REG(PC + BSRR) = PROG_B << 16;
            board_delay_ms(2);
        }
        REG(PC + BSRR) = PROG_B;
        cfg_pin(PC, 13, 2);
        uint32_t start = ticks;
        while (ticks - start < 4000) {
            if (board_fpga_done()) {
                board_delay_ms(2);
                claim_bus();
                return true;
            }
        }
    }
    return false;
}

/* ~140 ns per half bit at 72 MHz; SPIBone needs SCK <= clk50 / 12. */
#define DELAY() __asm__ volatile (".rept 10\n nop\n .endr" ::: "memory")

static uint8_t xfer(uint8_t out)
{
    uint8_t in = 0;
    for (int bit = 7; bit >= 0; --bit) {
        REG(PA + BSRR) = (out >> bit) & 1 ? MOSI : MOSI << 16;
        DELAY();
        REG(PA + BSRR) = SCK;
        DELAY();
        in = (uint8_t)(in << 1 | !!(REG(PA + IDR) & MISO));
        REG(PA + BSRR) = SCK << 16;
    }
    return in;
}

static void header(uint8_t cmd, uint32_t addr)
{
    REG(PC + BSRR) = FPGA_CS << 16;
    DELAY();
    xfer(cmd);
    for (int s = 24; s >= 0; s -= 8) xfer((uint8_t)(addr >> s));
}

static bool sync(uint8_t want)
{
    for (unsigned n = 0; n < 64; ++n) {
        uint8_t b = xfer(0xff);
        if (b == want) return true;
        if (b != 0xff) return false;
    }
    return false;
}

static uint32_t word(void)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < 4; ++i) v = v << 8 | xfer(0xff);
    return v;
}

static bool end(bool ok)
{
    DELAY();
    REG(PC + BSRR) = FPGA_CS;
    DELAY();
    return ok;
}

bool spibone_read(uint32_t addr, uint32_t *value)
{
    header(0x01, addr);
    if (!sync(0x01)) return end(false);
    *value = word();
    return end(true);
}

bool spibone_write(uint32_t addr, uint32_t value)
{
    header(0x00, addr);
    for (int s = 24; s >= 0; s -= 8) xfer((uint8_t)(value >> s));
    return end(sync(0x00));
}

bool spibone_read_burst(uint32_t addr, uint32_t *words, unsigned count)
{
    if (!count || count > 0xffff) return false;
    header(0x03, addr);
    xfer((uint8_t)(count >> 8));
    xfer((uint8_t)count);
    for (unsigned i = 0; i < count; ++i) {
        if (!sync(0x01)) return end(false);
        words[i] = word();
    }
    return end(true);
}

bool spibone_write_burst(uint32_t addr, const uint32_t *words, unsigned count)
{
    if (!count || count > 0xffff) return false;
    header(0x02, addr);
    xfer((uint8_t)(count >> 8));
    xfer((uint8_t)count);
    for (unsigned i = 0; i < count; ++i)
        for (int s = 24; s >= 0; s -= 8) xfer((uint8_t)(words[i] >> s));
    return end(sync(0x00));
}

bool board_uart_send(const uint8_t *bytes, unsigned len)
{
    static bool started;
    if (!started) {
        REG(UART2 + 8) = (apb1 + 19200) / 38400;
        REG(UART2 + 0xc) = 0x2008;                    /* UE | TE, 8N1 */
        cfg_pin(PA, 2, 0xa);                          /* U2TX: AF push-pull, 2 MHz */
        started = true;
    }
    for (unsigned i = 0; i < len; ++i) {
        if (!wait_set(UART2, 0x80, 0x80)) return false;   /* TXE */
        REG(UART2 + 4) = bytes[i];
    }
    return wait_set(UART2, 0x40, 0x40);               /* TC */
}

void board_unmute(bool on)
{
    REG(PB + BSRR) = on ? MUTEOFF : MUTEOFF << 16;
}

uint32_t board_uid(void)
{
    return REG(0x1ffff7e8) ^ REG(0x1ffff7ec) * 2654435761u ^ REG(0x1ffff7f0) * 40503u;
}
