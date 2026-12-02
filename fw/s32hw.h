/*
 * Drivers for the S32/DL32 board peripherals, transcribed from the stock
 * application (origfws/.../mcu_plain_disasm.txt). Each function names the
 * stock address it mirrors. Call board_init() first, then s32_init().
 *
 * Not reproduced on purpose: the stock app enables flash read-out
 * protection on first boot (0x08002328). We never touch the option bytes.
 */
#pragma once
#include <stdint.h>
#include "hw.h"                    /* time (SysTick 1 ms, stock 0x08002280 with
                                    * reload 9000 @ AHB/8), LEDs bit0..3 = PC9,
                                    * PC8, PC7, PC6 (stock 0x08002660), mute  */
#include "model.h"
uint32_t leds_get(void);

/* ---- misc I/O ---- */
int  pb11_low(void);               /* stock 0x080026c4: input, active low      */
void pa8(int on);                  /* stock 0x080026a8: mute line, high = muted */
/* mute_set(): stock 0x0800404a: 0 running, 1 / 2 muted (PA8, PB10) */
void pwm_set(uint32_t pct);        /* stock 0x080028e4: TIM2_CH2 on PA1, 22 kHz */
uint32_t pwm_get(void);

/* ---- MIDI: USART3 partial remap PC10 TX / PC11 RX, 31250 (stock 0x08002610) */
void midi_init(void);
int  midi_getc_nb(void);
void midi_putc(uint8_t c);

/* ---- FPGA (Lattice ECP5) ---- */
int  fpga_configure(void);         /* 0x08002b74: PROGRAMN PC13, wait DONE PC14 (4 s) */
/* fpga_load(): 0x08002be8: configure, retry once, print */
int  fpga_done(void);
void fpga_bus_init(void);          /* 0x08002df8: PA5/PA7 out, PA6 in, sync     */
void fpga_write(uint32_t addr, uint32_t data);   /* 0x08002c28 */
uint32_t fpga_read(uint32_t addr);               /* 0x08002c9c */
void fpga_reg14(uint32_t set, uint32_t clear);   /* 0x08002ddc, shadowed */
uint32_t fpga_reg14_get(void);

#define FPGA_REG_CTRL      14u          /* control, write-only, shadowed       */
#define FPGA_REG_VERSION   16u          /* stock expects FPGA_VERSION_STOCK    */
#define FPGA_REG_AES50     0x20098u     /* AES50 status: bit10 -> 48k slave    */
#define FPGA_VERSION_STOCK 0x80010002u

/* ---- CS2000-CP clock synthesizer, /CS PC1 on the FPGA bus (0x08002a38) ---- */
void cs2000_write(uint8_t map, const uint8_t *d, uint32_t n);   /* n <= 4 */

/* ---- aux serial bus PB13 SCK / PB15 MOSI (0x08002838 / 0x080030a0) ---- */
#define AUX_CS_PC4  0
#define AUX_CS_PB12 1
void aux_write(int cs, const uint8_t *d, uint32_t n);

/* ---- preamps: shift register chains on the aux bus (0x080034bc) ----
 * bank 1 = inputs 1..16 (/CS PB0), bank 0 = inputs 17..32 (/CS PC5).
 * set[16]: gain step 0..19 per channel, | PREAMP_PHANTOM for 48 V. The stock
 * app writes both banks (all 0) at power-up and leaves PB9, high since the
 * FPGA load, low from then on. */
void preamp_write(int bank, const uint8_t *set);

/* ---- stock sequences ---- */
enum { CLK_INT_48 = 0, CLK_INT_44 = 1, CLK_AES50_48 = 2, CLK_AES50_44 = 3 };
void clock_mode(int mode);         /* 0x08002ef4: CS2000 + FPGA clock select   */
const char *clock_mode_name(int mode);
void audio_enable(int on);         /* 0x08002ed8: reg14 bit25                  */
void port_mode(int daisychain);    /* 0x080030f4: reg14 bit17                  */
void port_init(void);              /* 0x0800333c: reg14 bits 27/28, 250 ms, aux bus */
void converters_init(void);        /* the aux bus packets of port_init alone   */

/* Full stock power-up sequence (main at 0x08003d4c, minus RDP):
 * MIDI, SysTick, FPGA load, bus init, version check, port init, PWM, and the
 * first main-loop pass (clock mode 2 "AES50A slave 48 KHz", splitter mode).
 * Prints the same messages as the stock app. Returns the FPGA version. */
uint32_t s32_init(void);

/* Stock main-loop clock follower (0x08003ec2), call often: every 250 ms it
 * reads FPGA_REG_AES50 and switches the clock mode after 8 equal readings. */
void clock_follow_poll(void);
extern int clock_follow_enabled;
int clock_mode_get(void);
void clock_mode_set(int mode);     /* apply + remember (like monitor 'c')      */
