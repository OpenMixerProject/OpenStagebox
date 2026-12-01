#include "p0aja_io.h"

/* STM32F103RB registers: RM0008. Board handoff: README.md.
 * No SPI transfers, flash commands, PROG_B, PC1 strobes or unmute. */
#define REG(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
enum {
    RCC = 0x40021000, AFIO = 0x40010000, PA = 0x40010800, PC = 0x40011000,
    UART = 0x40004400, SYST = 0xe000e010u,
    CRL = 0, CRH = 4, IDR = 8, BSRR = 16, LCKR = 24,
    CS = 1, TX = 4, CLK = 32, MISO = 64, MOSI = 128, DONE = 1 << 14,
    SELECTS = 3, UART_EN = 1 << 17, TXE = 128, TC = 64,
};
static uint32_t ticks_per_ms, last_tick, fraction, elapsed_ms, uart_div;
static bool acquired, uart_started, uart_needs_idle;

/* Do not switch clocks inherited from the loader. P0AJA Q1 = 12 MHz,
 * internal HSI nominally 8 MHz. Reject a switch in progress, bypassed HSE,
 * out-of-spec clocks and divisors that cannot give whole SysTick ticks/ms. */
static bool clocks(void)
{
    uint32_t cfg = REG(RCC + 4), cr = REG(RCC), src = cfg & 3;
    if (src != ((cfg >> 2) & 3) || src == 3) return false;
    bool hse = src == 1 || (src == 2 && (cfg & (1u << 16)));
    if (hse ? (!(cr & (1u << 17)) || (cr & (1u << 18))) : !(cr & 2)) return false;
    uint32_t hz = hse ? 12000000 : 8000000;
    if (src == 2) {
        if (!(cr & (1u << 25))) return false;
        if (!hse || (cfg & (1u << 17))) hz /= 2;
        unsigned mul = ((cfg >> 18) & 15) + 2;
        hz *= mul < 16 ? mul : 16;
    }
    if (hz > 72000000) return false;
    static const uint8_t ahb_shifts[] = {1,2,3,4,6,7,8,9};
    unsigned hpre = (cfg >> 4) & 15, ppre = (cfg >> 8) & 7;
    if (hpre >= 8) hz >>= ahb_shifts[hpre - 8];
    uint32_t apb = ppre < 4 ? hz : hz >> (ppre - 3);
    if (!hz || hz % 8000 || apb > 36000000) return false;
    uart_div = (apb + 19200) / 38400;
    /* 16x oversampling and <=1% nominal baud error. */
    uint32_t actual = 38400 * uart_div;
    if (uart_div < 16 || (actual > apb ? actual-apb : apb-actual) > apb/100) return false;
    ticks_per_ms = hz / 8000;
    return true;
}

uint32_t p0aja_millis(void)
{
    if (!ticks_per_ms) return 0;
    uint32_t now = REG(SYST + 8), delta = (last_tick - now) & 0xffffffu;
    last_tick = now;
    fraction += delta;
    elapsed_ms += fraction / ticks_per_ms;
    fraction %= ticks_per_ms;
    return elapsed_ms;
}

static void change(uint32_t addr, uint32_t mask, uint32_t value)
{
    REG(addr) = (REG(addr) & ~mask) | value;
}

static bool owner_levels(void)
{
    return (REG(PC + IDR) & DONE) && (REG(PA + IDR) & CS);
}

static bool owned(void)
{
    if (acquired && !owner_levels()) {
        /* Stop clocking immediately. CS is always just a weak pull-up. */
        change(PA + CRL, 0xf0f00000u, 0x40400000u); /* PA5/7 floating */
        REG(PC + BSRR) = SELECTS;
        acquired = false;
    }
    return acquired;
}

bool p0aja_io_init(void)
{
    if (!clocks()) return false;
    uint32_t enables = (1u << 4) | (1u << 2) | 1; /* IOPC, IOPA, AFIO */
    REG(RCC + 0x18) |= enables;
    if ((REG(RCC + 0x18) & enables) != enables || (REG(RCC + 0x0c) & enables) ||
        (REG(RCC + 0x10) & UART_EN) || (REG(AFIO + 4) & (1u << 3)) ||
        (REG(RCC + 0x20) & 1) || /* LSE owns PC14 */
        (REG(PA + LCKR) & (CS | CLK | MOSI | MISO | TX)) ||
        (REG(PC + LCKR) & (DONE | SELECTS))) return false;

    /* First disconnect any inherited output enables, then set the pulls.
     * In particular never actively drive flash CS, even after handoff. */
    change(PA + CRL, 0xfff00f0fu, 0x44400404u); /* PA0/2/5/6/7 floating */
    REG(PA + BSRR) = CS | TX | (MISO << 16);
    change(PA + CRL, 0x0f000f0fu, 0x08000808u); /* PA6 down, PA0/2 up */
    change(PC + CRH, 0x0f000000u, 0x04000000u);
    REG(PC + BSRR) = (uint32_t)DONE << 16;
    change(PC + CRH, 0x0f000000u, 0x08000000u); /* DONE pull-down */

    REG(SYST) = 0;
    REG(SYST + 4) = 0xffffff;
    REG(SYST + 8) = 0;
    REG(SYST) = 1; /* HCLK/8, no IRQ (startup masks interrupts). */
    last_tick = REG(SYST + 8);
    /* Require >=10 continuous sampled ms (11 tick boundaries). Four-second
     * deadline plus a separate iteration cap for a stopped SysTick. */
    uint32_t start = p0aja_millis(), since = start, prev = start;
    unsigned stagnant = 0;
    for (;;) {
        uint32_t now = p0aja_millis();
        if (now != prev) stagnant = 0;
        prev = now;
        if (now - start >= 4000 || ++stagnant >= 100000) break;
        if (!owner_levels()) since = now;
        else if (now - since >= 11) {
            REG(PC + BSRR) = SELECTS;
            change(PC + CRL, 0xff, 0x22); /* both selects idle high */
            REG(PA + BSRR) = CLK | MOSI;
            if (!owner_levels()) return false;
            change(PA + CRL, 0xf0f00000u, 0x20200000u); /* push-pull, 2 MHz slew */
            acquired = true;
            return owned();
        }
    }
    return false;
}

#define DELAY(n) __asm__ volatile (".rept " #n "\n nop\n .endr" ::: "memory")

/* The responder synchronizes GPIO into its system clock domain. Leave setup,
 * low and high dwell, and sample only after the reply has propagated. */
static bool phase(bool command, uint32_t data, uint32_t *reply)
{
    if (!owned()) return false;
    REG(PC + BSRR) = 1u << 16; /* PC0 only; PC1 stays inactive */
    DELAY(9);
    uint32_t sampled = 0;
    for (unsigned i = 0; i < 33; ++i) {
        if (!owned()) return false;
        bool bit = i == 0 ? command : (data >> (32-i)) & 1;
        REG(PA + BSRR) = bit ? MOSI : MOSI << 16;
        REG(PA + BSRR) = CLK << 16;
        DELAY(9);
        REG(PA + BSRR) = CLK;
        DELAY(9);
        if (reply && i) sampled = (sampled << 1) | !!(REG(PA + IDR) & MISO);
    }
    REG(PC + BSRR) = SELECTS;
    if (!owned()) return false;
    if (reply) *reply = sampled;
    return true;
}

static uint32_t bus_read(void *ctx, uint32_t selector)
{
    (void)ctx;
    uint32_t value = 0;
    if (!(selector >> 31) && phase(true, selector | (1u << 31), NULL)) {
        DELAY(45);
        phase(false, 0, &value);
    }
    return value;
}

bool p0aja_write_register(uint32_t selector, uint32_t word)
{
    if ((selector >> 31) || !phase(true, selector, NULL)) return false;
    DELAY(9);
    return phase(false, word, NULL);
}

static void bus_write(void *ctx, uint32_t selector, uint32_t word)
{
    (void)ctx;
    (void)p0aja_write_register(selector, word);
}

const struct s16_packet_bus p0aja_bus = {NULL, bus_read, bus_write};

static bool uart_wait(uint32_t mask)
{
    uint32_t start = p0aja_millis();
    for (unsigned budget = 144000; budget; --budget) {
        if (!owned()) break;
        if (REG(UART) & mask) return true;
        if (p0aja_millis() - start >= 3) break;
    }
    return false;
}

bool p0aja_uart_send(const uint8_t *bytes, unsigned len)
{
    if (!bytes || !len || len > 64 || !owned()) return false;
    if (!uart_started) {
        /* Lazy: caller has now validated the extension, not just DONE. Reset
         * USART2 alone to exclude inherited DMA, flow control, stop/parity. */
        REG(RCC + 0x1c) |= UART_EN;
        if (!(REG(RCC + 0x1c) & UART_EN)) return false;
        REG(RCC + 0x10) |= UART_EN;
        REG(RCC + 0x10) &= ~UART_EN;
        REG(UART + 8) = uart_div; /* nearest divisor (stock truncated to 0x3a9) */
        REG(UART + 0xc) = 0x2008; /* UE | TE: 8N1, asynchronous, TX only */
        change(PA + CRL, 0xf00, 0x900); /* PA2/U2TX: AF push-pull as stock */
        uart_started = true;
    }
    /* After a timeout, a caller-selected recovery frame may start only when
     * the previous transmission has drained. Never replay a byte here. */
    if (uart_needs_idle && !uart_wait(TC)) return false;
    uart_needs_idle = true;
    for (unsigned i = 0; i < len; ++i) {
        if (!uart_wait(TXE)) return false;
        REG(UART + 4) = bytes[i]; /* SR read then DR write clears TC. */
    }
    if (!uart_wait(TC)) return false;
    uart_needs_idle = false;
    return true;
}
