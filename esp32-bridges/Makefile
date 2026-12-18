CC      ?= cc
CFLAGS  ?= -std=c11 -Wall -Wextra -Werror -O2 -Icore
BUILD   ?= build

CORE_SRCS = \
	core/bw_bridge_ev3.c \
	core/bw_bridge_nxt.c \
	core/bw_bridge_pf.c \
	core/bw_bridge_rcx.c \
	core/bw_bridge_rf24.c \
	core/bw_bridge_gatt.c

.PHONY: all test sim cross-check clean

all: $(BUILD)/test_core $(BUILD)/bw_bridge_sim_cli

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/test_core: $(CORE_SRCS) tests/test_core.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(CORE_SRCS) tests/test_core.c

$(BUILD)/bw_bridge_sim_cli: $(CORE_SRCS) sim/bw_bridge_sim_cli.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(CORE_SRCS) sim/bw_bridge_sim_cli.c

test: $(BUILD)/test_core
	./$(BUILD)/test_core

sim: $(BUILD)/bw_bridge_sim_cli
	node --test sim/esp32-bridge-sim.test.mjs

# Cross-compile the freestanding C11 bridge core across ARM (RP2040 / nRF52833),
# AVR (ATmega328P / ATmega2560), and RISC-V (ESP32-C3) with -Wall -Wextra -Werror.
CROSS_FLAGS = -std=c11 -Wall -Wextra -Werror -Os -ffreestanding -Icore

cross-check: | $(BUILD)
	@set -e; \
	mkdir -p $(BUILD)/cross; \
	if command -v arm-none-eabi-gcc >/dev/null 2>&1; then \
		echo "[CROSS] ARM Cortex-M0+ (Raspberry Pi Pico W / RP2040)"; \
		for f in $(CORE_SRCS); do \
			arm-none-eabi-gcc $(CROSS_FLAGS) -mcpu=cortex-m0plus -mthumb -c "$$f" -o "$(BUILD)/cross/rp2040_$$(basename $$f .c).o"; \
		done; \
		echo "[CROSS] ARM Cortex-M4 (BBC micro:bit v2 / nRF52833)"; \
		for f in $(CORE_SRCS); do \
			arm-none-eabi-gcc $(CROSS_FLAGS) -mcpu=cortex-m4 -mthumb -c "$$f" -o "$(BUILD)/cross/nrf52833_$$(basename $$f .c).o"; \
		done; \
	else \
		echo "[SKIP] arm-none-eabi-gcc not installed"; \
	fi; \
	if command -v avr-gcc >/dev/null 2>&1; then \
		echo "[CROSS] AVR ATmega328P (Arduino Uno / Nano)"; \
		for f in $(CORE_SRCS); do \
			avr-gcc $(CROSS_FLAGS) -mmcu=atmega328p -c "$$f" -o "$(BUILD)/cross/avr328p_$$(basename $$f .c).o"; \
		done; \
		echo "[CROSS] AVR ATmega2560 (Arduino Mega)"; \
		for f in $(CORE_SRCS); do \
			avr-gcc $(CROSS_FLAGS) -mmcu=atmega2560 -c "$$f" -o "$(BUILD)/cross/avr2560_$$(basename $$f .c).o"; \
		done; \
	else \
		echo "[SKIP] avr-gcc not installed"; \
	fi; \
	if command -v clang >/dev/null 2>&1; then \
		echo "[CROSS] RISC-V RV32IMC (ESP32-C3)"; \
		clang $(CROSS_FLAGS) --target=riscv32-unknown-elf -march=rv32imc -fsyntax-only $(CORE_SRCS); \
	else \
		echo "[SKIP] clang not installed"; \
	fi; \
	echo "All available multi-MCU cross-compile checks passed!"

clean:
	rm -rf $(BUILD)
