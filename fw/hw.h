/* What the application needs from the board, whichever box it is
 * (s32hw.c: S32 / DL32, s16hw.c: S16). */
#pragma once
#include <stdint.h>

extern volatile uint32_t millis;   /* SysTick, 1 ms */
void systick_init(void);
void delay_ms(uint32_t ms);
void delay_us(uint32_t us);
void system_reset(void);           /* -> bootloader (updater if USB plugged in) */

void hw_start(void);               /* once after board_init() and systick_init() */
int  fpga_load(void);              /* PROGRAMN, wait for DONE; 0 = running      */
void hw_fpga_started(void);        /* the control bus answers: converters       */
void hw_poll(void);                /* main loop */

/* status LEDs: bit0 FPGA running, bit1 link, bit2 address, bit3 PTP locked */
void leds(uint32_t mask);

/* analog mute: 0 = audio running, 1 = muted, 2 = muted, no clock */
void mute_set(int state);
void hw_before_unmute(void);
int  mute_switch(void);            /* 1 = the user asks for mute */

/* preamps: per input gain step 0 .. PREAMP_GAIN_STEPS - 1, | PREAMP_PHANTOM */
#define PREAMP_PHANTOM 0x80
void preamp_apply(const uint8_t *set);  /* set[INPUTS] stays valid (S16: sent from hw_poll) */
