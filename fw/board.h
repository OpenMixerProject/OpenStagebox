/* Board support for own applications on the S32/DL32 GD32F303 (app slot
 * behind the stock bootloader). See board.c for where the values come from. */
#pragma once
#include <stdint.h>

#define REG32(a) (*(volatile uint32_t *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))

void board_init(void);          /* VTOR, 72 MHz clock, stock GPIO, USART1 */

/* Debug console: USART1 on PB6/PB7, 38400 8N1 (same UART as the bootloader) */
#define STACK_PAINT 0xA5A5A5A5u  /* startup.c fills the unused stack with it */

void con_putc(char c);
void con_puts(const char *s);   /* '\n' -> "\r\n" */
void con_hex(uint32_t v, int digits);
void con_dec(uint32_t v);
int  con_getc_nb(void);         /* -1 if nothing received */

/* Optional second console on the USB port (CDC-ACM): add $(COMMON)/usbcdc.c
 * to SRCS and call usb_init() after systick_init(). The con_ functions then
 * use both; without usbcdc.c they are UART only. */
void usb_init(void);
void usb_putc(char c);
int  usb_getc(void);
