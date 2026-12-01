GHDL ?= ghdl
CLANG ?= clang

.PHONY: check
check:
	@set -eu; src="$$PWD"; tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; cd "$$tmp"; \
	  $(CC) -std=c11 -Wall -Wextra -Werror "$$src/s16_packet.c" "$$src/test_s16_packet.c" -o test-packet; \
	  ./test-packet; \
	  $(CC) -std=c11 -Wall -Wextra -Werror "$$src/s16_packet.c" "$$src/s16_ptp_servo.c" \
	    "$$src/test_s16_ptp_servo.c" -o test-ptp-servo; \
	  ./test-ptp-servo; \
	  $(CLANG) --target=arm-none-eabi -mcpu=cortex-m3 -mthumb -std=c11 -Os -ffreestanding \
	    -Wall -Wextra -Werror -c "$$src/s16_packet.c" "$$src/s16_ptp_servo.c"; \
	  $(GHDL) -a --std=08 "$$src/s16_board_control.vhd" "$$src/tb_s16_board_control.vhd"; \
	  $(GHDL) -e --std=08 tb_s16_board_control; \
	  $(GHDL) -r --std=08 tb_s16_board_control -glease_cycles=1500 --assert-level=warning; \
	  for enabled in false true; do \
	    $(GHDL) -r --std=08 tb_s16_board_control -gwire_enabled=$$enabled --assert-level=warning; \
	    $(GHDL) --synth --std=08 --out=verilog -gENABLE_MCU_WIRE=$$enabled s16_board_control >/dev/null; \
	  done
