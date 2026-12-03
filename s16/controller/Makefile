CLANG ?= clang
LLD ?= ld.lld
OBJCOPY ?= llvm-objcopy
SIZE ?= llvm-size
HOST_CC ?= cc
PYTHON ?= python3

TARGET = --target=arm-none-eabi -mcpu=cortex-m3 -mthumb
WARN = -std=c11 -Wall -Wextra -Werror
ARM_CFLAGS = $(TARGET) $(WARN) -Oz -ffreestanding -fno-unwind-tables \
	-fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -flto

FW = board controller main mem net oca_model oca_udp oca_wire panel
HEADERS = $(wildcard *.h)

.PHONY: all check check-host clean
all: build/s16-controller.bin

build:
	mkdir -p $@

build/startup.o: startup.S | build
	$(CLANG) $(TARGET) -c $< -o $@

build/%.o: %.c $(HEADERS) | build
	$(CLANG) $(ARM_CFLAGS) -c $< -o $@

build/s16-controller.elf: build/startup.o $(FW:%=build/%.o) application.ld
	$(LLD) -T application.ld --gc-sections -Map=build/s16-controller.map -o $@ $(filter %.o,$^)
	$(SIZE) $@

build/s16-controller.bin: build/s16-controller.elf
	$(OBJCOPY) -O binary $< $@

# Host tests
OCA = oca_model.c oca_wire.c controller.c

build/test-controller: test_controller.c controller.c $(HEADERS) | build
	$(HOST_CC) $(WARN) $(filter %.c,$^) -o $@

build/test-net: test_net.c net.c $(HEADERS) | build
	$(HOST_CC) $(WARN) $(filter %.c,$^) -o $@

build/test-oca-wire: test_oca_wire.c oca_wire.c $(HEADERS) | build
	$(HOST_CC) $(WARN) $(filter %.c,$^) -o $@

build/test-oca-udp: test_oca_udp.c oca_udp.c oca_wire.c $(HEADERS) | build
	$(HOST_CC) $(WARN) $(filter %.c,$^) -o $@

build/test-oca-events: test_oca_events.c oca_udp.c $(OCA) $(HEADERS) | build
	$(HOST_CC) $(WARN) $(filter %.c,$^) -o $@

build/test-oca-model: test_oca_model.c oca_model.c controller.c $(HEADERS) | build
	$(HOST_CC) $(WARN) $(filter %.c,$^) -o $@

build/lib-s16-oca.so: $(OCA) $(HEADERS) | build
	$(HOST_CC) $(WARN) -fPIC -shared $(OCA) -o $@

HOST_TESTS = test-controller test-net test-oca-wire test-oca-udp test-oca-events test-oca-model
check-host: $(HOST_TESTS:%=build/%) build/lib-s16-oca.so
	for t in $(HOST_TESTS:%=build/%); do ./$$t || exit 1; done
	$(PYTHON) test_preamp_cli.py

check: check-host build/s16-controller.bin

clean:
	rm -rf build
