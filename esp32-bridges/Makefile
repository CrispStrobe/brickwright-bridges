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

.PHONY: all test sim clean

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

clean:
	rm -rf $(BUILD)
