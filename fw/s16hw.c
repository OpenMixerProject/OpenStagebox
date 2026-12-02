/*
 * Board peripherals of the Behringer S16 (STM32F103RB), see hw.h.
 *
 * Transcribed from the stock application (S16 firmware 3.1, decoded, load
 * address 0x08002000); each function names the stock address it mirrors.
 * Clock and GPIO setup are in board.c. Nothing of this has run on an S16
 * yet.
 *
 * What the OpenAudioFPGA bitstream (s16_spartan) takes off the MCU compared
 * to the stock design: it sets up the CS2000 itself and releases the
 * converter reset on its own, and it has no stock register port - PC0 is
 * the chip select of SPIBone (spibone.c), PC1 stays high.
 */
#include "hw.h"
#include "board.h"
#include "model.h"

#define GPIOA 0x40010800u
#define GPIOB 0x40010C00u
#define GPIOC 0x40011000u
#define CRL  0x00
#define IDR  0x08
#define BSRR 0x10
#define BRR  0x14
#define SET(port, mask) (REG32((port) + BSRR) = (mask))
#define CLR(port, mask) (REG32((port) + BRR) = (mask))

#define SPI1_CR1   REG16(0x40013000u)
#define SPI2_CR1   REG16(0x40003800u)
#define SPI2_SR    REG16(0x40003808u)
#define SPI2_DR    REG16(0x4000380Cu)
#define USART2_SR  REG16(0x40004400u)
#define USART2_DR  REG16(0x40004404u)
#define USART2_BRR REG16(0x40004408u)
#define USART2_CR1 REG16(0x4000440Cu)

/* ---------------------------------------------------------------- front panel
 * Shift registers on SPI2 (PB13 SCK, PB15 MOSI, PB14 MISO; PB12 loads the
 * inputs, PB11 latches the outputs), scanned like the stock SysTick handler
 * (0x080029a4): one byte per millisecond, six bytes per frame, a pause every
 * tenth tick. Bytes 0 / 1 are LEDs (bit map not decoded: left off), bytes
 * 2..5 the four 7-segment digits from right to left (segments a..g = bits
 * 0..6, bit 7 = decimal point; the stock "3.1" is 06 CF 00 00). PA1 (LEDON)
 * goes low after the first complete frame. Buttons and encoder (the byte
 * read back) are not used. */
static volatile uint8_t ui_out[6];
static uint8_t ui_idx, ui_div, ui_on;

void hw_tick(void)
{
    if (!ui_on) return;
    if (++ui_div == 10) { ui_div = 0; return; }
    CLR(GPIOB, 0x1000); CLR(GPIOB, 0x1000); CLR(GPIOB, 0x1000); CLR(GPIOB, 0x1000);    /* PB12 pulse */
    (void)SPI2_DR;
    SET(GPIOB, 0x1800);                         /* PB11, PB12 high: latch the previous byte */
    SPI2_DR = ui_out[ui_idx];
    if (++ui_idx == 6) {
        ui_idx = 0;
        CLR(GPIOB, 0x0800);                     /* PB11 low */
        CLR(GPIOA, 0x0002);                     /* PA1 (LEDON) low */
    }
}

/* Status on the display: "A67", and the decimal points of the four digits
 * from the left = FPGA running, link, address, PTP locked. */
void leds(uint32_t m)
{
    static const uint8_t text[4] = { 0x00, 0x77, 0x7D, 0x07 };  /* " A67", left to right */
    for (int i = 0; i < 4; i++) ui_out[5 - i] = (uint8_t)(text[i] | (m >> i & 1 ? 0x80 : 0));
}

/* ---------------------------------------------------------------- input cards
 * USART2 TX (PA2), 38400 8N1, through the FPGA to both input cards; nothing
 * comes back. Packets are ASCII: '*' slot payload '#' (0x08002cdc). */
static void card_send(const char *s)
{
    for (; *s; s++) {
        while (!(USART2_SR & 0x80)) { }         /* TXE */
        USART2_DR = (uint8_t)*s;
    }
}

/* Converter setup as the stock port init (0x08003728): the register values
 * the S32 writes to its converters over the aux bus. Slot 4 is the output
 * side, slots 0 / 1 the input cards. */
static void converters_init(void)
{
    card_send("*4R:W0281C0:W0800:W0280#");
    card_send("*0R:W018B#");
    card_send("*1R:W018B#");
}

/* Gain / phantom of one input (0x0800376c): slot '1' = inputs 1..8, '0' =
 * inputs 9..16, the channel counts backwards within a card. */
static void card_gain(uint32_t ch, uint32_t gain, int phantom)
{
    char p[10] = { '*', ch < 8 ? '1' : '0', 'G', (char)('0' + (~ch & 7)), '0',
                   (char)('0' + gain / 10), (char)('0' + gain % 10), phantom ? '1' : '0', '#', 0 };
    card_send(p);
}

/* As the stock main loop (0x080048c8): a packet when the gain changes or
 * phantom goes off, at once; phantom on only for one input per 100 ms. */
#define SENT_UNKNOWN 0x40
static const uint8_t *want;
static uint8_t sent[INPUTS];

static void preamp_poll(void)
{
    static uint32_t t;
    static uint8_t pass;

    if (!want || millis - t < 50) return;
    t = millis;
    for (uint32_t ch = 0; ch < INPUTS; ch++) {
        uint8_t w = want[ch], s = sent[ch];
        if ((w & 0x7F) != (s & 0x7F) || (s & PREAMP_PHANTOM & ~w)) {
            sent[ch] = (uint8_t)((w & 0x7F) | (w & s & PREAMP_PHANTOM));
            card_gain(ch, w & 0x7F, sent[ch] & PREAMP_PHANTOM);
        }
    }
    if (++pass & 1) return;
    for (uint32_t ch = 0; ch < INPUTS; ch++) {
        if ((want[ch] & PREAMP_PHANTOM) && !(sent[ch] & PREAMP_PHANTOM)) {
            sent[ch] = want[ch];
            card_gain(ch, want[ch] & 0x7F, 1);
            break;
        }
    }
}

void preamp_apply(const uint8_t *set) { want = set; }

/* ---------------------------------------------------------------- FPGA
 * Spartan-3A, configures itself from the AT45 flash on the SPI pins the MCU
 * shares with it (0x08002f64): PA0 = flash /CS and PA5..7 are inputs while
 * it does. Timeout 4 s (stock: 400 ticks of 10 ms). */
static int fpga_configure(void)
{
    CLR(GPIOC, 0x0010);                         /* PC4 low, PC5 high: purpose unknown */
    SET(GPIOC, 0x0020);
    CLR(GPIOB, 0x0400);                         /* muted while the FPGA is not there  */
    CLR(GPIOC, 0x2000);                         /* PROG (PC13) low                    */
    SPI1_CR1 = 0;
    SET(GPIOA, 0x11);                           /* PA0, PA4 high                      */
    REG32(GPIOA + CRL) = (REG32(GPIOA + CRL) & 0x000FFFF0u) | 0x88800008u;
    delay_ms(1);                                /* stock retry: PROG low for < 1 us   */
    SET(GPIOC, 0x2000);                         /* PROG high                          */
    uint32_t t0 = millis;
    while (!(REG32(GPIOC + IDR) & 0x4000) && millis - t0 < 4000) { }
    int done = (REG32(GPIOC + IDR) & 0x4000) != 0;
    /* as the stock bus init (0x080031e4): the flash is deselected by a
     * driven PA0 from now on; spibone.c takes PA5..7 */
    SET(GPIOA, 0x11);
    REG32(GPIOA + CRL) = (REG32(GPIOA + CRL) & 0xFFFFFFF0u) | 0x00000003u;
    SET(GPIOC, 0x0003);                         /* PC0, PC1 high                      */
    return done;
}

int fpga_load(void)                             /* 0x08002fd4 */
{
    con_puts("\nLoading fpga ");
    if (!fpga_configure()) {
        con_puts("again ");
        if (!fpga_configure()) { con_puts("failed\n"); return 0; }
    }
    con_puts("done\n");
    return 1;
}

/* ---------------------------------------------------------------- hw.h */
void hw_start(void)
{
    USART2_BRR = 0x3A9;                         /* 36 MHz / 937 = 38400 baud (0x0800291c) */
    USART2_CR1 = 0x2008;                        /* UE | TE */
    SPI2_CR1 = 0x36B;                           /* master, mode 3, 8 bit, PCLK1 / 64 */
    SPI2_CR1 = 0x36F;
    leds(0);
    ui_on = 1;
    delay_ms(500);                              /* stock: PROG low for 500 ms after reset */
}

void hw_fpga_started(void)
{
    for (uint32_t i = 0; i < INPUTS; i++) sent[i] = SENT_UNKNOWN;   /* send every gain again */
    delay_ms(250);                              /* stock: between converter reset and setup */
    converters_init();
}

/* PB10 (MUTEOFF): high = audio running. The stock firmware repeats the
 * converter setup before it unmutes (0x08004790). */
void hw_before_unmute(void) { converters_init(); }
void mute_set(int state) { if (state) CLR(GPIOB, 0x0400); else SET(GPIOB, 0x0400); }
int  mute_switch(void) { return 0; }            /* no switch on the S16 */

void hw_poll(void) { preamp_poll(); }
