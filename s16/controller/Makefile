CLANG ?= clang
LLD ?= ld.lld
OBJCOPY ?= llvm-objcopy
HOST_CC ?= cc
PYTHON ?= python3

TARGET = --target=arm-none-eabi -mcpu=cortex-m3 -mthumb
WARN = -std=c11 -Wall -Wextra -Werror
ARM_CFLAGS = $(TARGET) $(WARN) -Os -ffreestanding -fno-unwind-tables \
	-fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections

.PHONY: all check check-host check-image check-p0aja p0aja-preamp p0aja-aes70 clean
all: check-image

build:
	mkdir -p $@

build/startup.o: startup.S | build
	$(CLANG) $(TARGET) -c $< -o $@

build/%.o: %.c controller.h | build
	$(CLANG) $(ARM_CFLAGS) -c $< -o $@

build/oca_model.o build/main.o: oca_model.h
build/oca_stream.o: oca_stream.h oca_model.h
build/oca_udp.o: oca_udp.h oca_wire.h ../firmware/board-control/s16_packet.h
build/oca_discovery.o build/p0aja_main.o build/p0aja_aes70_main.o: oca_discovery.h oca_udp.h oca_wire.h
build/oca_wire.o: oca_wire.h

build/s16-controller.elf: build/startup.o build/main.o build/controller.o build/oca_model.o build/oca_wire.o build/oca_stream.o build/oca_udp.o application.ld
	$(LLD) -T application.ld --gc-sections -u s16_oca_udp_dispatch -u s16_oca_sync_routes \
	    -Map=build/s16-controller.map -o $@ $(filter %.o,$^)

build/s16-controller.bin: build/s16-controller.elf
	$(OBJCOPY) -O binary $< $@

# Keep the hardware-running P0AJA application separate from the no-MMIO image.
PACKET = ../firmware/board-control/s16_packet
build/p0aja_main.o: main.c p0aja_io.h controller.h oca_model.h oca_udp.h $(PACKET).h | build
	$(CLANG) $(ARM_CFLAGS) -DS16_P0AJA_RUNTIME -c $< -o $@

build/p0aja_aes70_main.o: main.c p0aja_io.h controller.h oca_model.h oca_stream.h oca_udp.h $(PACKET).h | build
	$(CLANG) $(ARM_CFLAGS) -DS16_P0AJA_RUNTIME -DS16_P0AJA_ROUTES -c $< -o $@

build/p0aja_io.o: p0aja_io.h $(PACKET).h
build/s16_packet.o: $(PACKET).c $(PACKET).h | build
	$(CLANG) $(ARM_CFLAGS) -c $< -o $@

P0AJA = build/startup.o build/p0aja_io.o build/controller.o build/oca_model.o build/oca_wire.o build/oca_udp.o build/oca_discovery.o build/s16_packet.o application.ld
build/p0aja-preamp.elf: $(P0AJA) build/p0aja_main.o
build/p0aja-aes70.elf: $(P0AJA) build/p0aja_aes70_main.o build/oca_stream.o
build/p0aja-preamp.elf build/p0aja-aes70.elf:
	$(LLD) -T application.ld --gc-sections -Map=$(@:.elf=.map) -o $@ $(filter %.o,$^)

build/p0aja-%.bin: build/p0aja-%.elf
	$(OBJCOPY) -O binary $< $@

build/test-controller: test_controller.c controller.c controller.h | build
	$(HOST_CC) $(WARN) test_controller.c controller.c -o $@

OCA = oca_model.c oca_wire.c oca_stream.c controller.c
OCA_HEADERS = oca_model.h oca_wire.h oca_stream.h controller.h

build/test-p0aja-runtime: test_p0aja_runtime.c main.c oca_udp.c oca_discovery.c $(PACKET).c $(OCA) p0aja_io.h oca_udp.h oca_discovery.h $(PACKET).h $(OCA_HEADERS) | build
	$(HOST_CC) $(WARN) -DS16_P0AJA_RUNTIME $(filter %.c,$^) -o $@

p0aja-preamp: build/p0aja-preamp.bin
p0aja-aes70: build/p0aja-aes70.bin

check-p0aja: p0aja-preamp p0aja-aes70 build/test-p0aja-runtime
	./build/test-p0aja-runtime
	$(PYTHON) -B -m unittest -v test_p0aja_application
	$(PYTHON) -B -m unittest -v test_p0aja_io

build/test-oca-routes: test_oca_routes.c $(OCA) $(OCA_HEADERS) | build
	$(HOST_CC) $(WARN) $(filter %.c,$^) -o $@

build/lib-s16-oca.so: $(OCA) $(OCA_HEADERS) | build
	$(HOST_CC) $(WARN) -fPIC -shared $(OCA) -o $@

build/test-oca-wire: test_oca_wire.c oca_wire.c oca_wire.h | build
	$(HOST_CC) $(WARN) $(filter %.c,$^) -o $@

build/test-oca-udp: test_oca_udp.c oca_udp.c oca_wire.c oca_udp.h oca_wire.h ../firmware/board-control/s16_packet.h | build
	$(HOST_CC) $(WARN) $(filter %.c,$^) -o $@

build/test-oca-events: test_oca_events.c oca_udp.c oca_wire.c oca_model.c controller.c oca_udp.h $(OCA_HEADERS) $(PACKET).h | build
	$(HOST_CC) $(WARN) $(filter %.c,$^) -o $@

build/test-oca-model: test_oca_model.c oca_model.c controller.c $(OCA_HEADERS) | build
	$(HOST_CC) $(WARN) $(filter %.c,$^) -o $@

check: check-host check-image check-p0aja

check-host: build/test-controller build/test-oca-routes build/test-oca-wire build/test-oca-model build/test-oca-udp build/test-oca-events
	./build/test-controller
	./build/test-oca-wire
	./build/test-oca-model
	./build/test-oca-udp
	./build/test-oca-events
	./build/test-oca-routes > /dev/null
	$(PYTHON) -B -m unittest -v test_oca_discovery

check-image: build/s16-controller.bin
	rm -f build/s16-controller-offline.hex
	$(PYTHON) check_image.py build/s16-controller.elf build/s16-controller.bin build/s16-controller-offline.hex.tmp
	mv build/s16-controller-offline.hex.tmp build/s16-controller-offline.hex

clean:
	rm -rf build
