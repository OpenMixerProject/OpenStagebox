# S16 controller (STM32F103, OpenAudioFPGA)

Bare-metal firmware for the main-board STM32F103RBT6 of a Spartan P0AJA S16.
One controller binary identifies the historical standalone OpenAudioFPGA images
at boot: `s16_spartan` (AES67, `core_info` = `0x03100707`) and
`s16_spartan_aes50` (AES50 cascade, `core_info` = `0x03020f0f`). The installed
FPGA image determines the transport. An unsupported image leaves the outputs
muted and displays `E2`.
The AES67 FPGA does PTP and RTP itself. The MCU:

- boots the FPGA (releases the shared flash SPI bus, raises PROG_B, waits for DONE) and then becomes the SPIBone master on the same pins (PA5 SCK, PA7 MOSI, PA6 MISO, PC0 chip select);
- sets up the AES67 core: MAC, IP, PTP announce settings, two TX streams (inputs 1–8, 9–16), one RX stream (line outputs 1–8), and the audio matrix routes;
- carries the control-plane frames through the FPGA's `eth_buf` ([net.c](net.c)): DHCP with link-local fallback, ARP, ICMP echo, IGMPv2, SAP/SDP announcements of the TX streams, mDNS/DNS-SD (`_oca._udp`);
- serves AES70 (OCP.1 over UDP, port 65000) for preamp control: gain 0–19 and 48 V per input, plus the applied values, with EV1 property-change subscriptions ([oca_model.c](oca_model.c), [oca_wire.c](oca_wire.c), [oca_udp.c](oca_udp.c));
- drives the input-card preamps over USART2 (38400 8N1; routed through the FPGA to the cards). Gain and phantom-off go first, phantom enables are spaced by at least 100 ms;
- runs the front panel ([panel.c](panel.c)): encoder selects the input, a short push toggles the gain view (decimal point), and the 48 V button toggles phantom on the selected input. The headphones follow the selected input. On AES50, CONFIG opens [output-bank selection](../README.md#aes50-cascade);
- keeps the analog outputs muted (PB10) until the FPGA reports a trustworthy audio clock.

Panel and AES70 edit the same desired preamp state, so AES70 subscribers see panel changes.

## Analog mute interlock

The controller starts muted and polls AES67 status (`0x9001000c`) about every 10 ms in the foreground loop. It unmutes only after at least 250 ms of good readings of active-high bit 11 (`ST_AUDIO_CLOCK_TRUSTWORTHY`), at boot and after recovery. The first low reading or failed SPIBone read mutes the outputs and restarts qualification. Older bitstreams read zero in bit 11 and stay muted; the legacy lock bit is not a fallback.

Bit 11 qualifies a hardware PTP leader or a follower with a locked servo and fresh, valid Sync observations. The board does not expose CS2000 lock, so this bit does not verify external PLL lock.

The AES50 target does not touch the AES67 bus window. It uses the same 250 ms
qualification on Port A's activity bit (`core_status`, `0x80c`, bit 0). Port B
can be unplugged without muting the local XLRs. A bank change mutes the analog
outputs while updating the eight routes, then requalifies Port A.

## Build and test

Put ARM-capable Clang, `ld.lld`, `llvm-objcopy`, `llvm-size` and a native C compiler on `PATH` (on macOS `PATH=/opt/homebrew/opt/llvm/bin:$PATH`).

```sh
make check          # host tests + build/s16-controller.bin
```

`build/s16-controller.bin` is a raw application for `0x08002000`. It does not carry the stock updater header (CRC at `0x24`, marker at `0x28`), so the vendor updater rejects it. The vendor updater also caps the application at `0x4000` bytes; `application.ld` keeps that cap.

## Not verified on hardware

- The panel bit meanings (status LED rows, the 48 V indicator bit, which button is which) come from the stock MCU decompile, not from measurement.
- Input-card channel order and gain steps are the stock command format; the dB value per step is unknown.
- AES70 is a narrow subset: one controller session at a time (a command from another endpoint takes over), UDP only, no TCP.
- mDNS does not probe for name conflicts.
