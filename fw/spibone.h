/* SPIBone master: the Wishbone control bus of OpenAudioFPGA over SPI1
 * (PA5 SCK -> T3, PA7 MOSI -> W2, PA6 MISO <- V2, PC0 /CS -> L19). */
#pragma once
#include <stdint.h>

extern uint32_t sb_errors;          /* transactions without an answer */

void sb_init(void);
int  sb_read(uint32_t addr, uint32_t *val);          /* 0 ok, -1 no answer */
int  sb_write(uint32_t addr, uint32_t val);
uint32_t sb_get(uint32_t addr);                      /* 0 on error */

/* Bursts over consecutive words. "bytes": one byte per word (stream config
 * RAMs). "packed": four bytes per word, byte 4i+k in bits 8k+7..8k (Ethernet
 * buffers); n is the number of bytes. */
int sb_write_words(uint32_t addr, const uint32_t *w, uint32_t n);
int sb_read_words(uint32_t addr, uint32_t *w, uint32_t n);
int sb_write_bytes(uint32_t addr, const uint8_t *b, uint32_t n);
int sb_write_packed(uint32_t addr, const uint8_t *b, uint32_t n);
int sb_read_packed(uint32_t addr, uint8_t *b, uint32_t n);
