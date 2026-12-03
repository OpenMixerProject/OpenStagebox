#ifndef S16_PANEL_H
#define S16_PANEL_H

#include <stdbool.h>
#include <stdint.h>

/* Front panel as scanned by the stock MCU (0x080029a4, 1 ms SysTick): SPI2
 * mode 3 shifts one LED byte out and one input byte in per tick, PB12 loads
 * and latches, PB11 marks the first of six rows. Input bits 0..1 are the
 * encoder (stock quadrature table 0x08005448), bits 2..7 six buttons (low =
 * pressed, ten-tick debounce). Row meanings follow the stock setters
 * 0x08002ac8 (row 0, status LEDs), 0x08002ad4 (row 1, indicators) and
 * 0x08002ae0 (rows 2..5, display). Bit-to-LED assignments are unverified. */

enum { PANEL_ROWS = 6, PANEL_BUTTONS = 6 };

void panel_init(void);

/* Foreground: drains encoder detents (signed) and button edges. */
int panel_encoder(void);
/* Bit b set: button b+1 was pressed (resp. released) since the last call. */
uint8_t panel_pressed(void);
uint8_t panel_released(void);
uint8_t panel_held(void);

void panel_set_row(unsigned row, uint8_t bits);
/* Two-digit 7-segment display: left and right glyphs. */
void panel_set_digits(uint8_t left, uint8_t right);
void panel_set_text(const uint8_t text[4]);
uint8_t panel_digit(unsigned value);       /* 0..9, bit 7 adds the point */

/* Stock row-0 status LED pattern for a two-bit-per-port status nibble
 * (table 0x08005700); blink selects the stock 100 ms alternate mask. */
uint8_t panel_status_leds(unsigned nibble, bool blink);

#endif
