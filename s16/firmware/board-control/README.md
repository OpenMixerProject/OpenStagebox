# MCU–FPGA interface

The bridge runs at 100 MHz with asynchronous reset assertion and synchronous release. Hold PC1 high and assert PC0 low separately for each 33-clock phase. On PA7 send `1`, the read flag (`1` for read), then the 31-bit selector, MSB first. A write data phase sends `0` and a 32-bit word; the bridge commits on deselect. For reads, hold PA7 low, discard the first clock, then sample PA6 on rising PA5. The bridge shifts replies after falling PA5. PC1 low cancels the pending transaction and disables the reply.

The inputs are double-synchronized. Allow at least four system cycles for each PA5 half-period, select setup/hold and inter-phase gap, and PA7 setup/hold. Preserve the synchronizer chains when exporting Verilog; GHDL does not carry `ASYNC_REG` through this flow. PA6 has a separate output enable. Verify shared flash ownership before using it on a board.

Stock selector `0x10` replies `0x80030002`; `0x0f` replies `0x0000000c` to inhibit both AES50 mailboxes. Writes to `0x0b`, `0x0e`, `0x20090` and `0x30090` only update unused shadows. The bridge does not implement stock audio, PLL or preamp control through those selectors.

## Endpoint registers

Offsets are selectors relative to `0x01000000`, not byte addresses. Unspecified reads return zero; unspecified writes are ignored. One MCU owner must serialize staged operations.

| Offset | Access | Meaning |
| --- | --- | --- |
| 0 | R | ABI ID `0x53313601`. |
| 1 | R | Bits 0–2: profile ready, lease live, audio permit. Not a PTP lock report. |
| 2, 3 | W | TX/RX config byte: address in bits 17:8, data in 7:0. No readback or ACK. |
| 4 | W | `1` arms when ready; `0` revokes. Reset or loss of readiness revokes. A nonzero `AUDIO_LEASE_CYCLES` adds a watchdog. |
| 5–7 | R/W | Seconds low 32, seconds high 16, nanoseconds low 30. Writes stage time; reads return the last captured time. |
| 8 | W | `1` sets staged time (ns < 1,000,000,000); `2` applies signed seconds/ns deltas; `4` captures time for reads 5–7. |
| 9 | W | Signed 20-bit rate correction in ppb. |
| 10–12 | W | Stage the signed 48-bit NCO correction low word, then high word; write `1` to 12 to commit. |
| 13 | R | CS2000 probe: bits 31/30/29 indicate presence, a completed window and SPI sent. Bits 11:0 count divided R9 rising edges in 4,096 system cycles. No lock bit. |
| 14 | R | `0x48413031` (`HA01`) when the input-card UART path is enabled and card reset is released, otherwise zero. Not a card acknowledgement. |
| 16 | R | Packet ABI ID `0x504b5401` when the MCU wire is enabled. |
| 17 | R/W | Read bits 0–9: RX held, RX timestamp valid, RX dropped, TX busy, TX result held, TX succeeded, TX timestamp valid, TX rejected, RX port, TX port. Port `0` is A, `1` is B. Write bit 0 to clear RX drop, bit 1 to clear TX rejected. |
| 18–20 | R/W/R | Held RX length, byte index, indexed byte in bits 7:0. Out-of-range reads return zero. |
| 21–23 | R | Held RX timestamp (seconds low/high, ns), latched with the last byte and held until ACK. |
| 24 | W | `1` acknowledges RX and frees the slot. |
| 25 | W | Append TX byte in bits 7:0. |
| 26 | W | `0x001` sends to A, `0x101` to B, `2` aborts staging and clears overflow, `4` acknowledges the TX result. |
| 27–29 | R | Held TX timestamp (seconds low/high, ns). Use only when timestamp-valid is set. |

Packet slots hold 14–1,518 bytes starting at the destination MAC, without preamble or FCS. Each byte transfers on `valid` and `ready`; hold data and metadata while stalled and end every frame with `last`. The adapter supplies SFD timestamps, not queue times. After the final TX handshake it must report exactly one terminal event; a wrong-port result fails the request. Keep the slot reserved until the result is acknowledged. Discard pending exchanges across PHC steps; timestamps have no epoch marker.

[`s16_packet.c`](s16_packet.c) provides the polling driver used by the P0AJA application. [`s16_ptp_servo.c`](s16_ptp_servo.c) is a separate rate servo, not a PTP network stack. The caller must select a parent and match a validated two-step E2E exchange using the ingress and egress SFD timestamps. Poll on a PHC-independent monotonic clock, reset qualification on link or parent changes, and discard exchanges across phase steps. The servo adjusts rate only; it does not step the PHC or grant an audio lease.
