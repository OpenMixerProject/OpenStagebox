# OpenStagebox

Open firmware for Behringer S32 / Midas DL32 and S16 stage boxes.

| Path | Content |
|---|---|
| `fw` | MCU firmware: loads the FPGA, SPIBone master, lwIP (DHCP / AutoIP / IGMP / mDNS) on the Ethernet buffer of the AES67 core, SAP/SDP, AES70 (OCP.1 on TCP 65000), preamps (also remote controlled over AES50), console on the debug UART and on USB (CDC-ACM) |
| `fw/ext/lwip` | lwIP 2.2.1 (submodule) |
| `tools/s32flash.py` | flasher for MCU images and FPGA bitstreams over the stock USB-HID bootloader |
| `tools/mcu_image.py` | packs / verifies the MCU update image (header, CRC, XOR mask) |
| `tools/csr2h.py` | generates `fw/regs.h` from the CSR maps of the bitstream |
| `tools/99-behringer-update.rules` | udev rule for access to the bootloader without root |

## Build

Needs `arm-none-eabi-gcc`, Python 3 and an OpenAudioFPGA checkout (with its
AES67 submodule) next to this repository; the AES70 protocol core is compiled
from there (`OAF=` to point elsewhere).

```
git submodule update --init
make -C fw                # -> fw/openstagebox_s32.bin, _dl32.bin, _s16.bin, _dl16.bin
make -C fw regs           # after a register map change of the bitstream
```

S32 and DL32 are the same hardware; their bootloaders differ in the model
tag and the XOR key of the update image, so one binary is packed for both.
The S16 (STM32F103RB, 20 KB of RAM, Spartan-3A) gets its own binary from the
same sources, packed for the S16 and (untested) for the Midas DL16: `fw/model.h` has the channel layout and table sizes per model,
`fw/s32hw.c` / `fw/s16hw.c` the board. The keys come from the stock update
images and are not part of this repository: put them in
`tools/s32_mcu_xorkey.bin`, `tools/dl32_mcu_xorkey.bin`,
`tools/s16_mcu_xorkey.bin` and `tools/dl16_mcu_xorkey.bin` (or pass `KEY_S32=` /
`KEY_DL32=` / `KEY_S16=` / `KEY_DL16=`).

## Flash

Power the box on with USB plugged in; it then stays in the bootloader
(`1397:00f7`). The bootloader cannot be overwritten and holds the FPGA in
reset while the SPI flash is written, so the stock firmware can always be
restored.

```
(cd ../OpenAudioFPGA && DIAMOND_DIR=~/lscc/diamond/3.14 ./build.sh dls32)
python3 -I tools/s32flash.py fpga ../OpenAudioFPGA/build/dls32_lattice.bit
make -C fw flash-s32      # or flash-dl32, flash-s16, flash-dl16
```

Back to stock, with the two images from the vendor's update:
`s32flash.py fpga l_fpgabin.bin` and `s32flash.py flash mcubin.bin`.
`s32flash.py list` shows the box, `s32flash.py start` leaves the updater
without writing anything.

## Defaults after power-up

A/D 1-32 -> AES50 TX 1-32 and -> AES67 TX 1-32 as four 8 channel streams to
239.69.<last MAC byte>.1-4 port 5004 (L24, 48 kHz, 1 ms packets, payload type
97); AES67 RX 1-16 -> D/A, RX 17-32 -> UltraNet; no RX stream; device name
`S32-<last 3 MAC bytes>` / `DL32-<last 3 MAC bytes>`. Nothing is stored yet.

LEDs: FPGA running / link / address / PTP locked. `?` on the console lists
the commands.
