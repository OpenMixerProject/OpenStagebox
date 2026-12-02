/*
 * S32/DL32 board peripherals, transcribed from the stock application.
 * See s32hw.h. Addresses in comments refer to mcu_plain_disasm.txt.
 */
#include "s32hw.h"
#include "board.h"

/* ---- registers ---- */
#define GPIOA 0x40010800u
#define GPIOB 0x40010C00u
#define GPIOC 0x40011000u
#define CRL  0x00
#define IDR  0x08
#define ODR  0x0C
#define BSRR 0x10
#define BRR  0x14
#define SET(port, mask) (REG32((port) + BSRR) = (mask))
#define CLR(port, mask) (REG32((port) + BRR) = (mask))

#define SPI1_CR1   REG16(0x40013000u)
#define USART3     0x40004800u
#define TIM2       0x40000000u

/* Bit-bang half-period: the stock code uses ~11 NOPs (~150 ns @ 72 MHz). */
static inline void hp(void)
{
    __asm volatile ("nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop");
}

/* ====================================================================== */
/* LEDs, misc I/O, PWM                                                     */
/* ====================================================================== */
static uint32_t led_state;

void leds(uint32_t m)                         /* 0x08002660 */
{
    led_state = m & 0xF;
    if (m & 1) SET(GPIOC, 0x200); else CLR(GPIOC, 0x200);
    if (m & 2) SET(GPIOC, 0x100); else CLR(GPIOC, 0x100);
    if (m & 4) SET(GPIOC, 0x080); else CLR(GPIOC, 0x080);
    if (m & 8) SET(GPIOC, 0x040); else CLR(GPIOC, 0x040);
}
uint32_t leds_get(void) { return led_state; }

int pb11_low(void) { return !(REG32(GPIOB + IDR) & 0x800); }   /* 0x080026c4 */

void pa8(int on) { if (on) SET(GPIOA, 0x100); else CLR(GPIOA, 0x100); }  /* 0x080026a8 */

/* Mute lines as the stock main loop sets them (0x0800404a): 0 = audio
 * running (PA8 low, PB10 high), 1 = muted by the switch (PA8 high, PB10
 * high), 2 = muted, no valid clock (PA8 high, 20 ms later PB10 low). The
 * GPIO reset state of board.c is that of state 2. */
void mute_set(int state)
{
    pa8(state > 0);
    if (state < 2) { SET(GPIOB, 0x400); return; }
    delay_ms(20);
    CLR(GPIOB, 0x400);
}

static uint32_t pwm_pct;

void pwm_set(uint32_t pct)                    /* 0x080028e4 */
{
    if (pct > 100) pct = 100;
    pwm_pct = pct;
    REG16(TIM2 + 0x00) = 1;                   /* CR1: CEN                    */
    REG16(TIM2 + 0x18) = 0x6000;              /* CCMR1: OC2 PWM mode 1       */
    REG16(TIM2 + 0x20) = 0x10;                /* CCER: CC2E                  */
    REG16(TIM2 + 0x2C) = 0xCC8;               /* ARR: 72 MHz / 3273 = 22 kHz */
    REG16(TIM2 + 0x38) = (uint16_t)(0xCC8u * pct / 100);   /* CCR2 */
}
uint32_t pwm_get(void) { return pwm_pct; }

/* ====================================================================== */
/* MIDI (USART3)                                                           */
/* ====================================================================== */
void midi_init(void)                          /* 0x08002610, polled here */
{
    REG16(USART3 + 0x08) = 0x480;             /* 36 MHz / 1152 = 31250 baud */
    REG16(USART3 + 0x0C) = 0x200C;            /* UE | TE | RE (stock: +RXNEIE) */
}

int midi_getc_nb(void)
{
    if (!(REG16(USART3) & 0x20)) return -1;
    return (uint8_t)REG16(USART3 + 0x04);
}

void midi_putc(uint8_t c)
{
    while (!(REG16(USART3) & 0x80)) { }
    REG16(USART3 + 0x04) = c;
}

/* ====================================================================== */
/* FPGA                                                                    */
/* ====================================================================== */
int fpga_done(void) { return !!(REG32(GPIOC + IDR) & 0x4000); }

/* Stock timeouts count G[0] (0x2000011C), which the SysTick handler only
 * decrements every 10th tick (0x08003ce0): stock "400" = 4 s, "25" = 250 ms. */
#define FPGA_DONE_TIMEOUT_MS 4000
#define PORT_INIT_DELAY_MS    250

static uint32_t fpga_load_ms;

int fpga_configure(void)                      /* 0x08002b74 */
{
    CLR(GPIOC, 0x2000);                       /* PROGRAMN (PC13) low          */
    SPI1_CR1 = 0;
    SET(GPIOA, 0x11);                         /* PA0 (flash /CS), PA4 high    */
    REG32(GPIOA + CRL) = (REG32(GPIOA + CRL) & 0x000FFFF0u) | 0x88800008u;
                                              /* release PA0 = flash /CS and  */
                                              /* PA5..7: the FPGA drives them */
    SET(GPIOC, 0x2000);                       /* PROGRAMN high: FPGA boots    */
    uint32_t t0 = millis;                     /* from its SPI flash           */
    while (!fpga_done() && millis - t0 < FPGA_DONE_TIMEOUT_MS) { }
    fpga_load_ms = millis - t0;
    SET(GPIOB, 0x200);                        /* PB9 high                     */
    return fpga_done();
}

int fpga_load(void)                           /* 0x08002be8 */
{
    con_puts("\nLoading fpga ");
    if (!fpga_configure()) {
        con_puts("again ");
        if (!fpga_configure()) { con_puts("failed\n"); return 0; }
    }
    con_puts("done (");                       /* stock prints only "done" */
    con_dec(fpga_load_ms);
    con_puts(" ms)\n");
    return 1;
}

/* 1 start bit + 32 data bits, MSB first; data on PA7, rising edge on PA5,
 * clock idles high. Write-only.                                   0x08002ae0 */
static void fpga_shift33(int first, uint32_t w)
{
    if (first) SET(GPIOA, 0x80); else CLR(GPIOA, 0x80);
    CLR(GPIOA, 0x20); hp();
    SET(GPIOA, 0x20); hp();
    for (int i = 0; i < 32; i++, w <<= 1) {
        if (w & 0x80000000u) SET(GPIOA, 0x80); else CLR(GPIOA, 0x80);
        CLR(GPIOA, 0x20); hp();
        SET(GPIOA, 0x20); hp();
    }
}

void fpga_write(uint32_t addr, uint32_t data) /* 0x08002c28 */
{
    CLR(GPIOC, 1); hp();                      /* /CS (PC0) low                */
    fpga_shift33(1, addr & 0x7FFFFFFFu);      /* bit31 = 0: write             */
    SET(GPIOC, 3); hp();                      /* PC0, PC1 high                */
    CLR(GPIOC, 1); hp();
    fpga_shift33(0, data);
    SET(GPIOC, 3); hp();
}

uint32_t fpga_read(uint32_t addr)             /* 0x08002c9c */
{
    CLR(GPIOC, 1); hp();
    fpga_shift33(1, addr | 0x80000000u);      /* bit31 = 1: read              */
    SET(GPIOC, 3); hp(); hp(); hp(); hp();    /* stock: ~45 NOPs - read latency */
    CLR(GPIOC, 1); hp();
    CLR(GPIOA, 0x80);                         /* MOSI low                     */
    CLR(GPIOA, 0x20); hp();                   /* one lead-in clock            */
    SET(GPIOA, 0x20); hp();
    uint32_t r = 0;
    for (int i = 0; i < 32; i++) {
        CLR(GPIOA, 0x20); hp();
        SET(GPIOA, 0x20); hp();
        r <<= 1;
        if (REG32(GPIOA + IDR) & 0x40) r |= 1;   /* MISO = PA6 */
    }
    SET(GPIOC, 3); hp();
    return r;
}

static uint32_t reg14_shadow;                 /* stock: 0x200000D0 */

void fpga_reg14(uint32_t set, uint32_t clear) /* 0x08002ddc(val, mask) */
{
    reg14_shadow = (reg14_shadow & ~clear) | set;
    fpga_write(FPGA_REG_CTRL, reg14_shadow);
}
uint32_t fpga_reg14_get(void) { return reg14_shadow; }

void fpga_bus_init(void)                      /* 0x08002df8 */
{
    SPI1_CR1 = 0;
    REG32(GPIOA + CRL) = (REG32(GPIOA + CRL) & 0x000FFFF0u) | 0x38300003u;
                                              /* PA0, PA5, PA7 out; PA6 in    */
    SET(GPIOA, 0xB1);                         /* PA0, PA4, PA5, PA7 high      */
    (void)fpga_read(16);                      /* dummy read                   */
    fpga_reg14(0, 0xE0000000u);
    fpga_write(11, 2);
    CLR(GPIOA, 0x20); hp();                   /* one clock with PC1 low       */
    CLR(GPIOC, 0x02); hp();
    CLR(GPIOA, 0x20); hp();
    SET(GPIOA, 0x20); hp();
    SET(GPIOC, 3); hp();
}

/* ====================================================================== */
/* CS2000 (SPI mode 0 on PA5/PA7, /CS PC1)                                 */
/* ====================================================================== */
static void spi_byte_mode0(uint8_t b)         /* 0x080029b8 */
{
    for (int i = 0; i < 8; i++, b <<= 1) {
        if (b & 0x80) SET(GPIOA, 0x80); else CLR(GPIOA, 0x80);
        hp();
        SET(GPIOA, 0x20); hp();
        CLR(GPIOA, 0x20); hp();
    }
}

void cs2000_write(uint8_t map, const uint8_t *d, uint32_t n)   /* 0x08002a38 */
{
    if (n > 4) return;
    CLR(GPIOA, 0x20); hp();
    CLR(GPIOC, 0x02); hp();                   /* /CS low                      */
    spi_byte_mode0(0x9E);                     /* chip address, write          */
    spi_byte_mode0((uint8_t)(map | 0x80));    /* MAP with auto-increment      */
    while (n--) spi_byte_mode0(*d++);
    SET(GPIOC, 3); hp();
}

/* ====================================================================== */
/* aux bus PB13 SCK / PB15 MOSI, clock idles high, rising edge             */
/* ====================================================================== */
static void aux_byte(uint8_t b)               /* 0x08002838 */
{
    for (int i = 0; i < 8; i++, b <<= 1) {
        if (b & 0x80) SET(GPIOB, 0x8000); else CLR(GPIOB, 0x8000);
        CLR(GPIOB, 0x2000); hp();
        SET(GPIOB, 0x2000); hp();
    }
}

void aux_write(int cs, const uint8_t *d, uint32_t n)           /* 0x080030a0 */
{
    if (cs) CLR(GPIOB, 0x1000); else CLR(GPIOC, 0x10);
    while (n--) aux_byte(*d++);
    if (cs) SET(GPIOB, 0x1000); else SET(GPIOC, 0x10);
}

/* ====================================================================== */
/* preamps: two chains of 18 shift register bytes, 16 channels each         */
/* ====================================================================== */
/* stock table 0x08004934: per row 8 gain bits and the phantom bit, each as
 * byte index | bit << 5 of the 18-byte image. Channel n of a chain uses
 * row 15 - n. */
static const uint8_t preamp_map[16][9] = {
    { 0xD1, 0xB1, 0x11, 0xF0, 0x31, 0x91, 0x51, 0x71, 0xF1 },
    { 0xB0, 0x90, 0xEF, 0xCF, 0x10, 0x70, 0x30, 0x50, 0xD0 },
    { 0x8F, 0x6F, 0xCE, 0xAE, 0xEE, 0x4F, 0x0F, 0x2F, 0xAF },
    { 0x6E, 0x4E, 0xAD, 0x8D, 0xCD, 0x2E, 0xED, 0x0E, 0x8E },
    { 0x4D, 0x2D, 0x8C, 0x6C, 0xAC, 0x0D, 0xCC, 0xEC, 0x6D },
    { 0x2C, 0x0C, 0x6B, 0x4B, 0x8B, 0xEB, 0xAB, 0xCB, 0x4C },
    { 0x0B, 0xEA, 0x4A, 0x2A, 0x6A, 0xCA, 0x8A, 0xAA, 0x2B },
    { 0xE9, 0xC9, 0x29, 0x09, 0x49, 0xA9, 0x69, 0x89, 0x0A },
    { 0xC8, 0xA8, 0x08, 0xE7, 0x28, 0x88, 0x48, 0x68, 0xE8 },
    { 0xA7, 0x87, 0xE6, 0xC6, 0x07, 0x67, 0x27, 0x47, 0xC7 },
    { 0x86, 0x66, 0xC5, 0xA5, 0xE5, 0x46, 0x06, 0x26, 0xA6 },
    { 0x65, 0x45, 0xA4, 0x84, 0xC4, 0x25, 0xE4, 0x05, 0x85 },
    { 0x44, 0x24, 0x83, 0x63, 0xA3, 0x04, 0xC3, 0xE3, 0x64 },
    { 0x23, 0x03, 0x62, 0x42, 0x82, 0xE2, 0xA2, 0xC2, 0x43 },
    { 0x02, 0xE1, 0x41, 0x21, 0x61, 0xC1, 0x81, 0xA1, 0x22 },
    { 0xE0, 0xC0, 0x20, 0x00, 0x40, 0xA0, 0x60, 0x80, 0x01 },
};
static const uint8_t preamp_code[PREAMP_GAIN_STEPS] = {   /* stock 0x08004b74 */
    0x01, 0x00, 0x03, 0x02, 0x05, 0x04, 0x07, 0x06, 0x0D, 0x0C,
    0x1D, 0x1C, 0x3D, 0x3C, 0x7D, 0x7C, 0xFD, 0xFC, 0xFF, 0xFE
};

void preamp_write(int bank, const uint8_t *set)       /* 0x080034bc + 0x08002890 */
{
    uint8_t img[18] = { 0 };

    for (int ch = 0; ch < 16; ch++) {
        const uint8_t *m = preamp_map[ch ^ 15];
        uint8_t g = set[ch] & 0x1F;
        uint8_t code = preamp_code[g < PREAMP_GAIN_STEPS ? g : 0];
        for (int b = 0; b < 8; b++)                   /* gain bits are active low */
            if (!(code >> b & 1)) img[m[b] & 31] |= (uint8_t)(1u << (m[b] >> 5));
        if (set[ch] & PREAMP_PHANTOM) img[m[8] & 31] |= (uint8_t)(1u << (m[8] >> 5));
    }
    if (bank) CLR(GPIOB, 0x0001); else CLR(GPIOC, 0x0020);
    for (int i = 0; i < 18; i++) aux_byte(img[i]);
    if (bank) SET(GPIOB, 0x0001); else SET(GPIOC, 0x0020);
    CLR(GPIOB, 0x0202);                               /* PB1 and PB9 low, as stock */
}

/* ====================================================================== */
/* stock sequences                                                         */
/* ====================================================================== */
static const char *const clk_names[4] = {
    "Clock internal 48 KHz", "Clock internal 44.1 KHz",
    "Clock AES50A slave 48 KHz", "Clock AES50A slave 44.1 KHz",
};

const char *clock_mode_name(int m)
{
    return (m >= 0 && m < 4) ? clk_names[m] : "Clock ?";
}

void clock_mode(int mode)                     /* 0x08002ef4 */
{
    static const uint8_t f3_slave[]  = { 0x40 };
    static const uint8_t f3_int[]    = { 0x00 };
    static const uint8_t dev_slave[] = { 0x00, 0x01, 0x01, 0x01 };
    static const uint8_t dev_int[]   = { 0x00, 0x01, 0x00, 0x01 };
    static const uint8_t fcfg[]      = { 0x08, 0x18 };
    static const uint8_t r_slave[]   = { 0x20, 0x00, 0x00, 0x00 };
    static const uint8_t r_44k1[]    = { 0x00, 0x2D, 0x28, 0x8D };   /* 2.8224 */
    static const uint8_t r_48k[]     = { 0x00, 0x31, 0x26, 0xE9 };   /* 3.072  */
    uint32_t w;

    fpga_write(11, 2);
    fpga_reg14(0, 0xE0000000u);
    if (mode < 0 || mode > 3) return;

    if (mode >= 2) {
        cs2000_write(0x1E, f3_slave, 1);
        cs2000_write(0x02, dev_slave, 4);
        cs2000_write(0x16, fcfg, 2);
        cs2000_write(0x06, r_slave, 4);
        if (mode == CLK_AES50_48) { fpga_reg14(0x00001u, 0x10003u); w = 0x461; }
        else                      { fpga_reg14(0x10001u, 0x00003u); w = 0x061; }
    } else {
        cs2000_write(0x02, dev_int, 4);
        cs2000_write(0x16, fcfg, 2);
        cs2000_write(0x1E, f3_int, 1);
        if (mode == CLK_INT_44) {
            cs2000_write(0x06, r_44k1, 4);
            fpga_reg14(0x10000u, 0x00003u); w = 0x061;
        } else {
            cs2000_write(0x06, r_48k, 4);
            fpga_reg14(0x00000u, 0x10003u); w = 0x461;
        }
    }
    fpga_reg14(0xE0000000u, 0);
    fpga_write(0x20090, w);
    fpga_write(0x30090, w);
}

void audio_enable(int on)                     /* 0x08002ed8 */
{
    if (on) fpga_reg14(0x02000000u, 0); else fpga_reg14(0, 0x02000000u);
}

void port_mode(int daisy)                     /* 0x080030f4 */
{
    fpga_reg14(daisy ? 0x20000u : 0, 0x20000u);
}

void converters_init(void)                    /* aux bus part of 0x0800333c */
{
    static const uint8_t p0[] = { 0x9E, 0x01, 0x8B };   /* Cirrus part, /CS PC4 */
    static const uint8_t p1[] = { 0x30, 0x02, 0x81 };
    static const uint8_t p2[] = { 0x30, 0x03, 0xC0 };
    static const uint8_t p3[] = { 0x30, 0x08, 0x00 };
    static const uint8_t p4[] = { 0x30, 0x02, 0x80 };
    static const uint8_t p5[] = { 0x40, 0xAD };
    static const uint8_t p6[] = { 0x41, 0x86 };

    aux_write(AUX_CS_PC4,  p0, 3);
    aux_write(AUX_CS_PB12, p1, 3);
    aux_write(AUX_CS_PB12, p2, 3);
    aux_write(AUX_CS_PB12, p3, 3);
    aux_write(AUX_CS_PB12, p4, 3);
    aux_write(AUX_CS_PB12, p5, 2);
    aux_write(AUX_CS_PB12, p6, 2);
}

void port_init(void)                          /* 0x0800333c */
{
    fpga_reg14(0x18000000u, 0);
    delay_ms(PORT_INIT_DELAY_MS);
    converters_init();
}

/* ---- clock mode state, as the stock main loop keeps it (0x20000004/8) ---- */
static int clk_want = CLK_AES50_48;           /* stock .data initial value 2 */
static int clk_applied = -1;
static int clk_cnt;
static uint32_t clk_t;
int clock_follow_enabled = 1;

int clock_mode_get(void) { return clk_applied; }

static void clock_apply(void)
{
    if (clk_applied == clk_want) return;
    clk_applied = clk_want;
    clock_mode(clk_applied);
    audio_enable(1);
    con_puts(clock_mode_name(clk_applied));
    con_putc('\n');
}

void clock_mode_set(int mode)
{
    clk_want = mode;
    clk_cnt = 0;
    clk_applied = -1;                         /* force re-apply */
    clock_apply();
}

void clock_follow_poll(void)                  /* 0x08003ec2 */
{
    if (!clock_follow_enabled || millis - clk_t <= 250) return;
    clk_t = millis;
    uint32_t st = fpga_read(FPGA_REG_AES50);
    int cand = (st & 0x400) ? CLK_AES50_48 : (st ? CLK_AES50_44 : -1);
    if (cand < 0 || cand == clk_want) {
        clk_cnt = 0;
    } else if (++clk_cnt > 7) {
        clk_want = cand;
        clk_cnt = 0;
    }
    clock_apply();
}

/* ====================================================================== */
/* power-up (stock main 0x08003d4c)                                        */
/* ====================================================================== */
uint32_t s32_init(void)
{
    midi_init();
    systick_init();
    /* stock: if option bytes unprotected -> set RDP. Deliberately omitted. */
    fpga_load();
    fpga_bus_init();
    uint32_t ver = fpga_read(FPGA_REG_VERSION);
    if (ver != FPGA_VERSION_STOCK) ver = fpga_read(FPGA_REG_VERSION);
    if (ver != FPGA_VERSION_STOCK) {
        con_puts("Wrong FPGA version ");       /* stock: blinks LEDs forever */
        con_hex(ver, 8);
        con_puts(" (continuing; auto clock follow off - not a stock bitstream)\n");
        clock_follow_enabled = 0;              /* it would act on garbage reads */
    }
    port_init();
    pwm_set(pb11_low() ? 0 : 57);
    clock_apply();                            /* first main-loop pass */
    port_mode(0);
    con_puts("Port B splitter mode\n");
    return ver;
}

/* ====================================================================== */
/* hw.h: what the OpenAudioFPGA firmware uses of the above                */
/* ====================================================================== */
#include "regs.h"
#include "spibone.h"

void hw_start(void)
{
    pwm_set(pb11_low() ? 0 : 57);           /* as the stock firmware */
}

/* converters: release the resets (core_config bit0 A/D = FPGA ball G1,
 * bit1 D/A = Y2), then the stock register setup */
void hw_fpga_started(void)
{
    sb_write(OA_CORE_CONFIG, 3);
    delay_ms(250);
    converters_init();
}

/* the stock firmware repeats the converter setup right before it unmutes */
void hw_before_unmute(void) { converters_init(); }

int mute_switch(void) { return pb11_low(); }
void hw_poll(void) { }

void preamp_apply(const uint8_t *set)
{
    preamp_write(1, set);                   /* inputs 1..16  */
    preamp_write(0, set + 16);              /* inputs 17..32 */
}
