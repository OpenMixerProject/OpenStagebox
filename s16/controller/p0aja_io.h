#ifndef P0AJA_IO_H
#define P0AJA_IO_H

#include "../firmware/board-control/s16_packet.h"

/* P0AJA only. Single foreground owner, interrupts not required. Call once;
 * on failure park. Verify board/extension IDs before lease revoke, then
 * verify packet and card capabilities before config writes or UART use. */
bool p0aja_io_init(void);
extern const struct s16_packet_bus p0aja_bus;
/* Both GPIO phases completed with ownership intact; not an FPGA write ACK. */
bool p0aja_write_register(uint32_t selector, uint32_t value);

/* Poll at least once per second; this extends a free-running 24-bit SysTick. */
uint32_t p0aja_millis(void);

/* Exact bytes, no terminator/newline added. 1..64 bytes. True only after TC.
 * A hardware failure can leave a partial frame; do not retry blindly. */
bool p0aja_uart_send(const uint8_t *bytes, unsigned len);

#endif
