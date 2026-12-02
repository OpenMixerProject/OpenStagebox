/*
 * Minimal Cortex-M3 startup for applications in the S32/DL32 app area.
 *
 * The four reserved vector slots at 0x1C/0x20/0x24/0x28 are left as 0 here:
 * tools/mcu_image.py fills them with the image header (tag / len / crc /
 * marker) when packing the update image. Do not put real handlers there.
 */
#include <stdint.h>
#include "board.h"

extern uint32_t _sidata, _sdata, _edata, _sbss, _ebss, _estack;

int main(void);

void Reset_Handler(void)
{
    /* We arrive here from the bootloader, not from a real reset: it may have
     * left SysTick or peripheral IRQs (USB, USART) enabled. Mask and disable
     * everything; apps enable what they use and then `cpsie i`. */
    __asm volatile ("cpsid i" ::: "memory");
    *(volatile uint32_t *)0xE000E010u = 0;            /* SysTick CTRL off     */
    for (int i = 0; i < 3; i++) {
        ((volatile uint32_t *)0xE000E180u)[i] = 0xFFFFFFFFu;  /* NVIC ICER  */
        ((volatile uint32_t *)0xE000E280u)[i] = 0xFFFFFFFFu;  /* NVIC ICPR  */
    }

    uint32_t *src = &_sidata, *dst = &_sdata;
    while (dst < &_edata) *dst++ = *src++;   /* copy .data from flash   */
    for (dst = &_sbss; dst < &_ebss;) *dst++ = 0;  /* zero .bss         */

    uint32_t *sp;                            /* paint the unused stack  */
    __asm volatile ("mov %0, sp" : "=r" (sp));
    for (dst = &_ebss; dst < sp - 8;) *dst++ = STACK_PAINT;
    main();
    for (;;) { }
}

static void Default_Handler(void) { for (;;) { } }

void NMI_Handler(void)       __attribute__((weak, alias("Default_Handler")));
void HardFault_Handler(void) __attribute__((weak, alias("Default_Handler")));
void SVC_Handler(void)       __attribute__((weak, alias("Default_Handler")));
void PendSV_Handler(void)    __attribute__((weak, alias("Default_Handler")));
void SysTick_Handler(void)   __attribute__((weak, alias("Default_Handler")));
void USB_LP_IRQHandler(void) __attribute__((weak, alias("Default_Handler")));   /* IRQ 20 */

/* Vector table. Slots 7..10 (addresses 0x1C/0x20/0x24/0x28) are the four
 * Cortex-M reserved words and MUST stay 0 — the image header lands there.
 * All 68 GD32F30x peripheral IRQ slots are present (default handler), so an
 * IRQ enabled later can never fetch code bytes as a vector. */
#define NUM_IRQ 68
__attribute__((section(".isr_vector"), used))
void (*const vectors[16 + NUM_IRQ])(void) = {
    (void (*)(void))&_estack,  /* 0x00 initial SP      */
    Reset_Handler,             /* 0x04 Reset           */
    NMI_Handler,               /* 0x08 NMI             */
    HardFault_Handler,         /* 0x0C HardFault       */
    Default_Handler,           /* 0x10 MemManage       */
    Default_Handler,           /* 0x14 BusFault        */
    Default_Handler,           /* 0x18 UsageFault      */
    0,                         /* 0x1C header: tag     */
    0,                         /* 0x20 header: len     */
    0,                         /* 0x24 header: crc     */
    0,                         /* 0x28 header: marker  */
    SVC_Handler,               /* 0x2C SVCall          */
    Default_Handler,           /* 0x30 DebugMon        */
    0,                         /* 0x34 reserved        */
    PendSV_Handler,            /* 0x38 PendSV          */
    SysTick_Handler,           /* 0x3C SysTick         */
    [16 ... 16 + 19] = Default_Handler,            /* 0x40.. peripheral IRQs */
    [16 + 20] = USB_LP_IRQHandler,                 /* 0x90 USB (usbcdc.c)    */
    [16 + 21 ... 16 + NUM_IRQ - 1] = Default_Handler,
};
