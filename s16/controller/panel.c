#include "panel.h"

#define REG(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
enum { PA = 0x40010800, PB = 0x40010c00, SPI2 = 0x40003800, BSRR = 16, BRR = 20 };

/* Copied from the stock image (0x08005448): state & 0x3c | encoder bits. */
static const uint8_t quadrature[64] = {
    0x00,0x04,0x08,0x0c,0x10,0x04,0x08,0x0c,0x20,0x04,0x08,0x0c,0x00,0x04,0x08,0x0c,
    0x10,0x04,0x89,0x0c,0x10,0x14,0x08,0x0c,0x20,0x04,0x18,0x0c,0x00,0x04,0x08,0x1c,
    0x20,0x84,0x08,0x0c,0x10,0x24,0x08,0x0c,0x20,0x04,0x28,0x0c,0x00,0x04,0x08,0x2c,
};
static const uint8_t digits[10] = {0x3f,0x06,0x5b,0x4f,0x66,0x6d,0x7d,0x07,0x7f,0x6f};
static const uint8_t status_leds[16] = {               /* 0x08005700 */
    0x6a,0x66,0x69,0x65,0x66,0x62,0x65,0x61,0x69,0x65,0x68,0x64,0x65,0x61,0x64,0x20,
};

static volatile uint8_t rows[PANEL_ROWS];
static volatile uint8_t pressed, released, held;
static volatile int detents;
static uint8_t row, quad, debounce[PANEL_BUTTONS];
static bool first_frame = true;

static void cfg_pin(unsigned pin, uint32_t mode)
{
    uint32_t reg = PB + (pin < 8 ? 0 : 4), shift = (pin & 7) * 4;
    REG(reg) = (REG(reg) & ~(15u << shift)) | (mode << shift);
}

void panel_init(void)
{
    REG(PB + BSRR) = (1u << 11) | (1u << 12) | (1u << 30);  /* strobes high, PB14 pull-down */
    cfg_pin(11, 1); cfg_pin(12, 1);
    cfg_pin(13, 0xb); cfg_pin(14, 8); cfg_pin(15, 9);
    REG(SPI2 + 4) = 0;
    REG(SPI2) = 0x36f;               /* stock: master, mode 3, PCLK1/64, soft NSS */
}

/* SysTick context. Same order as stock: load, read, latch, write, decode. */
void panel_tick(void)
{
    for (unsigned i = 0; i < 4; ++i) REG(PB + BRR) = 1u << 12;
    uint8_t in = (uint8_t)REG(SPI2 + 12);
    REG(PB + BSRR) = (1u << 11) | (1u << 12);
    REG(SPI2 + 12) = rows[row];

    quad = quadrature[(quad & 0x3c) | (in & 3)];
    if (quad & 0x80) detents += quad & 1 ? -1 : 1;

    for (unsigned b = 0; b < PANEL_BUTTONS; ++b) {
        uint8_t mask = (uint8_t)(1u << b);
        if (!(in & (4u << b))) {
            if (debounce[b] < 10 && ++debounce[b] == 10 && !(held & mask)) {
                held |= mask;
                pressed |= mask;
            }
        } else if (debounce[b] && --debounce[b] == 0 && (held & mask)) {
            held &= (uint8_t)~mask;
            released |= mask;
        }
    }

    if (++row == PANEL_ROWS) {
        row = 0;
        REG(PB + BRR) = 1u << 11;
        if (first_frame) {
            REG(PA + BRR) = 1u << 1;  /* stock clears PA1 here; purpose unknown */
            first_frame = false;
        }
    }
}

static uint8_t take(volatile uint8_t *v)
{
    __asm__ volatile ("cpsid i" ::: "memory");
    uint8_t x = *v;
    *v = 0;
    __asm__ volatile ("cpsie i" ::: "memory");
    return x;
}

int panel_encoder(void)
{
    __asm__ volatile ("cpsid i" ::: "memory");
    int x = detents;
    detents = 0;
    __asm__ volatile ("cpsie i" ::: "memory");
    return x;
}

uint8_t panel_pressed(void) { return take(&pressed); }
uint8_t panel_released(void) { return take(&released); }
uint8_t panel_held(void) { return held; }

void panel_set_row(unsigned r, uint8_t bits) { if (r < PANEL_ROWS) rows[r] = bits; }

void panel_set_digits(uint8_t left, uint8_t right)
{
    rows[5] = rows[4] = 0;
    rows[3] = left;                  /* stock boot shows "3.1" as 0xcf06 */
    rows[2] = right;
}

void panel_set_text(const uint8_t text[4])
{
    /* A–Z mapped to the closest readable seven-segment glyph. */
    static const uint8_t letters[] = {0x77,0x7c,0x39,0x5e,0x79,0x71,0x3d,0x76,0x06,
        0x1e,0x75,0x38,0x37,0x54,0x5c,0x73,0x67,0x50,0x6d,0x78,0x3e,0x1c,0x2a,0x76,0x6e,0x5b};
    for (unsigned i = 0; i < 4; ++i) {
        unsigned c = text[i] & 127;
        if (c >= 'a' && c <= 'z' && c != 'o' && c != 'c') c -= 'a' - 'A';
        uint8_t g = c == 'O' ? 0x3f : c == 'o' ? 0x5c : c == 'c' ? 0x58 : c == '-' ? 0x40 :
            c >= '0' && c <= '9' ? digits[c - '0'] : c >= 'A' && c <= 'Z' ? letters[c - 'A'] : 0;
        rows[5-i] = g | (text[i] & 128);
    }
}

uint8_t panel_digit(unsigned value)
{
    return (uint8_t)(digits[(value & 0x7f) % 10] | (value & 0x80));
}

uint8_t panel_status_leds(unsigned nibble, bool blink)
{
    return status_leds[nibble & 15] & (blink ? 0x0a : 0x0f);
}
