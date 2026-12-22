# Housekeeping firmware for S32 / DL32 stage boxes running OpenAudioFPGA (one
# AES67 port, PTP in the FPGA). SPIBone master, lwIP (DHCP/AutoIP/IGMP/mDNS)
# over the Ethernet buffer of the AES67 core, SAP/SDP, AES70 remote control,
# console on the debug UART and on USB (CDC-ACM).
#
# Needs the OpenAudioFPGA checkout next to this repository: the AES70
# protocol core is the one of its AES67 submodule (ocp1.c, aes70_core.c),
# built from there with the limits below.
#
# `make` builds two binaries and packs them for the bootloaders (same format
# as the stock mcubin.bin; they differ in model tag and XOR key):
#   dls32.elf  S32 and DL32, the same hardware  -> $(APP)_s32.bin, $(APP)_dl32.bin
#   s16.elf    S16 and DL16 (STM32F103RB, 20 KB of RAM) -> $(APP)_s16.bin, $(APP)_dl16.bin
# `make flash-s32` / `flash-dl32` / `flash-s16` / `flash-dl16` writes one via the USB-HID
# bootloader (box powered on with USB plugged in). Restore stock with:
#     python3 -I ../tools/s32flash.py flash .../mcubin.bin
#
# Other targets: regs, clean.
APP   = openstagebox
TOOLS = ../tools
LWIP  = ext/lwip/src
OAF  ?= ../../OpenAudioFPGA
AES70 = $(OAF)/ext/AES67/soc_firmware/app/src/aes70

CROSS   ?= arm-none-eabi-
CC       = $(CROSS)gcc
OBJCOPY  = $(CROSS)objcopy
SIZE     = $(CROSS)size

# XOR keys of the bootloaders (from the stock update images, not part of the
# repository).
KEY_S32  ?= $(TOOLS)/s32_mcu_xorkey.bin
KEY_DL32 ?= $(TOOLS)/dl32_mcu_xorkey.bin
KEY_S16  ?= $(TOOLS)/s16_mcu_xorkey.bin
KEY_DL16 ?= $(TOOLS)/dl16_mcu_xorkey.bin

SRCS  = startup.c board.c mini_libc.c \
        main.c dev.c spibone.c ethif.c port.c sap.c aes70_dev.c aes70_net.c usbcdc.c aes50aux.c \
        $(AES70)/ocp1.c $(AES70)/aes70_core.c \
        $(addprefix $(LWIP)/core/, init.c def.c inet_chksum.c ip.c mem.c memp.c netif.c pbuf.c stats.c timeouts.c udp.c \
                                   tcp.c tcp_in.c tcp_out.c) \
        $(addprefix $(LWIP)/core/ipv4/, acd.c autoip.c dhcp.c etharp.c icmp.c igmp.c ip4.c ip4_addr.c) \
        $(addprefix $(LWIP)/apps/mdns/, mdns.c mdns_domain.c mdns_out.c) \
        $(LWIP)/netif/ethernet.c
HDRS  = board.h hw.h model.h s32hw.h regs.h dev.h spibone.h ethif.h sap.h aes70_net.h aes50aux.h lwipopts.h arch/cc.h

CFLAGS  += -mcpu=cortex-m3 -mthumb -Os -g3 -ffreestanding -fno-common \
           -Wall -Wextra -ffunction-sections -fdata-sections \
           -I. -I$(LWIP)/include -I$(AES70) -DAES70_SNAP_HASH
LDFLAGS += -mcpu=cortex-m3 -mthumb -nostdlib -Wl,--gc-sections -T link.ld
LDLIBS   = -lgcc

# Per binary: board file, memory of the MCU behind the 8 KB bootloader, and
# the limits of the AES70 core (objects: what aes70_dev.c builds).
DLS32 = s32hw.c -Wl,--defsym=RAM_SIZE=48K,--defsym=FLASH_SIZE=248K \
        -DAES70_MAX_OBJECTS=109 -DAES70_MAX_SESSIONS=2 -DAES70_MAX_SUBSCRIPTIONS=24 \
        -DAES70_RX_BUF_SIZE=512 -DAES70_TX_BUF_SIZE=2048
S16   = s16hw.c -DMODEL_S16 -Wl,--defsym=RAM_SIZE=20K,--defsym=FLASH_SIZE=120K \
        -DAES70_MAX_OBJECTS=76 -DAES70_MAX_SESSIONS=1 -DAES70_MAX_SUBSCRIPTIONS=16 \
        -DAES70_RX_BUF_SIZE=256 -DAES70_TX_BUF_SIZE=1024

all: $(APP)_s32.bin $(APP)_dl32.bin $(APP)_s16.bin $(APP)_dl16.bin

dls32.elf: $(SRCS) s32hw.c $(HDRS) link.ld
	$(CC) $(CFLAGS) $(LDFLAGS) $(SRCS) $(DLS32) $(LDLIBS) -o $@
	$(SIZE) $@

s16.elf: $(SRCS) s16hw.c $(HDRS) link.ld
	$(CC) $(CFLAGS) $(LDFLAGS) $(SRCS) $(S16) $(LDLIBS) -o $@
	$(SIZE) $@

%.raw: %.elf
	$(OBJCOPY) -O binary $< $@

$(APP)_s32.bin: dls32.raw
	python3 -I $(TOOLS)/mcu_image.py pack $< "$(KEY_S32)" $@ --tag S32

$(APP)_dl32.bin: dls32.raw
	python3 -I $(TOOLS)/mcu_image.py pack $< "$(KEY_DL32)" $@ --tag DL32

$(APP)_s16.bin: s16.raw
	python3 -I $(TOOLS)/mcu_image.py pack $< "$(KEY_S16)" $@ --tag S16

$(APP)_dl16.bin: s16.raw
	python3 -I $(TOOLS)/mcu_image.py pack $< "$(KEY_DL16)" $@ --tag DL16

flash-s32: $(APP)_s32.bin
	python3 -I $(TOOLS)/s32flash.py flash $< --key "$(KEY_S32)" --tag S32

flash-dl32: $(APP)_dl32.bin
	python3 -I $(TOOLS)/s32flash.py flash $< --key "$(KEY_DL32)" --tag DL32

flash-s16: $(APP)_s16.bin
	python3 -I $(TOOLS)/s32flash.py flash $< --key "$(KEY_S16)" --tag S16

flash-dl16: $(APP)_dl16.bin
	python3 -I $(TOOLS)/s32flash.py flash $< --key "$(KEY_DL16)" --tag DL16

# Register addresses of the bitstream, after ./build.sh dls32 in OpenAudioFPGA
# (the S16 bitstream has the same register map).
regs:
	python3 -I $(TOOLS)/csr2h.py \
	    OA=$(OAF)/litex_soc/build/lattice/csr.csv \
	    A67=$(OAF)/ext/AES67/litex_soc/build/aes67_bridge_lattice_hwptp/csr.csv > regs.h

clean:
	rm -f dls32.elf dls32.raw s16.elf s16.raw $(APP)_s32.bin $(APP)_dl32.bin $(APP)_s16.bin $(APP)_dl16.bin

.PHONY: all flash-s32 flash-dl32 flash-s16 regs clean
