#ifndef S16_BOARD_H
#define S16_BOARD_H

#include <stdbool.h>
#include <stdint.h>

/* P0AJA main board, STM32F103RBT6 (RM0008). Board wiring:
 * S16-reversing/controller/p0aja-startup.md and board-evidence/. */

/* Clocks (12 MHz HSE -> 72 MHz, APB1 36 MHz as stock), SysTick 1 ms with
 * interrupt, GPIO defaults: analog outputs muted, PROG_B released. */
void board_init(void);
uint32_t board_millis(void);
void board_delay_ms(uint32_t ms);

/* Let the FPGA load itself from the AT45DB flash (MCU releases the shared SPI
 * bus, raises PROG_B and waits for DONE; a second attempt pulses PROG_B),
 * then take the bus as SPIBone master. False when DONE never rose. */
bool board_fpga_boot(void);
bool board_fpga_done(void);

/* SPIBone (OpenAudioFPGA litex_soc/spi_bone.py), 4 wire, mode 0, MSB first,
 * on PA5 SCK / PA7 MOSI / PA6 MISO with PC0 as chip select. Byte addresses.
 * False on a missing response (FPGA unconfigured or bus broken). */
bool spibone_read(uint32_t addr, uint32_t *value);
bool spibone_write(uint32_t addr, uint32_t value);
/* Burst read (command 0x03) of count consecutive words. */
bool spibone_read_burst(uint32_t addr, uint32_t *words, unsigned count);
/* Burst write (command 0x02); only for targets that ack within one SPI bit
 * (on-chip RAM such as eth_buf and the stream tables). */
bool spibone_write_burst(uint32_t addr, const uint32_t *words, unsigned count);

/* USART2 TX (PA2, routed through the FPGA to the input cards): 38400 8N1.
 * Returns after the last stop bit. */
bool board_uart_send(const uint8_t *bytes, unsigned len);

/* PB10 MUTEOFF: true releases the analog output mute. */
void board_unmute(bool on);

/* 96-bit device unique ID folded to 32 bits. */
uint32_t board_uid(void);

/* SysTick hook, called every millisecond from the interrupt. */
void panel_tick(void);

#endif
