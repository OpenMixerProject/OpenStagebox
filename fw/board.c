/*
 * Board init for the GD32F303 in the Behringer S32 / Midas DL32 and the
 * STM32F103RB in the S16, console, time base.
 *
 * Clock and GPIO setup is transcribed 1:1 from the stock SystemInit (S32:
 * 0x08002178, origfws/.../mcu_plain_disasm.txt, not from mcu_reconstructed.c;
 * S16: 0x08002168 of its stock application). The clock setup of both is the
 * same.
 * 12 MHz crystal: HSE x6 = 72 MHz SYSCLK, APB1 = 36 MHz, APB2 = 72 MHz.
 * Cross-check: stock BRRs 0x753 (USART1, APB2) -> 38400 and 0x480 (USART3,
 * APB1) -> 31250 MIDI only fit HCLK = 72 MHz. Verified on hardware.
 */
#include "board.h"
#include "hw.h"

#define RCC_BASE    0x40021000u
#define FLASH_BASE  0x40022000u
#define AFIO_BASE   0x40010000u
#define GPIOA_BASE  0x40010800u
#define GPIOB_BASE  0x40010C00u
#define GPIOC_BASE  0x40011000u
#define GPIOD_BASE  0x40011400u
#define USART1_BASE 0x40013800u
#define SCB_VTOR    0xE000ED08u

#define RCC_CR      REG32(RCC_BASE + 0x00)
#define RCC_CFGR    REG32(RCC_BASE + 0x04)
#define RCC_AHBENR  REG32(RCC_BASE + 0x14)
#define RCC_APB2ENR REG32(RCC_BASE + 0x18)
#define RCC_APB1ENR REG32(RCC_BASE + 0x1C)
#define FLASH_ACR   REG32(FLASH_BASE + 0x00)

#define GPIO_CRL 0x00
#define GPIO_CRH 0x04
#define GPIO_ODR 0x0C

#define USART1_SR  REG16(USART1_BASE + 0x00)
#define USART1_DR  REG16(USART1_BASE + 0x04)
#define USART1_BRR REG16(USART1_BASE + 0x08)
#define USART1_CR1 REG16(USART1_BASE + 0x0C)
#define USART_TXE  0x0080u
#define USART_RXNE 0x0020u

#define SYST_CSR   REG32(0xE000E010u)
#define SYST_RVR   REG32(0xE000E014u)
#define SYST_CVR   REG32(0xE000E018u)
#define SCB_SHPR3  REG32(0xE000ED20u)
#define SCB_AIRCR  REG32(0xE000ED0Cu)

static void clock_init(void)
{
    RCC_CR |= 0x00010000u;                     /* HSEON                        */
    while (!(RCC_CR & 0x00020000u)) { }        /* wait HSERDY                  */
    FLASH_ACR = 0x32u;                         /* PRFTBE + 2 flash wait states */
    RCC_CFGR = 0x00110000u;                    /* PLLSRC = HSE, PLLMUL x6      */
    RCC_CR |= 0x01000000u;                     /* PLLON                        */
    while (!(RCC_CR & 0x02000000u)) { }        /* wait PLLRDY                  */
    RCC_CR |= 0x00000001u;                     /* HSION (as stock)             */
    RCC_CFGR |= 0x0000C402u;                   /* SW=PLL, APB1=/2, ADC=/8      */
    while ((RCC_CFGR & 0xCu) != 0x8u) { }      /* wait SWS = PLL (72 MHz)      */

    RCC_AHBENR  = 0x00000055u;                 /* DMA1, SRAM, FLITF, CRC       */
    RCC_APB2ENR = 0x0000583Du;                 /* AFIO, GPIOA..D, USART1, ...  */
    RCC_APB1ENR = 0x00864001u;                 /* TIM2, SPI2, USART2/3, USB    */
}                                              /* (S16 stock: without TIM2)    */

#ifdef MODEL_S16
static void gpio_init(void)
{
    /* Stock port setup of the S16. PC13 low keeps the FPGA in PROG, PA0 /
     * PA4 high (config flash /CS, SPI_NSS), PA1 high (LEDON), PB10 low
     * (muted), PA10 low (USB pull-up off); everything the stock firmware
     * does not use is an input with pull-down. */
    REG32(GPIOA_BASE + GPIO_CRL) = 0xB4B34913u;
    REG32(GPIOA_BASE + GPIO_CRH) = 0x444BB248u;
    REG32(GPIOB_BASE + GPIO_CRL) = 0x4984B888u;   /* PB6 AF PP, PB7 input */
    REG32(GPIOB_BASE + GPIO_CRH) = 0x98B11188u;
    REG32(GPIOC_BASE + GPIO_CRL) = 0x18118811u;
    REG32(GPIOC_BASE + GPIO_CRH) = 0x84184988u;
    REG32(GPIOD_BASE + GPIO_CRL) = 0x434u;
    REG32(AFIO_BASE + 0x04)      = 0x14u;         /* MAPR: USART1 -> PB6/PB7 */
    REG32(GPIOA_BASE + GPIO_ODR) = 0x0013u;
    REG32(GPIOB_BASE + GPIO_ODR) = 0x0u;
    REG32(GPIOC_BASE + GPIO_ODR) = 0x0u;
    REG32(GPIOD_BASE + GPIO_ODR) = 0x0u;
}
#else
static void gpio_init(void)
{
    /* Stock port setup: keeps surface/FPGA bus lines where the hardware
     * expects them, and makes PB6 (USART1_TX, remapped) AF push-pull.       */
    REG32(GPIOA_BASE + GPIO_ODR) = 0x0111u;
    REG32(GPIOA_BASE + GPIO_CRL) = 0xB4134993u;
    REG32(GPIOA_BASE + GPIO_CRH) = 0x444BB241u;
    REG32(GPIOB_BASE + GPIO_ODR) = 0xBA22u;
    REG32(GPIOB_BASE + GPIO_CRL) = 0x4984B821u;   /* PB6 AF PP, PB7 input */
    REG32(GPIOB_BASE + GPIO_CRH) = 0x18118111u;
    REG32(GPIOC_BASE + GPIO_ODR) = 0x6010u;
    REG32(GPIOC_BASE + GPIO_CRL) = 0x11118811u;
    REG32(GPIOC_BASE + GPIO_CRH) = 0x88184911u;
    REG32(GPIOD_BASE + GPIO_ODR) = 0x0u;
    REG32(GPIOD_BASE + GPIO_CRL) = 0x134u;
    REG32(AFIO_BASE + 0x04)      = 0x14u;         /* MAPR: USART1 -> PB6/PB7 */
}
#endif

void board_init(void)
{
    REG32(SCB_VTOR) = 0x08002000u;
    clock_init();
    gpio_init();
    USART1_BRR = 0x0753u;   /* 72 MHz / 1875 = 38400 baud              */
    USART1_CR1 = 0x200Cu;   /* UE | TE | RE, polled (no RXNE interrupt) */
}

/* only there if the app links usbcdc.c */
__attribute__((weak)) void usb_putc(char c);
__attribute__((weak)) int usb_getc(void);

void con_putc(char c)
{
    while (!(USART1_SR & USART_TXE)) { }
    USART1_DR = (uint16_t)(uint8_t)c;
    if (usb_putc) usb_putc(c);
}

void con_puts(const char *s)
{
    for (; *s; s++) {
        if (*s == '\n') con_putc('\r');
        con_putc(*s);
    }
}

void con_hex(uint32_t v, int digits)
{
    while (digits--) con_putc("0123456789ABCDEF"[(v >> (4 * digits)) & 0xF]);
}

void con_dec(uint32_t v)
{
    char buf[11];
    int i = 0;
    do { buf[i++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (i) con_putc(buf[--i]);
}

int con_getc_nb(void)
{
    if (USART1_SR & USART_RXNE) return (uint8_t)USART1_DR;
    return usb_getc ? usb_getc() : -1;
}

/* ---------------------------------------------------------------- time */
volatile uint32_t millis;

__attribute__((weak)) void hw_tick(void);     /* board file: every ms, in the interrupt */

void SysTick_Handler(void)
{
    millis++;
    if (hw_tick) hw_tick();
}

void systick_init(void)                       /* 0x08002280(9000) */
{
    SCB_SHPR3 = (SCB_SHPR3 & 0x00FFFFFFu) | 0xC0000000u;
    SYST_RVR = 9000 - 1;
    SYST_CVR = 9000 - 1;
    SYST_CSR = 3;                             /* ENABLE | TICKINT, AHB/8 = 9 MHz */
    __asm volatile ("cpsie i" ::: "memory");
}

void delay_ms(uint32_t ms)
{
    uint32_t t0 = millis;
    while (millis - t0 < ms) { }
}

/* DWT cycle counter if it runs, else a calibrated-enough NOP loop. */
#define DEMCR      REG32(0xE000EDFCu)
#define DWT_CTRL   REG32(0xE0001000u)
#define DWT_CYCCNT REG32(0xE0001004u)
static int dwt_state;                         /* 0 unknown, 1 ok, -1 absent */

void delay_us(uint32_t us)
{
    if (!dwt_state) {
        DEMCR |= 1u << 24;                    /* TRCENA */
        DWT_CYCCNT = 0;
        DWT_CTRL |= 1;
        uint32_t a = DWT_CYCCNT;
        for (volatile int i = 0; i < 10; i++) { }
        dwt_state = (DWT_CYCCNT != a) ? 1 : -1;
    }
    if (dwt_state > 0) {
        uint32_t t0 = DWT_CYCCNT, n = us * 72u;
        while (DWT_CYCCNT - t0 < n) { }
    } else {
        for (volatile uint32_t i = 0; i < us * 12u; i++) { }
    }
}

void system_reset(void)
{
    while (!(REG16(0x40013800u) & 0x40u)) { }  /* USART1 TC: let output drain */
    SCB_AIRCR = 0x05FA0004u;                    /* SYSRESETREQ */
    for (;;) { }
}

/* HardFault (bus faults escalate here, e.g. reading an unmapped address):
 * report where it happened, then reset instead of hanging silently. */
__attribute__((used)) static void hardfault_report(const uint32_t *sf)
{
    con_puts("\n*** HardFault  PC="); con_hex(sf[6], 8);
    con_puts(" LR=");   con_hex(sf[5], 8);
    con_puts(" CFSR="); con_hex(REG32(0xE000ED28u), 8);
    con_puts(" BFAR="); con_hex(REG32(0xE000ED38u), 8);
    con_puts("  -> reset\n");
    system_reset();
}

__attribute__((naked)) void HardFault_Handler(void)
{
    __asm volatile (
        "tst   lr, #4      \n"
        "ite   eq          \n"
        "mrseq r0, msp     \n"
        "mrsne r0, psp     \n"
        "b     hardfault_report\n");
}

